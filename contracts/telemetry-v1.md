# FactoryGuard Telemetry v1 契约

- 状态：`PARTIAL / PHASE 2 BACKEND IMPLEMENTED`；Phase 5 LLM 上下文消费与 `factId` validator 为 `TARGET / NOT IMPLEMENTED`
- 契约版本：`factoryguard.telemetry/v1`
- 冻结日期：2026-12-15
- 适用阶段：3.1 Phase 0–5（Phase 2 持久化/查询已实现，Phase 5 AI 引用校验待实现）
- 提供者：`fg-core`（查询与摘要编排）；`fg-data`（唯一持久化与聚合）
- 关联：`ingress-v1.md`、`source-type-v1.md`、`risk-rule-v1.md`、`incident-assist-v1.md`、`ipc-v2-draft.md`
- 当前事实：`fg-data` 的原始消息先落库、遥测规范化、稳定/回退去重、类型/单位/质量校验、有限查询、摘要聚合、`factId` 生成和保留清理已在 Phase 2 实现并通过 CTest/真实八进程黑盒；`fg-core` 已提供对应 HTTP 编排。LLM 只消费聚合摘要以及 Phase 5 对 `factId` 引用的 validator 仍未实现，不得写成 AI 能力已通过。

## 1. 目的与边界

遥测是设备或 Source 上报的时间序列观察，不是险情，也不直接等于标准事件。遥测必须先写入原始消息箱，再由规范化流程转为 `TelemetrySample`；只有确定性规则显式评估后才可能创建或关联险情。

本契约约束：

- `TelemetrySample` 的字段、类型、单位和质量码；
- 写入去重、乱序、缺号和质量统计；
- 面向浏览器与规则的有限查询；
- 面向 LLM 的聚合摘要和 `factId` 引用；
- 保留和清理边界。

不在本契约范围：视频帧、视频分析模型结果、原始二进制文件、任意 SQL 查询或让 LLM 扫描未聚合的高频样本。

## 2. TelemetrySample 模型

```json
{
  "id": "sample-uuid",
  "sampleId": null,
  "sourceId": "water-sensor-01",
  "sourcePointId": "point-water-level",
  "pointCode": "water_level",
  "observedAt": "2026-12-14T10:02:40.213Z",
  "receivedAt": "2026-12-14T10:02:41.005Z",
  "valueType": "number",
  "numericValue": 82.4,
  "textValue": null,
  "booleanValue": null,
  "unit": "cm",
  "quality": "GOOD",
  "sequence": 18342,
  "messageId": "018f-0000-0000-0000-000000000001",
  "ingressMessageId": "ingress-message-uuid",
  "valueHash": "sha256-hex",
  "createdAt": "2026-12-14T10:02:41.010Z"
}
```

| 字段 | 类型 | 要求 |
| --- | --- | --- |
| `id` | string | `fg-data` 生成的不可变样本 ID |
| `sampleId` | string/null | Source 提供的稳定样本 ID；若提供，来源内唯一且仅用于该 Source |
| `sourceId` | string | 已注册 Source；必须与原始消息和认证身份一致 |
| `sourcePointId` | string | `source_point.id`，对应 SourceType 版本中的 Point |
| `pointCode` | string | SourceType Point code；用于规则和摘要引用，不能替代 `sourcePointId` 外键 |
| `observedAt` | string | UTC ISO 8601；设备观测时间，允许在配置范围内乱序或离线补传 |
| `receivedAt` | string | UTC ISO 8601；`fg-data` 接收并持久化原始消息的服务端时间 |
| `valueType` | string | `number`、`integer`、`boolean`、`string` 之一，必须与 SourceType 声明一致 |
| `numericValue` | number/null | 仅 `number`/`integer` 使用；不得用字符串伪装数值 |
| `textValue` | string/null | 仅 `string` 使用；不超过 SourceType 的 `maxLength` |
| `booleanValue` | boolean/null | 仅 `boolean` 使用 |
| `unit` | string/null | 数值类型必填且严格等于 SourceType 单位；不进行静默换算 |
| `quality` | string | 仅 `GOOD`、`UNCERTAIN`、`BAD` |
| `sequence` | integer/null | Source 可选单调序号；不要求到达顺序严格递增，但必须用于缺号检测 |
| `messageId` | string | 原始 Ingress 消息 ID；与 Source 组成幂等边界 |
| `ingressMessageId` | string | `ingress_message.id`；原始证据引用，清理原始消息时只允许删除受保留策略允许的行 |
| `valueHash` | string | 规范化值、单位、质量码的 SHA-256；用于稳定去重和摘要引用 |
| `createdAt` | string | 数据库写入时间 |

硬性约束：

