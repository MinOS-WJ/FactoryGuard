# FactoryGuard 智守 3.1 Phase 2 实现与验证

> 状态：`IMPLEMENTED / PHASE 2 GATE PASSED`（2026-12-17）
> 分支：`develop`
> 前置文档：[`Phase 1 实现与验证`](FactoryGuard_智守3.1_Phase1实现与验证.md)、[`SQLite 迁移设计`](FactoryGuard_智守3.1_SQLite迁移设计.md)、[`多源安全接入与 AI 辅助设计基线`](FactoryGuard_智守3.1_多源安全接入与AI辅助设计基线.md)
> 结论边界：本阶段完成 TelemetrySample、StandardEvent 暂存规范化、确定性风险规则、状态恢复、触发去重、遥测查询/摘要、保留清理和 `fg-core` HTTP 编排。2026-12-22 增量在既有固定快照上实现了自然语言问询 `agent-dialogue/v2`、多源遥测/Source/规则触发快照和 `fg-agent` 调度触发；这不是 Phase 3 统一 Incident，也不是 Phase 5 完整 IncidentAssist，后者继续保持 `TARGET / NOT IMPLEMENTED`。

## 1. 架构与边界

Phase 2 继续使用已确认的八进程纯 C++ 拓扑，不新增 `fg-ingress`、`fg-integration` 或共享 C++ 接口库：

```text
factoryguard-supervisor
├── fg-core
├── fg-data
├── fg-discovery
├── fg-media
├── fg-ops
├── fg-egress
└── fg-agent
```

- `fg-core` 不打开 SQLite，只做会话、CSRF、权限/Site 前置校验、HTTP 参数白名单和 `fg-data` IPC 路由。
- `fg-data` 是唯一 SQLite 归属，负责 Ingress 原始消息先落库、规范化、遥测/标准事件持久化、确定性规则、规则状态、触发去重、查询聚合和保留清理。
- Python 仅用于模拟器、真实进程黑盒和开发验证，不进入产品启动链或网络路径。
- LLM 不参与规则求值、触发、去重、状态恢复或遥测聚合。

## 2. fg-data V3 前向迁移

实现文件：`cpp/fg-data/src/migrations.cpp`。

- Phase 1 保持 schema version `2`；Phase 2 新增前向迁移 version `3`，同时更新 `schema_version` 与 `PRAGMA user_version`。
- 迁移前使用 SQLite Backup API 同时备份 `factoryguard.db` 与 `agent_scheduler.db`，前缀为 `pre-3.1-phase2-*`；备份目录 `0700`、文件 `0600`、执行 fsync，并以独立只读连接检查 `PRAGMA integrity_check`、关键表和 SHA-256/size，元数据写入 `migration_history.backup_metadata`。
- 迁移在单个 `BEGIN IMMEDIATE` 事务内完成，先建表/索引/触发器，再校验旧表行数不变、`PRAGMA foreign_key_check` 为空、必需 Phase 2 表存在，最后写 `migration_history.COMPLETED` 和版本号。
- 失败时事务回滚并记录脱敏 `FAILED` 码；启动拒绝半迁移对象、`RUNNING` 残留、校验和不一致、版本标记不一致和未来版本。
- **未修改** `raw_event.channel_id`、`standard_event.channel_id`、`incident.channel_id` 和 `evidence_clip.channel_id` 的旧 `NOT NULL` 约束；这些属于 Phase 3。
- 为保持旧 `standard_event` 表兼容，本阶段建立独立的 `standard_event_v3` 持久化表；Phase 3 再完成旧表重建和统一迁移，不把暂存表写成旧表已迁移。

V3 新增表：

- `telemetry_sample`：规范化遥测、单值列约束、`(source_id, sample_id)` 稳定性去重、无 `sampleId` 时的部分唯一索引回退键。
- `standard_event_v3`：Source 绑定、事件类型/默认严重度、`sourceEventId`/值哈希去重、处理状态和归一化属性。
- `risk_rule`、`risk_rule_version`、`risk_rule_state`、`risk_trigger`：规则当前版本、不可变版本定义、状态/恢复/评估计数和唯一触发记录。
- `risk_rule` 具有 Site/Area 一致性触发器；`risk_rule_version` 不可原地更新；`risk_trigger` 以 `(rule_id, dedup_key)` 唯一约束和规则版本复合外键保护并发及版本一致性。

