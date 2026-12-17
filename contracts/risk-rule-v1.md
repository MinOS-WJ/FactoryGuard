# FactoryGuard Risk Rule v1 契约

- 状态：`PARTIAL / PHASE 2 RULE ENGINE IMPLEMENTED`；统一 Incident 关联、未关闭险情合并和严重度升级为 `TARGET / PHASE 3`
- 契约版本：`factoryguard.risk-rule/v1`
- 冻结日期：2026-12-15
- 适用阶段：3.1 Phase 0–5（Phase 2 确定性规则已实现，Phase 3 Incident 事务待实现）
- 提供者：`fg-core`（规则调度与确定性求值）；`fg-data`（规则、状态、触发和险情事务持久化）
- 关联：`ingress-v1.md`、`telemetry-v1.md`、`source-type-v1.md`、`incident-assist-v1.md`、`ipc-v2-draft.md`
- 当前事实：Phase 2 已实现声明式白名单规则、P0 比较/持续/变化率/逻辑/两源窗口语义、状态持久化与重启恢复、陈旧计时器复位、`risk_trigger` 并发去重、状态评估计数和审计；`fg-core` 已提供规则 CRUD/启停/评估/状态/触发查询路由。Phase 2 触发记录按 `association_status='PENDING_PHASE3'`、`incident_id=NULL` 保存；统一 Incident 创建/关联、`incident_source`、严重度升级和未关闭险情合并在 Phase 3 实现。LLM 不参与任何规则或触发结论。

## 1. 定位与不变量

规则引擎是确定性代码，把规范化遥测或标准事件转成可审计的风险触发。它不得依赖 LLM、随机数、未固定的外部网络调用或未声明的 Source 数据。

硬性不变量：

- 只有确定性规则可以创建、关联或升级险情；LLM 不能触发阈值告警、改变严重度或决定权限。
- 规则只能读取同一 Site/Area 内、当前调用方有权访问的 Source、Point、事件和规则状态。
- 规则定义是声明式 JSON，不包含 C++、SQL、Shell、JavaScript、DSL 解释器、任意 Webhook、外部 URL 或动态库。
- 规则评估与持久化必须是可重放的：同一输入、规则版本和状态应得到同一结论。
- Phase 2 的规则触发记录和状态变化必须在可追踪事务中完成；Phase 3 接入统一险情后，险情创建/关联也必须处于同一可追踪事务边界，不能由多个 Worker 重复创建同一险情。
- 规则触发失败不得删除原始消息、遥测样本或标准事件；失败状态和错误码必须可观测。

## 2. P0 操作符

P0 至少冻结以下操作符名称：

```text
gt  gte  lt  lte  eq  neq
sustain
rate_gt  rate_lt
all  any
cross_source_window
```

其中 `sustain` 的语义由叶条件上的 `sustainSeconds` 字段实现，不作为独立叶 `operator` 值；叶 `operator` 取 `gt`/`gte`/`lt`/`lte`/`eq`/`neq`/`rate_gt`/`rate_lt`，逻辑组合取 `all`/`any`/`cross_source_window`。

P0 可以只实现下列最小语义，但不得改变下列操作符的业务含义：

| 形式 | 语义 |
| --- | --- |
| `metric >= threshold` 持续 N 秒 | 单调数值达到阈值并保持 `sustainSeconds` |
| `metric <= threshold` 持续 N 秒 | 单调数值低于或等于阈值并保持 `sustainSeconds` |
| `boolean/status == value` 持续 N 秒 | 布尔或枚举状态等于目标值并保持 `sustainSeconds` |
| 同 Site/Area 两个条件在 M 秒窗口内同时成立 | `cross_source_window` 或 `all` 组合 |
| `rate_gt` / `rate_lt` | 单位时间变化率超过/低于阈值；必须显式指定 `minSamples` 和时间窗，计算使用窗口内线性斜率 |

附加约束：