- 每条样本只能有一个非空值列，且与 `valueType` 一致。
- 样本必须关联一条已持久化的 `ingress_message`，不能由浏览器或 LLM 直接写入。
- `sourceId`、`sourcePointId`、`pointCode`、`unit` 和 `dataType` 必须来自不可变的 `source_type_version` 与 `source_point` 定义。
- 数据库不得保存任意原始高频 JSON 的无界副本；`ingress_message` 负责原始消息，`telemetry_sample` 负责规范化列和必要摘要。
- 遥测样本不等于险情，也不得绕过规则引擎直接写入 `incident`。

## 3. 写入与去重

### 3.1 写入顺序

1. `fg-data` 在 Ingress 接收事务中先写入 `ingress_message` 并提交。
2. 原始消息持久化后，`fg-data` 执行受控同步规范化，读取原始消息并校验 SourceType 版本与 Point 定义。
3. 数值、字符串、布尔值按声明类型写入 `telemetry_sample`。
4. 规范化事务内更新原始消息的 `NORMALIZED` 状态和 `source_health` 规范化统计；失败时以独立事务写入 `FAILED`/`RETRYING` 状态和失败统计。
5. 只有规范化成功且样本幂等成立后，才同步评估同 Site/Area 的启用规则。

### 3.2 去重规则

优先级如下：

1. 若消息提供稳定 `sampleId`，唯一键为 `(source_id, sample_id)`。
2. 否则唯一键为 `(source_id, source_point_id, observed_at, value_hash)`。
3. `value_hash = SHA-256(canonical(valueType, value, unit, quality))`，使用固定字段顺序和 UTF-8；不得把未声明字段、时间戳或 `messageId` 混入哈希。

行为：

- 相同键和相同内容返回 `DUPLICATE`，不重复生成样本，不重复触发规则。
- 相同 `sampleId` 但值、单位或质量不同返回 `CONFLICT`，不覆盖原样本。
- 不同 `messageId` 携带相同稳定样本时仍按样本键去重；同一 `messageId` 不同正文属于 Ingress 幂等冲突。
- 去重和样本写入必须受事务或唯一索引保护，不能依赖单线程假设。
- `BAD` 质量样本可以保存用于诊断，但默认不得让确定性阈值规则产生险情；规则可显式声明 `qualityPolicy`，默认规则只接受 `GOOD`。

## 4. 时间、乱序与缺测

- `observedAt` 超出配置允许的离线补传窗口时，Ingress 按策略拒绝或标记为迟到样本；不得静默改为 `receivedAt`。
- 同一 Source 的 `sequence` 不要求严格递增，但每个 Point 的可接受乱序窗口不得无限扩大。
- `sequenceGapCount` 只在同一 Source/Point 的连续已排序序号差值大于配置阈值时计数；重复序号、乱序和跳号分别统计。
- 缺测定义为查询窗口内没有满足质量条件的样本，或接收端观察到的采样间隔超过配置的 `expectedIntervalSeconds`。
- 没有样本时不得返回“正常”“0 风险”等业务结论；必须返回 `sampleCount: 0`、明确的缺测/覆盖标记，并由上层标记 `coverage.incomplete`。

## 5. 查询接口目标

以下查询能力已作为 3.1 Phase 2 后端实现，并通过 `fg-core` 的 `GET /api/telemetry/samples`、`GET /api/telemetry/summary` 和 root-only `POST /api/telemetry/retention/cleanup` 提供给受权调用方。所有查询都经过 `fg-core` 权限检查和 Site 范围检查，通过受权限保护的 UDS 调用 `fg-data`；不接受任意 SQL、任意表名、任意排序表达式或无上限扫描。

| 能力 | 输入 | 输出 |
| --- | --- | --- |
| 最新值 | `sourceIds`/`pointCodes`、可选 `quality` | 每个 Point 的最新样本和时间 |
| 时间范围 | `siteId`、Point 过滤、`from`/`to`、分页游标 | 有上限的样本列表 |
| 最近 N 条 | Point、`limit`（默认 100，P0 最大 5000） | 按 `observedAt` 倒序的样本 |
| 窗口聚合 | Point、`from`/`to`、`bucketSeconds` | 每桶 `min`/`max`/`average`/`first`/`last`/`sampleCount` |
| 趋势 | Point、时间窗、`bucketSeconds` | 线性斜率/变化率，单位明确为 `unit/minute` |
| 质量统计 | Point、时间窗 | `GOOD`/`UNCERTAIN`/`BAD` 计数与比例 |
| 缺测/缺号 | Source、Point、时间窗 | `sequenceGapCount`、最大缺口、缺测区间 |
| 上下文摘要 | 受权险情的相关 Source/Point、固定时间窗 | `TelemetrySummary[]`，供 AI 上下文构建 |

查询约束：