## 3. Ingress 到规范化

实现文件：`cpp/fg-data/src/commands_ingress.cpp`、`cpp/fg-data/src/commands_telemetry.cpp`。

处理顺序：

1. `ingress.message.accept` / `ingress.batch.accept` 完成认证、Nonce、幂等、限流和原始消息落库，并提交事务。
2. 非重复消息随后进入 `normalizeIngressMessage`；单条与批量响应返回最终 `processingStatus` 和 `errorCode`。
3. `telemetry` 按 SourceType 版本、Point 声明、单位、类型、范围、枚举和质量码写入 `telemetry_sample`。
4. `event` 按 Manifest 事件映射和属性白名单写入 `standard_event_v3`。
5. `heartbeat`/`status` 只做受控字段校验并标记 `PROCESSED`。
6. 规范化失败保留原始 `ingress_message`，状态为 `FAILED` 或 `RETRYING`，不删除原始证据；合法重试返回已有 receipt，不重复规范化或重复触发规则。
7. 规范化成功后才评估同一 Site/Area 的启用规则，并最终写入 `PROCESSED`。

## 4. 遥测、查询摘要与保留

实现文件：`cpp/fg-data/src/commands_telemetry.cpp`。

- `telemetry.sample.ingest` 仅 root 可调用，必须引用已持久化的 `ingress_message`；校验 Point 类型/单位/范围/质量码并按稳定 `sampleId` 或回退 `value_hash` 去重。同键不同内容返回 `CONFLICT`。
- `telemetry.sample.query` 支持 `latest`、`recent`、`range`，带来源/Point/质量过滤、时间范围上限、默认 100/最大 5000 条限制和基于 `fgTicketProtect` 的签名游标；伪造或跨查询游标被拒绝。
- `telemetry.summary.query` 提供固定时间窗的 min/max/avg/first/last、线性 `trendPerMinute`、质量统计、序号跳变/重复/乱序、缺测区间、覆盖度 `COMPLETE/PARTIAL/MISSING`、bucket 聚合、`summaryHash` 和可复现 `factId`。无样本时返回 `MISSING`，不生成“正常”结论。
- `telemetry.retention.cleanup` 仅 root 可调用，支持 `dryRun` 和 `asOf`；清理过期样本时保留被 `risk_trigger.sample_ids_json` 引用的样本，并只删除不再被遥测或事件引用的旧 `ingress_message`；不删除 `risk_trigger`、审计或迁移历史。
- `telemetry.view` 与 Site 范围在 `fg-core` 和 `fg-data` 双层校验；`fg-data` 查询前复核 Source 所属 Site。

## 5. 确定性风险规则

实现文件：`cpp/fg-data/src/commands_risk.cpp`。

- 规则管理方法：`risk.rule.list/create/update/enable/disable`；查询与评估：`risk.evaluate`、`risk.state.get`、`risk.trigger.commit`、`risk.trigger.list`。
- 规则定义是声明式白名单，未知字段、脚本、SQL、URL、路径、动态库或可执行表达式一律拒绝；嵌套深度上限 4，叶子上限 64。
- P0 比较操作符：`gt`、`gte`、`lt`、`lte`、`eq`、`neq`；持续语义由 `sustainSeconds` 实现；变化率 `rate_gt`/`rate_lt` 必须显式声明 `minSamples` 并使用时间窗内线性斜率；组合支持 `all`、`any` 和 `cross_source_window`。
- `cross_source_window` 必须恰好有两个叶条件、来自两个不同 Source、绑定同一 Site/Area 且在配置的时间差窗口内同时成立。
- 默认质量策略只接受 `GOOD`；可显式声明 `GOOD_AND_UNCERTAIN` 或 `ANY`，但缺失样本不会被当作正常值。样本不足或时间跨度为零时不满足变化率条件。
- 规则更新生成新的不可变 `risk_rule_version`；启停、更新、评估和触发提交均在受控事务中复核 Site/Area、启用状态和权限。
- `risk_rule_state` 记录 `conditionStartedAt`、`lastEvaluatedAt`、`lastTriggeredAt`、`active`、`contextHash`、版本、评估次数、去重次数、平均评估延迟、恢复失败数和最后错误码。
- 重启时安全复位活跃/计时状态并计入 `recoveryFailures`/`lastErrorCode`；评估时对超出最大状态年龄、版本变化或乱序的状态清空计时器，不能沿用陈旧 `firstSatisfiedAt`。
- `risk_trigger` 使用 `(rule_id, dedup_key)` 唯一约束、`BEGIN IMMEDIATE` 和状态事务保证并发及重启边界去重；重复提交返回原触发记录并标记 `deduped=true`。
- **Phase 2 边界**：触发记录以 `association_status='PENDING_PHASE3'` 和 `incident_id=NULL` 保存；本阶段不创建/关联统一 `incident`、不写 `incident_source`、不做严重度升级。统一险情事务属于 Phase 3，不得把本阶段的 `risk_trigger` 写成“已创建险情”。

