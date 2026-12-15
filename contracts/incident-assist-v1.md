# FactoryGuard Incident Assist v1 契约

- 状态：`DRAFT / TARGET / NOT IMPLEMENTED`
- 契约版本：`factoryguard.incident-assist/v1`
- 冻结日期：2026-12-15
- 适用阶段：3.1 Phase 0
- 提供者：`fg-core`（上下文构建、LLM 编排和输出校验）；`fg-data`（统一险情、来源关系、证据索引、AI 运行和人工决定持久化）；`fg-egress`（唯一 LLM 出站）
- 关联：`ingress-v1.md`、`source-type-v1.md`、`telemetry-v1.md`、`risk-rule-v1.md`、`http-api-v2-draft.md`、`ipc-v2-draft.md`、`permission-catalog-v1.md`
- 当前事实：本文定义 3.1 的统一险情、人工上报、无状态 AI 辅助、输出校验和规则降级目标。3.1 业务尚未实现；在 Phase 4/5 的 CTest、黑盒证据和状态文档更新前，不得把本文条目写成当前能力。

## 1. 目的与不变量

3.1 将业务中心从“视频频道”切换为“统一险情 Incident”。视频只是来源之一；传感器、消防事件、视频分析事件、人工上报和系统规则都属于同级输入。

本契约冻结以下不变量：

- AI 不能直接创建险情；人工上报接口负责创建险情。
- AI 不能触发阈值告警、决定权限、改变险情状态、通知外发、关闭险情或控制设备。
- AI 只输出经过 schema、引用、动作目录、覆盖度和敏感内容校验的建议。
- 每轮 AI 任务都从数据库当前授权事实重新构建上下文，不维护聊天历史或通用记忆。
- 不提供 tool schema、tool-call loop、自主查询、数据源选择或身份切换。
- Provider 超时、429、非法 JSON 或校验失败时降级为确定性规则摘要，不阻塞险情主链。
- AI 建议必须由人明确接受或拒绝；决定进入审计，且同一建议只能有一个最终决定。
- 任何未执行测试、未实现的 P1 能力和真实 Provider 联调都不得表述为已验收。

## 2. 统一险情与多源证据

### 2.1 实体关系

```text
Incident
  -> IncidentSource
  -> IncidentEvent
  -> IncidentProviderEvidence
  -> IncidentAction
  -> AiAssistRun
       -> AiAssistDecision
```

视频证据继续保存在现有 `evidence_clip`；非视频证据和统一证据索引使用 `incident_provider_evidence`。所有关系必须可追溯到原始 Ingress 消息、标准化事件或人工上报记录。

### 2.2 Incident 最小字段

```text
id
incidentNo
siteId
areaId
primarySourceId nullable
channelId nullable       // 仅视频兼容字段
incidentType nullable
title
description
status
severity
occurredAt
version
createdAt
updatedAt
```

要求：

- `areaId` 必填，且必须属于 `siteId`。
- `channelId` 可以为空，只作为旧视频查询兼容字段，不得成为所有险情的硬约束。
- `primarySourceId` 可以为空，但非空时必须引用 `source(id)`；无视频险情不得伪造频道或摄像头。
- `version` 每次险情状态或关键字段变更递增，供 AI 上下文和输出校验使用。
- 险情至少有一个来源依据：规则触发、标准化事件、人工上报或系统事件；不得出现无来源险情。

### 2.3 IncidentSource

`incident_source` 按需求模型保存：

```text
incidentId
sourceKind
sourceId
relationType
createdAt
```

枚举：

- `sourceKind`：`DEVICE`、`SENSOR`、`CHANNEL`、`MANUAL`、`SYSTEM`
- `relationType`：`TRIGGER`、`CORRELATED`、`EVIDENCE`、`MANUAL_REPORT`

约束：