- `all` 表示聚合内全部条件同时成立；`any` 表示任意一个成立。嵌套深度默认不超过 4，叶子条件总数不超过 64。
- `sustainSeconds` 非负整数；`0` 表示即时满足，正值表示条件从首次成立起必须连续成立。
- 条件中断后，持续计时器必须复位；不得以“曾经满足”替代“连续满足”。
- 质量码为 `BAD` 的样本默认不满足条件。规则可声明质量策略，但不得把缺失数据当作正常值或低值。
- `cross_source_window` 的两个条件必须属于同一 Site/Area，且分别来自不同 Source；禁止跨区域拼接或用一个 Source 的重复样本伪装两个来源。
- 变化率必须使用明确的时间窗和最低样本数；样本不足时返回“未满足/不可判定”，不产生险情。
- 所有比较使用 SourceType 声明的数据类型和单位；不做静默单位换算。

## 3. 规则模型

P0 规则示例（与需求基线一致）：

```json
{
  "ruleId": "rule-water-flooding",
  "version": 1,
  "siteId": "site-demo",
  "areaId": "area-pump-room",
  "enabled": true,
  "all": [
    {
      "pointCode": "water_level",
      "operator": "gte",
      "threshold": 80,
      "sustainSeconds": 10
    },
    {
      "pointCode": "pump_status",
      "operator": "eq",
      "value": "OFF",
      "sustainSeconds": 10
    }
  ],
  "windowSeconds": 60,
  "incidentType": "flooding_risk",
  "severity": "high",
  "dedupWindowSeconds": 1800
}
```

### 3.1 字段要求

| 字段 | 类型 | 要求 |
| --- | --- | --- |
| `ruleId` | string | 2–64 个安全标识符；全局稳定 |
| `version` | integer | 正整数；已发布版本不可原地修改 |
| `siteId` | string | 必须存在且规则只能绑定一个 Site |
| `areaId` | string | 必须属于该 Site；不能在评估时由外部 payload 改写 |
| `enabled` | boolean | `false` 时停止评估但保留历史状态和触发记录 |
| `all`/`any` | object[] | 至少一个条件；结构与操作符必须通过白名单校验 |
| `windowSeconds` | integer | 1–86400；跨条件/变化率评估窗口 |
| `incidentType` | string | 2–64 个安全标识符，用于险情分类和去重 |
| `severity` | string | `low`、`medium`、`high`、`critical` 之一 |
| `dedupWindowSeconds` | integer | 0–86400；0 表示不跨触发时间窗去重，但仍必须执行并发保护 |

条件中允许的字段只有：`pointCode`、`eventType`、`operator`、`threshold`、`value`、`sustainSeconds`、`windowSeconds`、`sourceId`（仅 `cross_source_window` 显式绑定时）、`minSamples`、`qualityPolicy`。未知字段一律拒绝。

规则不得包含任意可执行表达式、脚本、SQL、URL、文件路径、UDS 名称、设备地址或通知目标。规则的 `incidentType` 和 `severity` 只能由已发布规则或明确的人工覆盖决定；外部 Ingress 消息不能直接指定它们来绕过规则。

### 3.2 内置规则模板

P0 可以由 `fg-data` 种子提供声明式模板，但模板必须仍以具体规则版本落库并经过审核。建议至少包含：

- 水位高且泵停机 -> `flooding_risk`；
- 烟雾/温感事件 -> `fire_risk`；
- 摄像头离线与视频分析事件在窗口内同时出现 -> `video_security_risk`。

模板不是绕过规则版本、权限、去重或审计的捷径。

## 4. 规则状态

`risk_rule_state` 至少持久化：

```text
ruleId
siteId
areaId
conditionStartedAt
lastEvaluatedAt
lastTriggeredAt
active
contextHash
version
```

Phase 2 实现还持久化 `evaluationCount`、`dedupCount`、`averageEvaluationLatencyMs`、`recoveryFailures` 和 `lastErrorCode`，用于观测评估次数、去重次数、评估延迟和恢复失败。