## 6. fg-core HTTP 编排

实现文件：`cpp/fg-core/src/core_server.cpp`、`cpp/fg-core/src/core_server.h`。

新增并验证的浏览器/管理路由：

| Method | Path | 权限 | IPC |
| --- | --- | --- | --- |
| GET | `/api/telemetry/samples` | `telemetry.view` + Site | `telemetry.sample.query` |
| GET | `/api/telemetry/summary` | `telemetry.view` + Site | `telemetry.summary.query` |
| POST | `/api/telemetry/retention/cleanup` | root-only | `telemetry.retention.cleanup` |
| GET | `/api/risk-rules` | `event_rule.manage` + Site | `risk.rule.list` |
| POST | `/api/risk-rules` | `event_rule.manage` + Site | `risk.rule.create` |
| PUT | `/api/risk-rules/{id}` | `event_rule.manage` | `risk.rule.update` |
| POST | `/api/risk-rules/{id}/enable` | `event_rule.manage` | `risk.rule.enable` |
| POST | `/api/risk-rules/{id}/disable` | `event_rule.manage` | `risk.rule.disable` |
| GET | `/api/risk-rules/{id}/state` | `event_rule.manage` | `risk.state.get` |
| POST | `/api/risk-rules/evaluate` | `event_rule.manage` + Site | `risk.evaluate` |
| GET | `/api/risk-triggers` | `telemetry.view` + Site | `risk.trigger.list` |

约束：

- 所有浏览器写路由必须通过 `fg_session` 和 CSRF；客户端注入 `requesterUserId` 返回 `400 BAD_REQUEST`。
- 查询参数使用显式白名单，重复标量、未知查询字段和非法列表均拒绝；`fg-core` 只做基础结构解析，不执行 SQL 或读取规则/遥测数据。
- `fg-core` 不向浏览器暴露 `telemetry.sample.ingest`，规范化写入只能来自 `fg-data` 的 Ingress/内部流程。
- Phase 2 原始门禁时 `fg-agent` 不在 `fg-data` 的遥测/规则白名单内；2026-12-22 增量只开放 `source.list`、`telemetry.summary.query`、`risk.trigger.list` 三个只读方法用于快照构建，不开放样本写入、规则写入或任意查询；LLM/Agent 仍不能覆盖确定性规则结论。

## 7. 自动验证与门禁证据

验证日期：2026-12-17；构建根：`/tmp/fg-verify-build`。

- 八工程 clean Release 构建：`factoryguard-supervisor`、`fg-core`、`fg-data`、`fg-ops`、`fg-discovery`、`fg-media`、`fg-egress`、`fg-agent` 全部成功（8/8）。
- CTest：`16/16` 通过：
  - `factoryguard-supervisor` 1/1、`fg-core` 4/4、`fg-data` 5/5（含 `fg-data-phase2-selftest`）、`fg-ops` 1/1、`fg-discovery` 1/1、`fg-media` 1/1、`fg-egress` 1/1、`fg-agent` 2/2。