- `sourceKind` 与 `sourceId` 必须成对合法：`DEVICE`/`SENSOR` 引用通用 Source；`CHANNEL` 引用现有 Channel；`MANUAL` 引用人工上报记录；`SYSTEM` 引用规则或系统组件标识。
- 同一险情可关联多个 Source；同一 Source 也可参与多个险情。
- `(incidentId, sourceKind, sourceId, relationType)` 建立唯一约束，重复关联返回已有关联，不得插入重复行。
- 关系只增不删；P1 拆分/合并操作必须记录操作前后关系和审计，不得删除原始事件。
- 不同 Site/Area 的 Source 不得误关联到同一险情，除非未来有显式的跨区域关联策略和审核批准。

### 2.4 IncidentProviderEvidence

`incident_provider_evidence` 保存统一的多源证据索引：

```text
id
incidentId
evidenceKind
sourceId
status
metadataJson
sha256
createdAt
```

`evidenceKind` 至少允许：

- `VIDEO_CLIP`：引用现有视频证据或媒体任务；
- `SENSOR_SERIES`：冻结的传感器时间窗摘要；
- `SOURCE_EVENT_SET`：一组标准事件的不可变摘要；
- `MANUAL_REPORT`：人工上报原文和结构化字段；
- `SYSTEM_SNAPSHOT`：规则触发、覆盖度或系统状态快照。

要求：

- `metadataJson` 是服务端生成的白名单结构化元数据，不保存密钥、RTSP URL、UDS、绝对路径、任意 SQL、完整原始日志或 HTML/脚本。
- `SENSOR_SERIES` 至少冻结：时间范围、Point、样本数、最小值/最大值/末值、质量码计数、序列号范围、单位、窗口 Hash 和序列化内容 SHA-256。
- `SOURCE_EVENT_SET` 至少冻结事件 ID、来源、类型、严重度、发生时间和摘要 Hash。
- `sha256` 覆盖实际证据内容的稳定序列化结果；证据未就绪时为 `null`，不得用空字符串伪装校验值。
- `status` 记录 `PENDING`、`READY`、`FAILED`、`EXPIRED` 等生命周期；失败时保留 `failureCode`（放入白名单 metadata），不得删除已有索引。
- 视频证据仍可由 `evidence_clip` 保存文件级信息并通过本表建立统一证据引用；证据下载权限仍须同时满足 `evidence.view` 和 `evidence.export`。

## 3. 人工上报

### 3.1 端点与权限

```text
POST /api/incidents/manual
```

必须同时满足：

- 有效浏览器会话和 CSRF；
- `incident.report`；
- 目标 Site 在会话授权范围内；
- 请求者身份由会话注入，不能由请求体覆盖。

### 3.2 请求模型

```json
{
  "siteId": "site-demo",
  "areaId": "area-pump-room",
  "channelId": null,
  "title": "泵房出现积水",
  "description": "巡检人员发现地面已有明显积水，排水泵未启动",
  "severity": "high",
  "occurredAt": "2026-12-14T10:08:00Z",
  "clientRequestId": "uuid",
  "aiRunId": null
}
```

字段约束：

- `siteId`、`areaId` 必填且 Area 必须属于 Site。
- `channelId` 可空；非空时必须属于同 Site 且可被当前用户访问。
- `title`、`description` 为服务端长度白名单内的纯文本；不得接受 HTML、脚本、SQL、URL 或设备凭据。
- `severity` 只允许 `low`、`medium`、`high`、`critical`。
- `occurredAt` 为 UTC ISO 8601，必须满足允许的未来/历史时间偏差策略。
- `clientRequestId` 是用户级幂等键，长度和字符集受控；同用户同幂等键同请求返回原结果，不同正文返回 `409 CONFLICT`。
- `aiRunId` 只能引用同一请求用户、同一 Site、同一草稿任务、已成功完成、校验通过且尚未被消费的 `AiAssistRun`。

### 3.3 创建与审计

- 人工上报接口创建险情，AI 不创建险情；创建时写入 `incident_source`（`sourceKind=MANUAL`、`relationType=MANUAL_REPORT`）、人工上报证据索引和审计。
- 若提供有效 `aiRunId`，`fg-data` 在创建险情事务内原子标记该 AI 运行被消费；并发重复消费返回 `409 CONFLICT`，不得产生两个险情或重复消费。
- 成功创建返回 `201 Created`；合法幂等重放返回 `200 OK` 及原险情摘要，不重复写入来源或审计。
- 审计记录请求者、`clientRequestId`、险情 ID、`aiRunId`（如有）、结果和 traceId；不得记录完整敏感文本或任何密钥。