字段说明：

- `conditionStartedAt`：当前有效条件组合首次成立的 UTC 时间；条件不成立时必须清空或标记复位。
- `lastEvaluatedAt`：最近一次确定性评估的 UTC 时间，用于重启恢复和健康观测。
- `lastTriggeredAt`：最近一次触发提交的 UTC 时间；用于抖动和去重观测，不等于险情关闭时间。
- `active`：当前条件是否处于成立状态；重启后只能由持久化状态和可验证样本重建，不得凭猜测置为 `true`。
- `contextHash`：规则版本、Site/Area、相关 Source/Point、条件状态和评估窗口的规范化 SHA-256；用于审计和重复触发识别。
- `version`：评估所依据的规则版本；规则升级后不得混用旧状态。

实现可以保存更细粒度的内部条件状态（如每个叶子条件的首次成立时间和样本引用），但对外状态语义必须以上述字段为准。内部字段不得包含 Secret、原始高频 payload 或任意用户输入。

### 4.1 重启恢复

- `fg-core`/`fg-data` 重启后必须从 `risk_rule_state`、规则版本和可验证的最近样本重建当前状态。
- 若状态早于配置的最长有效窗口、规则版本已变化、评估时间乱序或关键样本缺失，必须安全复位为 `active=false`，不得沿用过期计时器；Phase 2 启动恢复保守复位活跃/计时状态并记录 `RESTART_RESET`/版本变化等恢复错误码。
- 重启不能重复触发同一 `dedupKey` 的险情；去重和唯一约束必须覆盖重启边界。
- 规则停用后不继续评估，但历史 `risk_trigger` 和险情关系不得删除。

## 5. 触发、事务与去重

### 5.1 触发流程

1. 对同一 Site/Area、规则版本和输入上下文完成确定性评估。
2. 条件满足 `sustainSeconds`/`windowSeconds` 后，生成固定 `dedupKey`：
   `ruleId + ":" + areaId + ":" + floor(triggerTime / dedupWindowSeconds)`（`triggerTime` 为 UTC Unix 秒；`dedupWindowSeconds=0` 时使用规范化 `contextHash` 或单调触发序号，不得退化为无限抑制）。
3. 调用 `fg-data` 的 `risk.evaluate`/`risk.trigger.commit` 事务；`fg-data` 复核规则版本、Site/Area、启用状态和当前权限上下文。
4. Phase 2 在 `BEGIN IMMEDIATE` 事务内完成触发键生成、`risk_trigger` 唯一查重、状态更新和脱敏审计；重复提交返回原触发记录并标记 `deduped=true`。
5. Phase 2 的 `risk_trigger` 写入 `association_status='PENDING_PHASE3'` 和 `incident_id=NULL`，不伪造 `channel_id` 或统一 Incident。
6. Phase 3 在同一事务内按 Site/Area、`incidentType` 和未关闭险情去重窗口查找/创建/关联统一 Incident、追加 `incident_source` 和来源引用，并只按显式升级规则提升严重度；该步骤当前为 `TARGET / NOT IMPLEMENTED`。
7. 失败时回滚本次触发事务，但保留已提交的原始消息、遥测样本、标准事件和审计证据。

### 5.2 并发与唯一性

- `risk_trigger` 必须对 `(rule_id, dedup_key)` 建立唯一约束；同一规则同一去重键只能有一个触发记录。
- Phase 2 的 `fg-data` 在 `BEGIN IMMEDIATE` 中完成“写 trigger + 更新 state + 审计”；Phase 3 再加入“查未关闭险情 + 创建/关联 Incident + 写 `incident_source`”。
- 多个 Worker、并发消息或重启重试不得重复创建同一 `(rule_id, dedup_key)` 的触发；重复提交返回原触发结果。Phase 3 接入 Incident 后还必须保证不重复创建/关联险情。
- 不同规则可以在同一 Site/Area/窗口内关联同一险情，但必须各自保存 `risk_trigger` 和来源关系。
- 不同 Site/Area 的规则不得误关联；即使规则 ID 相同也不得跨区复用状态。

