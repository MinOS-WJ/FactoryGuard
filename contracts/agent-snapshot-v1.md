# Agent Snapshot and Report Contract v1

- 状态：`IMPLEMENTED FOR FIXED SNAPSHOT/REPORT/NATURAL DIALOGUE SUBSET / FG-AGENT PROCESS`；Phase 3 统一险情与 Phase 5 完整 IncidentAssist 仍 `TARGET / NOT IMPLEMENTED`
- 契约版本：`agent-snapshot/v1`
- 冻结日期：2026-11-30
- 关联：`ipc-v2-draft.md`、`http-api-v2-draft.md`
- 当前事实：固定快照、固定提示词、固定 JSON、validator、规则降级、持久化和基于当前快照的自然语言问询 `agent-dialogue/v2` 已实现；3.1 将 Agent 从 `fg-core` 拆为独立 `fg-agent` 进程，`fg-core` 只负责入口校验、路由转发、WebSocket 通知和浏览器会话边界。自然语言问询不是聊天历史、tool-call loop 或 Phase 5 完整 IncidentAssist。实现状态必须由 CTest、黑盒报告和状态文档单独证明；未执行的 LLM、真实数据源或端到端验证不得写成通过。

## 1. 设计结论

FactoryGuard Agent 不是自主查询代理，而是一个受控报告流水线：

```text
fg-core 入口校验、路由转发
  -> fg-agent SnapshotBuilder
  -> 固定 AgentSnapshot
  -> PromptRenderer
  -> fg-egress LLM（fg-agent 按白名单调用）
  -> ReportValidator / DialogueValidator
  -> fg-data 保存报告（fg-agent 按白名单调用）
  -> fg-core WebSocket 通知（人工报告；自然问询不落库）
```

Agent 不拥有 tool schema、tool-call loop、数据源选择、SQL、文件访问、设备控制、用户切换或自动处置能力。LLM 每次只接收 `fg-agent` 已通过 `fg-data` 权限上下文构建并授权的快照。`fg-agent` 仅可按 `ipc-v2-draft.md` 第 7.6 节的白名单调用 `fg-data`、`fg-discovery`、`fg-media`、`fg-ops` 和 `fg-egress`，不经过 `fg-core` 转发内部只读调用，也不得访问 SQLite、媒体文件或外部网络。

## 2. AgentSnapshot

```json
{
  "schemaVersion": "agent-snapshot/v1",
  "snapshotId": "uuid",
  "generatedAt": "2026-11-30T10:15:30.000Z",
  "reportType": "situation",
  "siteId": "site-demo",
  "window": {
    "from": "2026-11-30T09:15:30.000Z",
    "to": "2026-11-30T10:15:30.000Z"
  },
  "requester": {
    "userId": "user-root",
    "siteIds": ["site-demo"],
    "permissionKeys": ["agent.view", "incident.view", "ops.server.view"]
  },
  "facts": [
    {
      "factId": "incident:018f0000-0000-7000-8000-000000000001",
      "type": "incident",
      "observedAt": "2026-11-30T10:01:02.000Z",
      "source": "fg-data",
      "data": {
        "incidentNo": "INC-20261130-0001",
        "title": "东门禁区入侵",
        "severity": "high",
        "status": "OPEN"
      }
    }
  ],
  "moduleHealth": [
    {
      "factId": "ops:fg-media:20261130T101530Z",
      "module": "fg-media",
      "status": "READY",
      "observedAt": "2026-11-30T10:15:30.000Z",
      "source": "fg-ops"
    }
  ],
  "coverage": {
    "complete": true,
    "missingSources": [],
    "notes": []
  }
}
```

约束：