- 默认返回聚合而不是原始高频点；任何原始样本列表必须带时间范围、Point 过滤和条数上限。
- 分页游标只能包含服务器签发的不可伪造字段；不得让调用方注入 SQL 或表达式。
- 聚合计算可由 `fg-data` 完成或由 `fg-core` 基于有上限的规范化查询完成；不得由 LLM 承担趋势计算。
- 跨 Site 查询在权限检查前即被拒绝；403 不返回对象是否存在。

## 6. LLM 遥测摘要

LLM 只接收与当前险情相关的聚合摘要，不接收无限量原始高频遥测。每个相关 Point 的摘要至少包含：

```json
{
  "factId": "telemetry:water-sensor-01:water_level:2026-12-14T09:50:00Z:2026-12-14T10:10:00Z:7f3a1c2d",
  "sourceId": "water-sensor-01",
  "pointCode": "water_level",
  "unit": "cm",
  "windowStart": "2026-12-14T09:50:00Z",
  "windowEnd": "2026-12-14T10:10:00Z",
  "latest": 84.1,
  "min": 72.0,
  "max": 84.1,
  "first": 74.2,
  "last": 84.1,
  "sampleCount": 40,
  "trendPerMinute": 1.3,
  "threshold": 80,
  "breachedDurationSeconds": 132,
  "quality": {
    "GOOD": 39,
    "UNCERTAIN": 1,
    "BAD": 0
  },
  "sequenceGap": {
    "gapCount": 0,
    "largestGap": 0
  },
  "coverage": "COMPLETE"
}
```

字段规则：

- Phase 2 由 `fg-data` 在摘要中基于固定 TimeWindow、Source、Point 和规范化摘要内容（含 `summaryHash`）确定性生成 `factId`；后续 Phase 5 `fg-core`/AI validator 只能引用当前上下文中已存在的 `factId`，不能接受模型自行创造的值。
- `latest`、`min`、`max`、`first`、`last` 保持原始单位；不得把不同单位的 Point 静默合并。
- `trendPerMinute` 必须由确定性计算得出；样本不足或时间跨度为零时返回 `null`，并说明原因，不得猜造。
- `threshold` 来自参与评估的规则版本；无阈值时为 `null`。
- `breachedDurationSeconds` 来自确定性规则状态或样本阈值计算；不得由 LLM 自行估计。
- `coverage` 只允许 `COMPLETE`、`PARTIAL`、`MISSING`；为 `PARTIAL`/`MISSING` 时上层 `coverage.complete` 必须为 `false`。
- 上下文不得包含原始设备地址、RTSP URL、UDS 路径、SQL、完整原始日志、设备凭据或超过摘要上限的样本数组。
- AI 输出引用 `factId` 时必须逐项校验；未知、过期或不属于当前上下文的 `factId` 使输出被拒绝。

## 7. 数据保留

P0 默认策略（全部可配置，但不得关闭审计和险情证据索引的保留）：

| 数据 | 最低保留 | 清理规则 |
| --- | ---: | --- |
| `ingress_message` 原始消息 | 7 天 | 清理后如仍有证据引用，必须保留最小必要摘要和引用，不得留下悬空证据 |
| `telemetry_sample` 原始样本 | 30 天 | 清理或降采样不得删除规则触发、险情证据摘要和审计 |
| `risk_trigger`、险情来源关系、证据摘要 | 长期 | 不得由临时遥测清理任务删除 |
| 审计日志 | 按审计策略 | 独立于遥测清理；不得与原始样本一起批量丢弃 |

长期降采样、冷热分层和存储配额属于 P2；P0 只要求有限、可配置、可观测的清理任务，并在清理失败时返回明确错误，不得静默删除。

## 8. Phase 2 后端实现门禁（已通过）与 Phase 5 边界

Phase 2 后端已完成以下验证：

- `telemetry_sample` 写入、类型校验、单位严格匹配、质量码和乱序处理有 CTest；
- 稳定 `sampleId` 与回退 `value_hash` 去重、同键冲突、并发写入和不重复触发规则有测试；
- 最新值、时间范围、最近 N 条、窗口聚合、趋势、质量统计、缺测/缺号均有正负向测试；
- 聚合摘要的 `factId` 可复现，查询游标不可伪造且跨查询失效；
- 无样本或覆盖不完整时不生成“正常”结论；
- 保留/清理任务有配置测试和 `dryRun`，且不会删除 `risk_trigger` 和审计；
- 所有查询均经过 Site 范围与权限检查，日志不含原始高频 payload 或敏感信息。

Phase 5 仍需实现并通过独立门禁：把聚合摘要作为无状态 AI 上下文、把 `factId` 绑定到固定上下文、拒绝过期/伪造/越界引用。该项在 Phase 5 前保持 `TARGET / NOT IMPLEMENTED`，不阻塞 Phase 2 数据和查询能力。