## 4. 无状态 AI 工作流

### 4.1 固定调用形式

```text
AI(mode, authorized_context, policy_pack) -> validated_output
```

- 每次任务由 `fg-core` 重新构建授权上下文；浏览器不能传入历史对话、上一轮输出、任意 SQL、任意 URL 或任意查询参数。
- 不维护聊天历史管理器；不使用“记忆”拼接 past messages。
- 业务连续性来自数据库中的 Incident 状态、IncidentSource、IncidentEvent、ProviderEvidence、IncidentAction、遥测摘要、已采纳建议和审计时间线。
- 被拒绝、仅展示、已过期或不属于当前用户/Site 的历史建议不得默认进入新上下文。
- `fg-core` 只通过受权限保护的 UDS 调用 `fg-data` 获取必要事实，并调用 `fg-egress` 的既有 `egress.llm.complete` allow-list 出站能力；不新增任意 URL 代理或工具调用接口。

### 4.2 P0/P1 任务枚举

P0：

- `INCIDENT_DRAFT`：把人工自由文本转为结构化险情草稿；
- `INCIDENT_ASSESS`：对已存在险情做多源解释、风险摘要和允许动作建议。

P1（保留枚举，未冻结输出 schema，未实现）：

- `RESOLUTION_DRAFT`：整理处置结果草稿；
- `SHIFT_HANDOVER`：生成班次交接摘要。

P1 任务在实现前必须补版本化输出 schema 和负向测试，不能借用 P0 schema 静默扩展字段。

### 4.3 上下文最小集合

`INCIDENT_ASSESS` 上下文至少包含：

```json
{
  "schemaVersion": "incident-assist-context/v1",
  "mode": "INCIDENT_ASSESS",
  "generatedAt": "2026-12-14T10:10:00Z",
  "site": {},
  "area": {},
  "incident": {},
  "sources": [],
  "events": [],
  "telemetrySummaries": [],
  "videoEvidence": [],
  "actions": [],
  "allowedActions": [],
  "coverage": {
    "complete": true,
    "missingSources": [],
    "notes": []
  }
}
```

`INCIDENT_DRAFT` 上下文只包含：当前用户授权的 Site/Area 摘要、人工输入文本、最小化的现有选项目录和覆盖度信息；不得为了草稿任务加载无关险情、其他 Site 数据或完整历史。

### 4.4 上下文禁止项与脱敏

上下文不得包含：

- 密码、API Key、Token、Secret、Cookie、私钥或设备凭据；
- UDS 名称、绝对路径、内部 IP、RTSP URL 或媒体文件路径；
- 任意 SQL、脚本、HTML、模板执行表达式或动态库名称；
- 完整原始日志、无上限高频遥测或完整原始 Ingress 报文；
- 浏览器提供的历史对话、其他用户私有草稿或越权 Site 数据。

上下文必须使用服务端生成的白名单字段和聚合摘要。每项事实应有稳定 `factId`，并保留来源类型、时间范围和覆盖度；`telemetrySummaries` 遵循 `telemetry-v1.md` 的字段和上限。

### 4.5 Context Hash

`fg-core` 对除 `generatedAt`、traceId 和传输元数据之外的上下文按固定字段顺序做规范化 JSON 并计算 SHA-256，作为 `contextHash`。同一 `incidentVersion`、同一事实和同一授权范围应得到稳定 Hash。LLM 输出必须原样返回该 `contextHash`；不匹配或缺失时整份输出拒绝并降级。

## 5. AI 草稿流程

```text
POST /api/incidents/ai/draft
```

流程固定为：