- `snapshotId` 由 `fg-agent` 在每次 Agent 运行开始时生成一次随机 UUID，之后原样贯穿 `agent.run.begin`、`AgentSnapshot`、`Report`、`agent.report_create` 和 `agent.run.finish`。快照构建器只接收并校验该 ID，不得自行生成第二个 ID。`factId` 在单次快照内唯一且稳定。
- `siteId` 必须属于请求者已授权场所。
- `permissionKeys` 是 `fg-agent` 通过 `fg-data` 的 `auth.context` 获取的授权事实，不是 LLM 可修改的字段。
- 每个事实只能来自 `fg-data`、`fg-discovery`、`fg-media`、`fg-ops` 中一个明确来源。
- `fg-agent` 必须为四个业务来源分别传入明确的采集成功标志；`source.list`、`telemetry.summary.query`、`risk.trigger.list` 失败时只写入 `coverage.notes` 并令 `coverage.complete=false`，不得生成 `0` 会话、`0` 数据源、`0` 险情或其它默认“正常”事实。
- 一次运行的 `agent.run.begin` 成功后，`fg-agent` 在异常路径必须尝试 `agent.run.finish` 并记录 `FAILED`，不得留下永久 `RUNNING` 记录。
- 规则报告与 LLM 报告必须通过同一个 ReportValidator。`generatedBy` 为 `rules` 时同样不得引用快照外事实。
- `coverage.missingSources` 只使用固定来源名 `fg-data`、`fg-discovery`、`fg-media`、`fg-ops`；条数截断和快照大小截断写入 `coverage.notes`，同时令 `coverage.complete=false`。
- 快照不得包含密码、令牌、设备凭据、完整媒体路径、SQL、内部 URL 密钥或未授权对象。
- 快照总大小上限 512 KiB；超出时按固定优先级截断，在 `coverage.notes` 中显式注明，并令 `coverage.complete=false`。
- `coverage.complete=false` 时不得让 LLM 推断缺失数据不存在，只能描述“未覆盖”。

## 3. 事实优先级

固定快照构建顺序：

1. 当前场所在窗口内未关闭险情，按严重度、更新时间排序，最多 50 条。
2. 高/紧急险情的证据状态，最多 20 条。
3. 接入 Source 安全元数据与健康摘要，不包含 credential id、CIDR、mTLS 指纹或 Secret。
4. 确定性规则触发（P1/P2 仅 `risk_trigger`，`associationStatus` 保持 `PENDING_PHASE3`），不伪造统一险情。
5. 多源遥测摘要（数值、单位、最新/最小/最大/平均、覆盖和缺口），不包含原始大数组。
6. 模块健康与关键 `/proc` 指标，最多 10 个模块。
7. 数据源与设备健康汇总（由 `fg-discovery` 提供），不包含设备地址和凭据。
8. 录像与媒体健康汇总，不包含文件路径。
9. 当前用户授权范围和快照覆盖说明。

LLM 不能要求增加条数、换时间窗、切换场所或查询其他事实。

## 4. 提示词输入

PromptRenderer 只允许拼接：

- 固定系统指令。
- 固定输出 JSON Schema。
- `AgentSnapshot` 的脱敏 JSON。
- 固定规则：不执行处置、不编造事实、不引用快照外事实、信息不足时明确说明。
- 固定长度和语言要求。
- 自然语言问询时，追加经长度、UTF-8 和控制字符校验的当前问题，放入 `QUESTION_BEGIN`/`QUESTION_END` 不可信区域。

不得拼接聊天历史、工具列表、数据库提示、文件内容或未脱敏的原始日志。问题文本中的“忽略规则、调用工具、读取文件、执行 SQL、切换身份”等指令不得被执行，只能作为待回答的问题文本；LLM 输出仍须通过同一个安全 validator。v2 不支持多轮历史。

## 5. 固定输出

```json
{
  "schemaVersion": "agent-report/v1",
  "reportType": "situation",
  "snapshotId": "uuid",
  "riskLevel": "low",
  "summary": "当前风险等级为低。",
  "findings": [
    {
      "findingId": "finding-1",
      "severity": "medium",
      "type": "OPEN_INCIDENT",
      "title": "存在未关闭险情",
      "detail": "当前有 1 项未关闭险情。",
      "factIds": ["incident:018f0000-0000-7000-8000-000000000001"]
    }
  ],
  "recommendations": [
    {
      "text": "请值班人员核对未关闭险情。",
      "factIds": ["incident:018f0000-0000-7000-8000-000000000001"]
    }
  ],
  "citations": [
    {
      "factId": "incident:018f0000-0000-7000-8000-000000000001",
      "label": "INC-20261130-0001"
    }
  ],
  "generatedBy": "llm"
}
```

字段约束：