- `fg-data-phase2-selftest` 覆盖：V3 迁移/备份/失败回滚/半迁移拒绝、Ingress 规范化、稳定与回退去重、事件默认严重度与冲突、heartbeat、遥测 latest/recent/range/游标篡改/跨 Site/摘要覆盖度/factId、全部比较符、质量策略、变化率与样本不足、两源窗口与错误源绑定、水浸持续与抖动复位、触发去重、重启恢复、陈旧计时器复位、并发提交唯一性、规则非法字段/深度/叶子/阈值/权限、触发 Site 隔离、保留清理和审计/Secret 泄漏。
- Phase 1 真实八进程黑盒回归通过：`processes=8`、`concurrentDuplicates=7`、`rateLimited=5`、`providerLease=true`。
- Phase 2 真实八进程黑盒通过（`test/simulators/phase2_blackbox.py`）：`processes=8`、`rules=3`、`triggers=3`、`restartRecovery=true`、`dedupWindowPreserved=true`、`telemetryDeleted=4`、`telemetryRetained=3`、`secretLeaks=0`。脚本实际覆盖水浸规则、事件规则、跨源窗口、窗口外失效、规则更新/评估、重启状态复位、重启后去重、保留清理保持触发引用，以及 Secret/签名/原始事件载荷不进入审计和日志。
- 3.0 full-flow smoke 通过：八进程 PID/单 TCP 入口/单 SQLite 归属、4 路 RTSP/HLS 音视频、证据 READY/HEAD/Range/SHA-256、Agent 固定报告/五意图、系统完整性和权限/Site 边界均通过。
- Python 工具检查：Ruff、mypy、pytest `46 passed`。
- Vue 生产构建通过。

## 8. 未完成项与 Phase 3 入口

以下不得因 Phase 2 通过而写成已实现：

- Phase 3：`incident.channel_id`/`raw_event.channel_id`/`standard_event.channel_id` 可空迁移、旧险情 `area_id` 回填、统一 `incident`、`incident_source`、`incident_provider_evidence`、多源证据、统一时间线和 Phase 2 `risk_trigger` 的 Incident 事务关联。
- Phase 4：人工上报、AI 险情草稿、运行记录、确认和幂等。
- Phase 5：无状态 IncidentAssistContext、AI 多源研判、validator、人工决定和规则降级。
- 真实摄像头/厂商协议矩阵、mTLS 客户端证书验证、两小时稳定性、Source 管理前端 UI、完整 Playwright 产品和正式 3.1 安装包。
- 规则触发尚未创建或关联任何统一 Incident；`risk_trigger.association_status` 必须保持 `PENDING_PHASE3`，直到 Phase 3 事务实现并通过迁移/黑盒门禁。


## 9. 2026-12-22 增量：自然对话与多源态势

本次增量不改变八进程拓扑、SQLite 唯一归属、媒体唯一归属和出站边界：

- `fg-data` 的 `fg-agent` 只读白名单新增 `source.list`、`telemetry.summary.query`、`risk.trigger.list`；Source Secret 解密、HMAC、Nonce、幂等和原始消息落库仍只在 `fg-data`。
- `fg-agent` 快照新增 `source_health`、`telemetry_summary`、`risk_trigger` 事实；不把 credential id、CIDR、mTLS 指纹或 Secret 写入快照。
- `fg-agent` 实现 `agent-dialogue/v2` 自然问询：LLM 只返回 `answer/factIds/citations`，由 `fg-agent` 从本轮快照回填 `facts/coverage`；失败、截断、非法 JSON 或 validator 拒绝时降级为规则摘要。不存在固定 intent、关键词分类、聊天历史或 tool-call loop。
- `fg-agent` 独立线程轮询 `agent.schedule_due`，内部以 `triggerType=SCHEDULED` 和独立幂等键触发报告；外部 HTTP 运行入口仍只能产生 `MANUAL`。新环境 `agent_schedule` 首次运行延后 300 秒，之后按 60 秒间隔轮询。
- 前端 `AgentView` 改为自然语言问询界面，显示 AI/规则来源、citation、coverage 和降级原因；无 WebSocket 事件时每 20 秒刷新最新调度报告。
- 新增 `test/simulators/chemical_plant_sim.py`：仅通过 root HTTP API 创建 5 个自定义 SourceType、8 个化工 Source 和 7 条确定性规则，再通过标准签名 Ingress 发送气体、工艺、设备、环境和网关状态；不直接访问 SQLite，不打印 Secret。
- 规则触发继续以 `association_status='PENDING_PHASE3'` 保存，不创建或关联统一 Incident。

本次验证记录见 [`2026-12-22_Agent自然对话与化工厂多源数据验证.md`](../testing/2026-12-22_Agent自然对话与化工厂多源数据验证.md)。