1. 用户输入自由文本，服务端做长度、编码和敏感内容基础校验。
2. `fg-core` 校验 `ai.incident.draft` 和 Site 范围，构建最小授权上下文。
3. `fg-data` 创建 `ai_assist_run`（`mode=INCIDENT_DRAFT`、`incidentId=null`、`incidentVersion=null`），按 `(requesterUserId, idempotencyKey)` 幂等。
4. `fg-egress` 调用 allow-list 内 LLM Provider。
5. `fg-core` 按本契约做 schema、引用、覆盖度和敏感内容校验。
6. 返回结构化草稿供用户修改站点、区域、标题、严重度和描述；草稿不是险情。
7. 用户再次确认后调用 `POST /api/incidents/manual` 才创建险情。

AI 草稿响应不得自动保存为 Incident，不得直接触发规则，也不得自动通知任何人。

## 6. AI 多源研判流程

```text
POST /api/incidents/{id}/ai/assess
```

流程：

1. `fg-core` 校验 `incident.view`、`ai.incident.assess`、Incident 归属 Site 范围和权限。
2. `fg-core` 从 `fg-data` 读取当前 Incident、来源关系、事件、遥测摘要、视频证据摘要、动作时间线和规则触发摘要，并计算 `incidentVersion` 与 `contextHash`。
3. `fg-data` 幂等创建 `ai_assist_run`；`incidentId` 和 `incidentVersion` 绑定本次上下文。
4. `fg-egress` 以固定提示词模板和 `policy_pack` 调用 Provider。
5. `fg-core` 校验输出；合法则 `fg-data` 记录完成结果，非法/超时则记录失败类别并生成规则降级摘要。
6. 前端只展示校验后的建议，必须由具备权限的人员接受或拒绝。
7. 接受建议只写入 `ai_assist_decision` 和审计，不自动改变险情状态、不自动通知、不自动控制设备；后续处置动作仍走既有险情动作接口和权限检查。

## 7. 输出 Schema 与校验

### 7.1 Exact-key 原则

不同 `mode` 使用独立 schema；每份输出的顶层字段必须是该 schema 的 exact keys。未知顶层字段、缺失必填字段、类型错误、null 出现在非 nullable 字段、超长字符串均使整份输出拒绝，不得部分保留。

### 7.2 `INCIDENT_DRAFT` 输出

```json
{
  "schemaVersion": "incident-draft/v1",
  "mode": "INCIDENT_DRAFT",
  "contextHash": "sha256-hex",
  "siteId": "site-demo",
  "areaId": "area-pump-room",
  "title": "泵房出现积水",
  "description": "巡检人员发现地面已有明显积水，排水泵未启动",
  "suggestedSeverity": "high",
  "suggestedIncidentType": "flooding_risk",
  "missingFields": [],
  "reviewRequired": true,
  "generatedBy": "llm",
  "disclosure": "AI 辅助建议，必须由人工确认"
}
```

- 顶层不得出现 `incidentId`、`status`、`actions`、`permissions` 或任何自动执行字段；草稿不能创建险情。
- `siteId`、`areaId` 必须来自当前授权上下文的可选值，不能越权指向其他 Site/Area。
- `missingFields` 只能列出预定义字段名；`reviewRequired=true` 时 UI 必须提示人工复核。

### 7.3 `INCIDENT_ASSESS` 输出

```json
{
  "schemaVersion": "incident-assess/v1",
  "mode": "INCIDENT_ASSESS",
  "incidentId": "incident-1",
  "incidentVersion": 7,
  "contextHash": "sha256-hex",
  "summary": "水位持续超过阈值，泵状态为 OFF，建议优先核实排水泵。",
  "riskAssessment": "泵房存在持续积水风险。",
  "suggestedActions": [
    {
      "actionCode": "VERIFY_PUMP_STATUS",
      "rationale": "水位超阈值且泵状态为 OFF。",
      "factIds": ["telemetry:water-sensor-01:water_level:..."],
      "reviewRequired": true
    }
  ],
  "missingInformation": [],
  "coverage": {
    "complete": true,
    "missingSources": []
  },
  "reviewRequired": true,
  "generatedBy": "llm",
  "disclosure": "AI 辅助建议，必须由人工确认"
}
```