### 5.3 抖动与重复触发

- 条件复位后再次成立，必须重新开始持续计时；不能复用上一次的 `conditionStartedAt`。
- Phase 2 在 `dedupWindowSeconds` 内的重复触发返回原 `risk_trigger` 并记录 `DEDUP` 审计，不产生第二条触发记录；Phase 3 才把该合并语义扩展到已有 Incident 和来源引用。
- Phase 3 中超出窗口但同类型险情仍未关闭时，是否新建或关联由规则/策略显式决定；默认不得静默丢弃，必须记录决策和审计。
- `active` 仅表示规则条件当前成立，不表示险情已关闭或已处置。

## 6. 规则与险情映射

本节为 Phase 3 目标，当前未实现；Phase 2 只保存可追踪的 `risk_trigger` 与 `PENDING_PHASE3` 状态。

- 触发创建或关联的险情必须符合 `incident-assist-v1.md` 的统一险情最小字段。
- 视频规则仍可使用现有 `channel_id` 兼容映射；非视频来源不得强制要求 `channel_id`。
- 规则必须为触发生成 `incident_source` 关系：传感器/视频来源为 `TRIGGER` 或 `CORRELATED`，规则本身为 `SYSTEM` 来源，并保留 `createdAt`。
- `incidentType` 应随险情持久化或通过可追踪的 `risk_trigger` 稳定关联，以便在去重窗口内查询同一类型险情；不得只依赖标题文本。
- 人工拆分/合并属于 P1；P0 只需保证原始触发、来源关系和审计不可丢失。

## 7. 权限、可观测性与审计

- 规则定义与启停只使用既有权限 `event_rule.manage` 加 Site 范围控制，不新增规则管理权限；规则执行本身不受浏览器连接状态影响，但必须遵守规则所属 Site/Area 的数据边界。
- Phase 2 已在 `risk_rule_state` 中持久化评估次数、去重次数、平均评估延迟、状态恢复失败数和最后错误码；触发审计记录 `ruleId`、`version`、`siteId`、`areaId`、`dedupKey`、`contextHash`、`CREATE`/`DEDUP` 结果和当前空 `incidentId`。
- Phase 3 接入统一 Incident 后，审计还必须记录关联/合并/拒绝和真实险情 ID。
- 审计与日志不得记录 Secret、设备凭据、完整原始 payload 或任意 URL。

## 8. Phase 2 实现门禁（已通过）与 Phase 3 遗留门禁

以下 Phase 2 条件已全部满足：

- `gt`/`gte`/`lt`/`lte`/`eq`/`neq`/`sustainSeconds`/`rate_gt`/`rate_lt`/`all`/`any`/`cross_source_window` 的最小 P0 语义有单元测试；
- 水浸规则（水位高 + 泵停机）和错误关联场景通过；
- 条件持续、抖动复位、窗口边界、质量码、样本不足和变化率边界有测试；
- 重启恢复、陈旧状态复位、并发 Worker、重复触发和不同 Site/Area 隔离有测试；
- `dedupKey` 唯一约束、重复提交返回原触发、状态指标和审计落库有 CTest/黑盒证据；
- LLM 不可触发规则、不能覆盖规则结论有负向测试或静态边界证明；
- 失败时原始消息、遥测、标准事件和审计不被删除。

以下 Phase 3 条件仍未实现，继续为 `TARGET / NOT IMPLEMENTED`：

- 未关闭 Incident 查找/合并、`incident_source` 关联和严重度升级的事务；
- `risk_trigger.association_status` 从 `PENDING_PHASE3` 更新为真实关联状态；
- 统一 Incident 迁移与旧视频险情回归。