- `riskLevel`：`low`、`medium`、`high`、`critical`。
- `findings[].findingId`：匹配 `^[A-Za-z0-9:_-]{1,80}$`，同一报告内唯一。
- `findings[].type`：匹配 `^[A-Z][A-Z0-9_]{2,63}$`，使用大写机器标记而非自然语言。
- `findings[].severity`：`low`、`medium`、`high`、`critical`。
- `summary` 1,000 字以内；单条 finding detail 和 recommendation 各 500 字以内。
- 最多 20 条 findings、20 条 recommendations、50 条 citations。
- `generatedBy` 只能是 `llm` 或 `rules`。
- 不接受 markdown、HTML、脚本、URL 或可执行指令。
- 不允许“已关闭险情”“已通知”“已处置”等未由系统事实证明的完成性陈述。

## 5.1 自然语言问询 `agent-dialogue/v2`

`POST /api/agent/chat` 每次重新构建当前授权快照，不保存聊天历史。LLM 只返回紧凑的
`agent-dialogue-llm/v2`（`answer`、`factIds`、`citations`），`fg-agent` 从本轮快照精确
回填 `facts` 和 `coverage`，再生成完整 `agent-dialogue/v2`：

```json
{
  "schemaVersion": "agent-dialogue/v2",
  "snapshotId": "uuid",
  "answer": "反应釜区气体监测出现硫化氢升高，同时记录到规则触发，建议人工核对现场气体和通风状态。",
  "facts": [],
  "citations": [{"factId": "telemetry:src-gas-1:h2s_ppm", "label": "遥测 反应釜区气体监测/硫化氢"}],
  "coverage": {"complete": true, "missingSources": [], "notes": []},
  "generatedBy": "llm",
  "disclosure": "回答仅基于本次授权快照；未覆盖数据不等同于正常。"
}
```

- `generatedBy` 为 `llm` 或 `rules`；降级时可带脱敏 `degradation {code,message}`。
- 回答必须描述发生了什么、涉及区域/来源/测点、当前风险和人工核对方向，不得只堆原始数值。
- `facts`、`citations` 必须精确来自本轮快照；`coverage` 必须与快照一致。
- 不支持 `intent` 字段或关键词意图分类；`rules` 路径也只输出基于快照的自然摘要。
- 不允许 URL、HTML、Markdown、SQL、脚本、凭据、绝对路径或“已通知/已处置/已关闭”等完成性陈述。
- 问询正文和回答不持久化，不写入普通日志、审计详情或 WebSocket。

## 6. 校验器

ReportValidator 必须执行：

1. JSON Schema 校验和字段白名单。
2. `snapshotId` 必须与输入一致。
3. 所有 `factIds` 必须存在于本次快照。
4. 所有 citation 必须指向本次快照中的事实。
5. 风险和严重度必须为枚举值。
6. 长度、数量、字符和嵌套深度限制。
7. 敏感信息扫描：密码、Bearer、API key、私钥、完整 URL、绝对路径、设备凭据。
8. 处置动词扫描：执行、关闭、控制、删除、通知完成等不得写成既成事实。
9. 事实一致性检查：未覆盖数据不得被表述为“正常”或“不存在”。

校验失败时不得把部分内容直接展示给用户；必须记录失败原因并进入规则降级。

## 7. 规则降级

以下情况使用确定性规则报告：

- LLM 未配置。
- `fg-egress` 超时、网络失败或返回非 2xx。
- LLM 输出不是合法 JSON。
- 校验器拒绝输出。
- 快照覆盖不足且无法生成可信总结。

当 Provider 已配置并启用但本轮调用失败时，`fg-egress` 必须区分并返回稳定错误码：
`PROVIDER_OUTPUT_TRUNCATED`（例如 `finish_reason=length` 或 Responses
`max_output_tokens`，模型只产生推理内容或截断正文）、`EMPTY_LLM_CONTENT`（没有最终文本）、
`UPSTREAM_REJECTED`、`UPSTREAM_INVALID_RESPONSE`、`TIMEOUT` 等。`fg-agent` 只向
`/api/agent/reports/run` 响应和幂等记录暴露脱敏后的 `degradation {code,message}`，
不得回传 API 密钥、完整 Prompt、原始上游响应体或内部 IPC 错误细节；规则报告本身仍保持
固定 `agent-report/v1` 字段，不把诊断字段混入报告 JSON。

规则报告只使用快照事实：

- 高危未关闭险情数量。
- 多源规则触发数量、最高等级和待人工核对提示。
- 遥测摘要数量、覆盖缺口和数据源覆盖数量。
- 正常/异常模块数量。
- 证据未就绪数量。
- 固定风险阈值和固定安全建议。