- `incidentId`、`incidentVersion`、`contextHash` 必须与本次 `ai_assist_run` 和当前险情一致；险情版本变化时旧运行结果不得冒充当前结果。
- `suggestedActions` 只能使用服务端 `policy_pack` 下发的 `allowedActions[].code`；未知动作代码使整份输出拒绝，不得丢弃未知项后保留其余项。
- 每个 `factIds` 必须引用当前上下文中存在的 `factId`，不得自造、跨 Site 拼接或引用其他用户上下文。
- `coverage` 必须与上下文覆盖度一致；当 `coverage.complete=false`、缺失来源或覆盖不足时，不得声称“正常”“安全”或“无风险”，且必须 `reviewRequired=true`。
- 不得包含 `confidence`、`score` 等 LLM 自报数值作为决策依据；需要人工复核时使用 `reviewRequired=true`。

### 7.4 通用安全校验

所有模式都必须执行：

1. 严格 JSON 解析，拒绝重复键、NaN/Infinity、非 UTF-8 和超长输出。
2. exact top-level keys 和字段类型校验。
3. `schemaVersion`、`mode`、`incidentId`（适用时）、`incidentVersion`（适用时）和 `contextHash` 校验。
4. 所有 `factId` 和 citation 必须来自当前上下文；未知或过期引用整份拒绝。
5. 所有 `actionCode` 必须来自 `allowedActions`；禁止创建动作、删除动作、隐藏动作或自由文本动作。
6. 禁止输出 URL、SQL、HTML、脚本、路径、UDS、内部 IP、Secret、Token、密码或设备凭据。
7. 禁止声称“已处置”“已通知”“已关闭”“已控制设备”或“已发送”；AI 只能给出建议。
8. 禁止把缺失数据当作正常值，禁止在覆盖不完整时推断“无风险”。
9. 校验失败不得把原始 LLM 输出写入前端、日志或审计详情；只记录固定 `validationCode`、失败类别、模型标识和运行 ID。

## 8. 规则降级

以下任一情况必须降级：

- `fg-egress` 或 Provider 不可用；
- 超时、网络错误、HTTP 429 或上游非 2xx；
- 非法 JSON、重复键、截断输出；
- schema、引用、动作、覆盖度或安全内容校验失败；
- 上下文不完整但仍需向操作员提供摘要。

降级要求：

- 返回 `providerMode=rules`、`generatedBy=rules` 的固定规则摘要卡；
- 明确显示“AI 不可用，当前为规则摘要”，不伪装为 LLM 结论；
- 不使用 LLM 输出中的任何字段；不提供未校验的动作建议；
- 不阻塞险情列表、详情、人工处置、证据查看和下载；
- `ai_assist_run` 记录固定失败类别或 `validationCode`，不记录完整 prompt、上下文正文或敏感输入；
- 降级摘要仍受 Site、Incident 权限和数据最小化约束。

## 9. 持久化、幂等与人工决定

### 9.1 AiAssistRun

`ai_assist_run` 至少包含：

```text
id
requesterUserId
siteId
incidentId nullable
mode
incidentVersion nullable
schemaVersion
contextHash
idempotencyKey
providerMode
modelId
promptVersion
status
outputJson
validationCode
createdAt
completedAt
```

约束：

- 唯一约束 `(requesterUserId, idempotencyKey)`；同键同请求返回原运行，不同请求/正文返回 `409 CONFLICT`。
- 所有 LLM 调用接口都必须支持 `Idempotency-Key` HTTP 头。
- `status` 允许 `RUNNING`、`COMPLETED`、`DEGRADED`、`FAILED`；不得把降级写成 `COMPLETED` 的 LLM 成功。
- `outputJson` 只保存校验后的结构化输出或固定规则摘要，不保存 Secret、完整 prompt、完整原始上下文或设备凭据。
- `incidentVersion` 在险情类任务中必填；险情状态变化后旧运行不能作为当前建议直接采纳。

### 9.2 AiAssistDecision

`ai_assist_decision` 至少包含：

```text
runId
suggestionId
decision
editedText
actorUserId
createdAt
```

约束：

- `decision` 只允许 `ACCEPTED` 或 `REJECTED`。
- 同一 `(runId, suggestionId)` 只能有一个最终决定；重复提交返回 `409 CONFLICT`。
- 决策者必须具有 `ai.incident.decide`、目标 Incident 的相应读取/处置权限和 Site 范围；采纳建议不能绕过原有 `incident.handle` 等动作权限。
- 接受建议只记录人工决定和审计，不自动调用通知、不自动关闭险情、不自动控制设备。
- 拒绝的建议不得进入下一次上下文；跨用户、跨 Site 查询决策返回 `403`，不泄漏对象存在性。

## 10. API 与权限目标

以下路由属于 3.1 目标，当前尚未实现：

| Method | Path | 权限 |
| --- | --- | --- |
| POST | `/api/incidents/manual` | `incident.report` + Site scope |
| POST | `/api/incidents/ai/draft` | `ai.incident.draft` + Site scope |
| POST | `/api/incidents/{id}/ai/assess` | `incident.view` + `ai.incident.assess` + Site scope |
| POST | `/api/incidents/{id}/ai/resolution-draft` | P1；`incident.handle` + AI 权限 |
| GET | `/api/ai/runs/{id}` | 运行所有者或明确授权，且不得跨 Site |
| POST | `/api/ai/runs/{id}/decisions` | `ai.incident.decide` + Incident 权限 + Site scope |
| POST | `/api/ai/handover` | P1；`ai.handover.generate` + Site scope |

通用要求：

- 状态变更请求校验会话、CSRF、权限和 Site 范围；机器 Ingress 不使用浏览器会话或用户权限表。
- 浏览器不得提供 `requesterUserId`、`isRoot`、`allowedActions`、`contextHash` 或模型参数来覆盖服务端事实。
- 所有 LLM 调用路由必须支持 `Idempotency-Key`；重复键返回原运行或 `409 CONFLICT`。
- 错误响应遵循 `error-codes.md`；语义校验失败使用 `422 VALIDATION_FAILED`，授权失败使用 `403 FORBIDDEN`，对象不存在或越权时不泄漏存在性。
- 成功和失败均进入审计；审计不记录密钥、完整 prompt、完整人工文本或敏感上下文。

## 11. 可观测性与审计

系统指标至少记录：

- AI 调用成功率、Provider 失败率、规则降级率、P95 延迟；
- Token 和估算成本（不记录 prompt 内容）；
- validator 失败原因分布；
- AI 建议接受/拒绝数量和待复核数量；
- 上下文覆盖度不完整比例。

审计事件至少包含：

- `ai.run.created`、`ai.run.completed`、`ai.run.degraded`、`ai.run.failed`；
- `ai.decision.accepted`、`ai.decision.rejected`；
- 人工上报创建及其 `aiRunId` 消费结果。

审计只记录运行 ID、任务模式、Incident ID、版本、`contextHash`、`validationCode`、结果和 traceId，不得记录 Secret、Token、完整提示词或完整人工输入。

## 12. 实现门禁

### Phase 4（人工上报与 AI 草稿）

- `POST /api/incidents/manual` 的会话、CSRF、权限、Site 范围、幂等和审计测试通过；
- `aiRunId` 只能引用同用户、同 Site、同草稿任务且未消费的运行，跨用户/跨 Site/重复消费全部拒绝；
- AI 草稿不能创建险情；Provider 失败时人工上报仍可成功；
- `ai_assist_run` 的幂等、冲突、失败状态和输出脱敏有 CTest/黑盒证据。

### Phase 5（AI 多源研判）

- 无状态上下文构建、`contextHash`、`incidentVersion` 和 fact/citation 校验有正负向测试；
- exact schema、未知动作、跨用户、跨 Site、恶意 prompt injection、URL/SQL/HTML/路径/Secret 注入全部拒绝；
- `coverage` 不完整时不得声称正常；Provider 超时/429/非法 JSON/validator 失败均降级为规则摘要；
- 接受/拒绝决定只能写入一次，且不自动改变险情状态、不自动通知、不自动控制设备；
- 真实 Provider 联调、AI 质量评测和未执行项必须如实记录，不能以 mock 结果替代现场验收。