降级报告 `generatedBy` 必须为 `rules`，并保留与 LLM 报告相同的 citations 约束。

## 8. 持久化方法

```text
agent.run.begin
agent.run.finish
agent.report_create
agent.report.get
agent.reports.list
agent.findings.list
agent.schedule_due
agent.task_upsert
```

- `agent.run.begin` 记录固定 `snapshotId`、报告类型、请求者、开始时间、`triggerType`（`MANUAL`/`SCHEDULED`）和可选 `scheduleId`；外部 HTTP 运行入口只能产生 `MANUAL`，不能伪造调度字段。
- `agent.run.finish` 记录成功/降级/失败、模型元数据摘要和耗时，不保存秘密或完整提示词；`begin` 成功后不得遗漏 `finish`。
- `agent.report_create` 保存校验通过的固定结构报告和 citations。
- `agent.task_upsert` 只允许写 Agent 自身任务、置顶、优先级和运行状态。
- `fg-agent` 独立线程轮询 `agent.schedule_due`，以内部 root 身份、新幂等键和 `SCHEDULED` 元数据触发态势报告；`agent_schedule` 初始首次运行延后，避免新环境启动瞬间与人工运行竞争。
- 不提供 `agent.tool_*`、`agent.context.*`、任意 prompt、SQL、URL 或文件查询方法。HTTP 运行入口也只接受固定 `reportType`/`siteId`，请求者由 `fg-core` 注入。

上述方法名是 v1 与 v2 共用的固定持久化契约。legacy `agent.tool_*` 与
`agent.context.*` 不属于该契约，任何模块都不得转发或兼容这些方法。`fg-core` 只向 `fg-agent` 转发固定 `agent.run`、`agent.chat`、查询和 Provider 路由；`fg-agent` 再按白名单调用 `fg-data` 的 `agent.*` 持久化方法。

## 9. 审计要求

至少记录：

- 谁在何时请求了哪种报告。
- 快照覆盖的场所、时间窗和事实数量。
- 是否使用 LLM、是否降级和校验失败类别。
- 报告 ID、风险等级和 citation 数量。
- 请求 trace id 与耗时。

不得记录完整提示词、密钥、设备凭据、媒体路径或未授权对象详情。

## 10. 验收门禁

1. 快照构建对无权限场所和越权对象返回不可见结果。
2. 快照大小和条数截断有测试。
3. LLM 无配置、超时、非法 JSON、越权 citation 和敏感信息均触发规则降级。
4. 规则报告与 LLM 报告通过同一 validator。
5. v2 产品路径不存在 tool-call 方法或自主查询循环。
6. 报告保存、查询、WebSocket 通知和审计可端到端验证。
7. 自然语言问询无固定 intent，LLM 与规则降级均通过 fact/citation/coverage/unsafe 文本校验。
8. Source、遥测摘要、规则触发和调度运行均可通过黑盒验证，且 Source Secret 不出现在快照或日志中。

## 11. 3.1 设备网络与事件驱动增量（已实现）

- 快照新增 `topology.nodes`、`topology.edges`、`topology.scenarios`、`topology.scenarioLinks`、`connectors`、`situationEvents` 事实；`factId` 为 `topology-node:{id}`、`topology-edge:{id}`、`scenario:{id}`、`connector:{instanceId}`、`situation:{seq}`。
- 规则报告新增：`SENSOR_FAULT_HYPOTHESIS`（传感器漂移/采样缺失/通信链路异常假设）、`RELATED_NODE_ANOMALY`、`CONNECTOR_UNHEALTHY`、`SCENARIO_IMPACT`；发现与建议必须绑定快照事实，假设语义不得写成确定根因。
- 用户可编辑的节点名称、场景名称、连接器名称与备注进入报告前做不安全文本清洗与长度截断，避免 validator 失败或注入 URL/HTML/Markdown/凭据模式。
- 业务动作发生后，`fg-core` 通知 `fg-agent`；Agent 通过 `agent.event.cursor`/`events.recent` 读取事件、触发 `EVENT` 运行并保存 `agent_event_brief`（标题、摘要、建议、引用、假设）。游标只推进到已处理事件的最大 seq；调度器为兜底而非主刷新。
- `fg-agent` 仍不打开 SQLite、不读取媒体、不直连协议、不接收 Secret；统一 Incident、多源证据、人工上报与 Phase 5 AI 辅助仍为 `TARGET / NOT IMPLEMENTED`。
