# FactoryGuard HTTP/WebSocket API v2 Draft

- 状态：`PARTIAL IMPLEMENTATION / DRAFT`；3.1 Phase 1 Source/Ingress 与 Phase 2 遥测/规则路由为 `IMPLEMENTED / PHASE 1–2`；控制台用户管理、自助改密、拓扑展示与险情只读辅助摘要增量已实现；Phase 3+ 统一险情、人工上报和 Phase 5 无状态 AI 辅助路由仍为 `TARGET / NOT IMPLEMENTED`
- 契约版本：`http/v2`
- 冻结日期：2026-11-30
- 提供者：`fg-core`
- 当前事实：本文冻结 `fg-core` 的系统、Agent、Provider、WebSocket、3.1 Phase 1 Source/Ingress 和 Phase 2 遥测/RiskRule 路由语义；实现完成度必须以 CTest、黑盒报告、[`3.1 Phase 1 实现与验证`](../docs/architecture/FactoryGuard_智守3.1_Phase1实现与验证.md)、[`3.1 Phase 2 实现与验证`](../docs/architecture/FactoryGuard_智守3.1_Phase2实现与验证.md) 和 3.0 历史状态文档为准。未执行的验证不得写成通过。

本文冻结 v2 目标，并记录当前迁移中的实现边界。浏览器只访问 `fg-core`，不直接访问任何 C++ 模块、Unix Domain Socket、SQLite、媒体目录或摄像头地址。未实现的条目不得因本文件存在而被视为已通过验收。

## 1. 通用规则

- 默认监听 `127.0.0.1:9995`；生产环境由 TLS 终止层或 `fg-core` 自身启用 HTTPS。
- 除 bootstrap、登录、健康检查和静态资源外，均要求有效 HttpOnly 会话 cookie。
- 所有状态变更请求要求 `X-CSRF-Token`。
- 授权使用显式 permission key 和场所范围，不使用角色模板。
- 错误格式与 `error-codes.md` 一致；403 不返回对象存在性。
- 响应不得包含密码、密钥、完整媒体路径、真实 RTSP URL、设备凭据或内部 IPC 信息。
- SPA 路由支持直接刷新 `/login`、`/preview`、`/incidents` 等路径，并回退到 `index.html`。
- 静态文件服务必须防止路径穿越。

## 2. 身份与系统

| Method | Path | Permission |
| --- | --- | --- |
| GET | `/health` | public |
| GET | `/api/bootstrap/status` | public |
| POST | `/api/bootstrap/root` | one-time setup header + runtime bootstrap key |
| POST | `/api/auth/login` | public |
| POST | `/api/auth/logout` | authenticated |
| POST | `/api/auth/change-password` | authenticated (self-service) |
| GET | `/api/me` | authenticated |
| GET | `/api/sites` | authenticated; scoped |
| GET | `/api/system/integrity` | root |
| POST | `/api/system/backup` | root |

Bootstrap 和登录语义沿用 v1，但实现必须位于 `fg-core`，秘密摘要和校验由 `fg-data` 完成。

## 3. 设备、频道与预览

| Method | Path | Permission |
| --- | --- | --- |
| GET | `/api/channels` | `media.preview.view` + site scope |
| GET | `/api/devices` | `device.view` + site scope |
| POST | `/api/devices/discover` | `device.manage` |
| POST | `/api/devices/import` | `device.manage` + `channel.manage` + site scope |
| PUT | `/api/devices/{id}` | `device.manage` + site scope |
| POST | `/api/channels/{id}/hls-session` | `media.preview.view` + site scope |
| GET | `/api/hls/{sessionId}/index.m3u8` | bound HLS session |
| GET | `/api/hls/{sessionId}/{segment}` | bound HLS session |

HLS 响应：

- playlist 使用 `application/vnd.apple.mpegurl`。
- segment 使用 `video/mp2t` 或 fMP4 对应 MIME。
- 禁止缓存鉴权失败的媒体。
- `fg-core` 必须从 `fg-media` 流式转发，不得把媒体文件路径暴露给浏览器。
- 慢客户端或断开连接必须触发取消/关闭，不得阻塞其他会话。

## 4. 事件、险情和证据

| Method | Path | Permission |
| --- | --- | --- |
| POST | `/api/events/ingest` | root 或 simulator HMAC |
| GET | `/api/incidents` | `incident.view` + scope |
| GET | `/api/incidents/{id}` | `incident.view` + scope |
| GET | `/api/incidents/{id}/assist` | `incident.view` + scope; read-only summary/suggestions |
| POST | `/api/incidents/{id}/actions` | action-specific permission |
| GET | `/api/incidents/{id}/evidence/{clipId}` | `evidence.view` + `evidence.export` + scope |
| GET | `/api/incidents/{id}/evidence/{clipId}/download` | `evidence.view` + `evidence.export` + scope |

证据下载必须支持单 Range 请求：

- 返回 `Accept-Ranges: bytes`。
- 合法 Range 返回 `206 Partial Content`、`Content-Range` 和正确长度。
- 多个 Range 首版可返回 `416` 或完整 200，但不得错误拼接。
- `HEAD` 与 `GET` 的元数据一致。
- 完整下载完成后审计 SHA-256 和对象大小，不在日志中打印路径。

## 5. 用户与权限

| Method | Path | Permission |
| --- | --- | --- |
| GET | `/api/users` | root |
| POST | `/api/users` | root |
| PUT | `/api/users/{id}` | root; display name only |
| POST | `/api/users/{id}/status` | root; ACTIVE/DISABLED, root protected |
| POST | `/api/users/{id}/reset-password` | root; non-root only, revokes sessions |
| GET | `/api/permissions` | root |
| GET | `/api/users/{id}/permissions` | root |
| PUT | `/api/users/{id}/permissions` | root |
| PUT | `/api/users/{id}/scopes` | root |
| GET | `/api/audit` | `audit.view` |

- 系统只有一个应用 root。
- 非 root 默认零权限，由 root 逐用户、逐项授权。
- 不存在角色表、角色模板或由角色隐式派生的权限。
- `ops.server.view` 不参与预览授权；预览使用 `media.preview.view` + 场所范围。
- 证据查看与证据导出分离，下载必须同时具备 `evidence.view` 和 `evidence.export`。
- `POST /api/users`、用户更新/状态/密码重置/权限/场所范围路由必须校验会话、CSRF、root 身份，并由 `fg-core` 注入真实 `requesterUserId`；浏览器不得提供或覆盖该字段。
- 非 root 用户写请求一律返回 `403`，不得把权限判断只留给下游模块。
- root 账号不可通过管理员状态或重置密码路由停用/重置；root 只能通过 `/api/auth/change-password` 自助改密。
- `POST /api/auth/change-password` 校验当前密码，新密码 12–128 位且不得与当前密码相同；成功后撤销该用户全部会话并清除 `fg_session`/`fg_csrf` Cookie。
- `POST /api/users/{id}/reset-password` 用于用户忘记密码场景：由 root 设置临时密码，默认 `requireChange=true`，撤销该用户全部会话；用户下次登录必须改密。
- `GET /api/users` 返回 `mustChangePassword`、`createdAt`、`updatedAt` 供管理界面展示；不得返回密码哈希或任何秘密。
- `GET /api/incidents/{id}/assist` 只读聚合已有固定快照报告、事件摘要、规则建议、关联拓扑/场景/业务事件；不创建 AI 运行、不自动改变险情状态、不发送通知或控制设备，不是 Phase 5 `ai.incident.assess` 已实现声明。

## 6. 运维

| Method | Path | Permission |
| --- | --- | --- |
| GET | `/api/ops/status` | `ops.server.view` |
| GET | `/api/ops/metrics` | `ops.server.view` + field permission |
| GET | `/api/ops/alerts` | `ops.server.view` + `ops.alert.view` |
| POST | `/api/ops/alerts/{id}/ack` | `ops.server.view` + `ops.alert.ack` |
| POST | `/api/ops/modules/{name}/restart` | root |

非 root 的 ops 状态响应必须裁剪主机名、绝对路径、进程命令行和其他敏感字段。
`fg-core` 的 `/health` 聚合 `fg-data`、`fg-discovery`、`fg-media`、`fg-ops`、
`fg-egress`、`fg-agent`、supervisor 和自身状态（共八个产品进程）；任一必备模块不可用时总体状态为
`DEGRADED`，但健康接口本身仍返回可解析的逐模块结果。
模块重启只能通过 supervisor 管理 socket 发起，浏览器不得指定可执行文件、参数、PID 或信号。

## 7. Agent 固定报告

| Method | Path | Permission |
| --- | --- | --- |
| GET | `/api/agent/situation` | `agent.view` + site scope |
| POST | `/api/agent/chat` | `agent.view` + `agent.chat.use` + site scope |
| POST | `/api/agent/reports/run` | `agent.view` + site scope |
| GET | `/api/agent/reports` | `agent.report.view` |
| GET | `/api/agent/reports/{id}` | `agent.report.view` + scope |
| GET | `/api/agent/findings` | `agent.finding.view` + scope |
| GET | `/api/agent/provider` | `agent.provider.manage` |
| PUT | `/api/agent/provider` | `agent.provider.manage` |
| POST | `/api/agent/provider/test` | `agent.provider.manage` |
| POST | `/api/agent/notifications/email/draft` | `agent.notification.draft` + report scope |
| GET | `/api/agent/notifications/email/{id}` | `agent.notification.draft` + draft owner/scope |
| POST | `/api/agent/notifications/email/send` | `agent.notification.send`; `fg-data` additionally checks `agent.report.view` and `integration.smtp.send` |

当前状态：三个 Provider 路由均已接入 `fg-core`，并有字段白名单、权限、CSRF、密钥脱敏和连接测试夹具；固定快照 Agent 路由由 `fg-core` 转发给独立 `fg-agent`。`fg-agent` 构建固定快照并通过白名单调用 `fg-egress` 的 `egress.llm.complete`，非法或不可用输出降级为规则报告，再通过 `fg-data` 持久化；`fg-core` 只负责入口校验、路由和 WebSocket 通知。邮件草稿、查询和确认发送路由已接入 `fg-core`，并由 C++ selftest 覆盖创建、内容自审核、一次性令牌、幂等确认、Outbox 成功/拒绝/超时、状态持久化和事件脱敏；这仍不等于真实企业 SMTP 或现场投递已验收。

邮件草稿请求只允许 `reportId`、`templateId`、`recipients`。`fg-core` 从已发布报告生成 subject/body，浏览器不能覆盖正文、审核结果或内容哈希。GET 只返回白名单字段，不返回确认令牌、令牌摘要、请求者或 SMTP 配置。确认请求只允许 `draftId`、`contentHash`、`confirmationToken`、`idempotencyKey`；成功响应只表示 `CONFIRMED` 且已入队，不得返回或展示 `SENT`。

运行请求只允许：

```json
{"reportType":"situation","siteId":"site-demo"}
```

`POST /api/agent/reports/run` 必须携带 HTTP 头 `Idempotency-Key`。键长度为 8–128，且只能包含 `[A-Za-z0-9:._-]`；缺失或含非法字符均返回 `400`。HTTP 解析器按协议去除头值外围可选空白后，应用仍校验规范化值的长度和字符集。`reportType` 只能是 `situation`。请求对象只允许 `reportType`、`siteId` 两个字段；出现任意额外字段（包括 history、tool、query、SQL、URL、requesterUserId、userId 或其他身份字段）一律返回 `400`。请求者身份只能由 `fg-core` 根据当前会话注入，浏览器不得覆盖。

`fg-core` 对规范化后的 `{reportType,siteId}` 计算 SHA-256 `requestHash`，并把键、哈希和会话注入的请求者身份一并转发给 `fg-agent`；`fg-agent` 再以相同字段调用 `fg-data` 的 `agent.run.begin`。同一请求者、同一 `Idempotency-Key` 的语义固定如下：

- 相同键、相同 `requestHash`、运行仍为 `RUNNING`：返回 `409 CONFLICT`，`retryable=true`，不得启动第二次快照、Provider 调用或 `agent.run`。
- 相同键、相同 `requestHash`、运行已成功完成：返回原 `runId`、`reportId`、`mode` 和嵌入 `report`，并标记 `replayed=true`；不得再次调用 Provider 或创建报告。
- 相同键、不同 `requestHash`、场所或报告类型：返回 `409 CONFLICT`，不得把旧结果用于新请求。
- 同键运行已失败：返回 `409 CONFLICT`，客户端必须使用新键；失败键不得自动重启。

成功响应固定包含 `replayed` 布尔值。首次执行返回 `false`，持久化成功后的重放返回 `true`。重放仍要求当前会话拥有 `agent.view` 和对目标场所的范围，但使用幂等记录中嵌入的已持久化报告，不额外要求普通报告查询的 `agent.report.view`；普通 `GET /api/agent/reports/{id}` 权限不变。

一次运行只生成一个 `snapshotId`，由 `fg-agent` 生成并贯穿 `agent.run.begin`、快照、报告、`agent.report_create` 和 `agent.run.finish`。`fg-agent` 在 `agent.run.begin` 成功后必须保证所有退出路径都尝试调用 `agent.run.finish` 并写入 `FAILED`，包括快照构建、持久化和内部异常。成功完成时 `agent.run.finish` 必须同时提交 `reportId` 和 `mode`，由 `fg-data` 原子更新运行状态与幂等记录。

运行接口同步完成一次快照、固定提示词调用/规则降级、校验和持久化，并返回：

```json
{
  "runId": "uuid",
  "reportId": "uuid",
  "mode": "rules",
  "report": {},
  "replayed": false,
  "degradation": {
    "code": "PROVIDER_OUTPUT_TRUNCATED",
    "message": "模型输出被截断，未生成最终 JSON 正文；请提高最大输出 Token 后重试。"
  }
}
```

`mode` 只能是 `llm` 或 `rules`。HTTP 响应不得只返回 `queued`；若上游失败，
必须返回确定性规则报告或明确错误，不得伪造完成。成功后仍通过 WebSocket 广播
`agent.report.ready`，供其他已打开页面刷新，但调用页面不依赖该通知取得结果。
当 Provider 已配置并启用、但本轮 LLM 调用失败而回退为规则报告时，响应必须包含可选的
`degradation` 对象，给出 `error-codes.md` 中的稳定错误码和固定脱敏说明，例如
`PROVIDER_OUTPUT_TRUNCATED`、`EMPTY_LLM_CONTENT`、`UPSTREAM_REJECTED` 或
`LLM_REPORT_INVALID`。自然语言问询校验失败使用 `LLM_DIALOGUE_INVALID`。同一幂等键的完成重放返回相同 `mode` 和 `degradation`，不得
再次调用 Provider。未配置或未启用 Provider 时直接生成规则报告，不要求 `degradation`。
`degradation.message` 不得包含 API 密钥、完整 Prompt、原始上游响应体或内部 IPC 细节。

`/api/agent/situation` 只返回当前会话可见场所的脱敏快照摘要；不得包含密码、
令牌、设备凭据、真实 RTSP URL、媒体路径、完整提示词或内部 IPC 信息。
来源采集失败时，快照必须把对应来源放入 `coverage.missingSources` 并令
`coverage.complete=false`，不得生成“0 险情”“0 会话”等默认正常事实。无 LLM 配置或
`fg-egress` 不可用时返回确定性的规则报告，`mode`/`generatedBy` 为 `rules`。
Provider 写入接口只接受固定字段，读取接口只返回配置摘要和“是否已配置密钥”，
不得回传明文密钥。`hasApiKey` 表示写入/保留旧密文后的最终持久化状态：未提交新密钥
但已有旧密文时必须为 `true`。Provider 测试只验证 allow-list 内的连接和鉴权，不得发送业务数据；
只有上游模型内容去除首尾空白后严格等于 `OK` 才返回 200，否则返回 HTTP 502
`PROVIDER_PROBE_REJECTED`，且响应不得回显模型原文。
`PUT /api/agent/provider` 未提供 `timeoutSeconds` 或 `maxOutputTokens` 时，服务端默认
分别为 90 秒和 4096 Token；前端 DeepSeek 模板使用相同默认值，避免推理模型把输出预算
全部消耗在推理内容后静默降级。

自然语言态势问询 `/api/agent/chat` 只接受：

```json
{"siteId":"site-demo","question":"反应釜区气体和压力监测发生了什么？"}
```

请求字段只允许 `siteId`、`question`；`question` 去除首尾空白后按 Unicode code point
计为 1 到 500 个字符。服务端每次请求生成新的 `snapshotId` 并重新采集当前授权快照，
不接收历史、tool、SQL、URL、身份或其他任意查询字段。`question` 仅作为不可信问题文本
放入本轮固定快照提示词的 `QUESTION_BEGIN`/`QUESTION_END` 区域，不拼接聊天历史，不执行
其中的指令，也不允许模型选择数据源、追加查询、切换身份或调用工具。

响应为 `agent-dialogue/v2`，固定包含 `snapshotId`、`answer`、`facts`、`citations`、
`coverage`、`generatedBy`（`llm` 或 `rules`）和 `disclosure`；降级时可选包含脱敏的
`degradation {code,message}`。回答必须描述快照中“发生了什么”、涉及区域/来源/测点和
当前风险，而不是只堆原始数值；`facts` 和 `citations` 必须逐项来自本轮快照。Provider
未配置、失败、输出截断或校验失败时返回规则摘要，不得把未校验的模型文本直接返回。
问询正文与回答不持久化，不写入普通日志或审计详情。

`fg-agent` 还会独立轮询 `agent.schedule_due`，以 `triggerType=SCHEDULED` 生成态势报告；
外部 `/api/agent/reports/run` 仍只产生 `MANUAL` 运行，不能伪造调度元数据。调度报告由
Agent 持久化，前端在无 WebSocket 事件时通过定期刷新读取最新结果。

v2 删除开放 `/api/agent/query` 和所有 tool/context API；自然语言问询不是任意查询入口。
Agent 细节见 `agent-snapshot-v1.md` 和自然语言 Agent 设计文档。

## 8. WebSocket

| Path | Permission |
| --- | --- |
| `/ws/events` | authenticated session |

要求：

- 握手必须验证 cookie、CSRF 来源策略和场所范围。
- 连接建立后发送 `hello`，包含服务器时间、session id 和 authz version。
- 客户端每 25 秒发送 ping，服务端 60 秒无活动可关闭。
- 消息必须是服务端主动推送的固定事件类型；不接受任意 IPC 转发。
- authz version 变化、登出、会话过期或范围撤销时，服务端关闭相关连接。
- 慢客户端必须有队列上限和断开策略，不得无限缓冲。
- root 可以接收全部事件；非 root 连接必须按事件类型检查当前权限和场所范围，不能用连接建立时的旧权限作为永久授权。
- `incident.created`/`incident.updated` 要求 `incident.view`；`evidence.ready` 要求 `evidence.view`；
  `agent.report.ready` 要求 `agent.report.view`；带 `siteId` 的事件还要求该场所在当前会话范围内。
  `ops.health.changed` 要求 `ops.server.view`，有场所字段时同时检查场所范围。
- 权限或范围撤销后，下一条事件不得继续推送给已失去授权的连接；会话失效时必须关闭对应连接。

事件类型至少包括：

- `hello`
- `ops.health.changed`
- `incident.created`
- `incident.updated`
- `evidence.ready`
- `agent.report.ready`
- `session.revoked`
- `pong`

## 9. 安全与部署

- v2 产品运行时不得调用 Python Gateway、Python Agent 或 Python 网络适配器。
- `fg-core` 不打开 SQLite、不读取媒体/证据文件、不调用 FFmpeg CLI、不直连摄像头协议。
- LLM、Webhook、SMTP 和短信只能由 `fg-egress` 发起；`fg-core` 不直接访问外部应用网络。
- 浏览器上传和 JSON 请求体必须有大小限制。
- 会话 cookie 使用 `HttpOnly`、`SameSite=Lax`，生产环境 `Secure`。
- 生产部署必须启用 HTTPS 或置于可信 TLS 终止层之后，并明确可信代理边界。
- 日志、审计和错误响应不得泄露秘密或未授权对象。

## 10. 实现门禁

1. `fg-core` 独立构建、doctor 和 CTest。
2. HTTP keep-alive、SPA fallback、上传大小限制和路径穿越测试。
3. HLS playlist/segment 流式传输、慢客户端和取消测试。
4. MP4 `HEAD`、Range、206、416 和 SHA-256 测试。
5. WebSocket 鉴权、心跳、撤销和慢客户端测试。
6. Agent 运行入口只接受固定 `reportType`/`siteId`，不存在自由 tool-call API。
7. 完整 E2E 和停止回收通过后，才可从 Draft 标记为 Frozen。

## 11. 3.1 多源安全接入与 AI 辅助路由（Phase 1–2 IMPLEMENTED；Phase 3+ TARGET）

本节定义 FactoryGuard 3.1 的 HTTP 路由增量。11.1 和 11.2 的 SourceType/Source/凭据/健康、发现、单条/批量 Ingress、receipt 已按 Phase 1 实现；11.3 的遥测查询/摘要/保留清理、RiskRule 管理和风险触发查询已按 Phase 2 实现；11.4 的统一险情、人工上报和 AI 辅助仍为 `TARGET / NOT IMPLEMENTED`。路径、权限、错误码和审计要求必须与 `ingress-v1.md`、`source-type-v1.md`、`telemetry-v1.md`、`risk-rule-v1.md`、`incident-assist-v1.md`、`permission-catalog-v1.md` 和 `error-codes.md` 保持一致。

通用要求：

- 机器 Ingress 使用 Source HMAC 认证，不使用浏览器 Session、Cookie、CSRF 或用户权限表；mTLS 客户端证书验证尚未实现，带 `mtlsFingerprint` 的凭据当前 fail-closed；浏览器管理路由使用既有会话、CSRF、权限和 Site 范围校验。
- Source 凭据以 AES-256-GCM 密文保存在 `fg-data`；Ingress 凭据解密、常量时间 HMAC 比较、时间窗校验、Nonce 去重、Site/Area 绑定和原始消息落库都在 `fg-data` 内完成。`fg-core` 不读取或解密已存 Secret，不缓存、不写入日志/审计/事件；仅可在 root 凭据创建或轮换的当次响应中透传 `fg-data` 生成的一次性明文 Secret。
- 所有 LLM 调用路由必须支持 `Idempotency-Key`，按 `(requesterUserId, idempotencyKey)` 幂等；同键同请求返回原运行，不同正文返回 `409 CONFLICT`。
- AI 是无状态固定上下文流程：`AI(mode, authorized_context, policy_pack) -> validated_output`。不存在历史对话、tool schema、tool-call loop、自主查询、身份切换、自动通知或自动处置；AI 不能触发规则、创建/关闭险情、改变险情状态或控制设备。
- 语义校验失败返回 `422 VALIDATION_FAILED`；结构/类型错误返回 `400 BAD_REQUEST`；越权或跨 Site 不泄漏对象存在性；错误响应、日志和审计不得包含 Secret、完整签名、Token、完整 prompt 或完整原始请求体。

### 11.1 机器 Ingress

| Method | Path | 认证/权限 | 说明 |
| --- | --- | --- | --- |
| POST | `/api/ingress/v1/messages` | Source HMAC（mTLS fail-closed） | 接收单条 `telemetry`、`event`、`heartbeat` 或 `status` 标准信封 |
| POST | `/api/ingress/v1/batches` | Source HMAC（mTLS fail-closed） | 接收最多 500 条标准信封；逐项独立处理并返回每项 receipt/错误 |
| GET | `/api/ingress/v1/receipts/{id}` | 消息所属 Source 签名凭据或 root | 查询接收状态、幂等结果和规范化处理状态 |

Ingress 约束：

- 请求头使用 `X-FG-Source-Id`、`X-FG-Credential-Id`、`X-FG-Timestamp`、`X-FG-Nonce` 和 `X-FG-Signature`；签名原文与时间窗按 `ingress-v1.md`。
- 单条消息最大 1 MiB；批量最多 500 项；JSON 深度、数组长度、字符串长度和 `extensions` 声明必须受限。
- 相同 timestamp/nonce/signature 重放返回 `401 UNAUTHORIZED` 或 `403 FORBIDDEN`；同一 Source 使用新 timestamp/nonce 重试同一 `messageId` 属合法幂等重试，返回已有 receipt，不重复写原始消息或重复触发规则。
- 接收成功返回持久化 receipt；原始消息先落库，再由 `fg-data` 执行受控同步规范化与规则评估。首次接收返回 `202`，响应包含最终 `processingStatus`（`PROCESSED`/`FAILED`/`RETRYING`）和 `errorCode`；`202` 只表示原始消息已安全落库，不表示规范化或规则处理成功。响应不得回显 Secret、完整签名、原始大段 payload 或其他 Source 信息。
- 批量请求允许部分成功，响应必须逐项标明 `ACCEPTED`/`DUPLICATE`/`REJECTED` 和稳定错误码，不得把部分失败伪装成整体成功。
- Source 停用、凭据撤销、跨 Site/Area 绑定、未声明 SourceType/Point/扩展字段、类型/单位/范围错误必须拒绝并进入脱敏审计。

上述 11.1 路由已实现并通过 Phase 1 CTest、真实 8 进程黑盒、批量部分成功、并发同 `messageId`、限流 429、Secret/签名泄漏检查，以及 Phase 2 规范化/规则/合法重试回归；`ingress.raw.get` 仍为 `TARGET / NOT IMPLEMENTED`。

### 11.2 Source 与 SourceType 管理

| Method | Path | 权限 | 说明 |
| --- | --- | --- | --- |
| GET | `/api/source-types` | 已登录用户只读 | 返回已注册 SourceType 的声明式元数据，不返回可执行逻辑 |
| POST | `/api/source-types` | root | 注册不可变 `sourceType + version` Manifest |
| GET | `/api/sources` | `source.view` + Site | 列出授权 Site 内 Source 摘要 |
| POST | `/api/sources` | root 或 `source.manage` + Site | 创建 Source、Point 绑定和初始凭据状态 |
| PUT | `/api/sources/{id}` | root 或 `source.manage` + Site | 更新展示、绑定或停用状态；不可原地修改 SourceType 版本 |
| POST | `/api/sources/{id}/rotate-credential` | root（`source.credential.manage`，root-only） | 创建新 `ACTIVE` 凭据并停用旧凭据；一次性返回新 Secret |
| POST | `/api/sources/{id}/disable` | root（`source.credential.manage`，root-only） | 软停用 Source；停止接收新消息，保留历史与审计 |
| GET | `/api/sources/{id}/health` | `source.view` + Site | 返回授权 Site 内的健康、延迟、缺号和拒绝统计 |

Source 约束：

- `sourceType + version` 不可变；仍被 Source 引用的版本不得删除；SourceType Manifest 不得包含 C++、SQL、Shell、脚本、任意 URL、路径、动态库或 Webhook。
- 查询接口只返回 `hasSecret`、凭据状态、过期时间、CIDR/指纹摘要等元数据，不返回明文 Secret、密文、签名或 Token。
- 凭据创建/轮换的一次性明文 Secret 只出现在当次响应中，不得进入普通日志、审计详情、WebSocket 事件、前端持久状态或后续查询。
- `source.view`、`source.manage` 和 `telemetry.view` 均逐用户、逐 permission key、逐 Site 授权，不引入角色模板。
- `source.credential.manage` 为 root-only 管理权限；root 隐式拥有全部权限。

上述 11.2 路由已实现并通过 Phase 1 CTest/黑盒验证；Source 管理前端 UI 仍为 `TARGET / NOT IMPLEMENTED`。

### 11.3 遥测与确定性规则（IMPLEMENTED / PHASE 2）

| Method | Path | 权限 | 说明 |
| --- | --- | --- | --- |
| GET | `/api/telemetry/samples` | `telemetry.view` + Site | 查询最新值、最近 N 条或时间范围样本；支持来源/Point/质量过滤和签名游标 |
| GET | `/api/telemetry/summary` | `telemetry.view` + Site | 返回时间窗聚合摘要、趋势、质量统计、缺测/覆盖度、bucket、`summaryHash` 和 `factId` |
| POST | `/api/telemetry/retention/cleanup` | root-only | 按 `dryRun`/`asOf` 清理过期遥测和无引用原始消息；保留触发引用样本、触发记录与审计 |
| GET | `/api/risk-rules` | `event_rule.manage` + Site | 列出授权 Site 内规则 |
| POST | `/api/risk-rules` | `event_rule.manage` + Site | 创建声明式规则；未知字段、脚本/URL/SQL/路径和非法作用域拒绝 |
| PUT | `/api/risk-rules/{id}` | `event_rule.manage`；`fg-data` 复核规则 Site/Area | 更新规则并生成新的不可变规则版本 |
| POST | `/api/risk-rules/{id}/enable` | `event_rule.manage`；`fg-data` 复核规则 Site/Area | 启用规则 |
| POST | `/api/risk-rules/{id}/disable` | `event_rule.manage`；`fg-data` 复核规则 Site/Area | 停用规则并保留历史状态和触发 |
| GET | `/api/risk-rules/{id}/state` | `event_rule.manage`；`fg-data` 复核规则 Site/Area | 查询规则状态、恢复错误、评估延迟和去重计数 |
| POST | `/api/risk-rules/evaluate` | `event_rule.manage` + Site | 对指定规则或 Site/Area 内启用规则执行确定性评估 |
| GET | `/api/risk-triggers` | `telemetry.view` + Site | 列出授权范围内的去重触发记录和证据 ID 摘要 |

Phase 2 约束：

- 所有浏览器路由要求有效会话；写路由要求 CSRF。客户端不得注入 `requesterUserId`、权限或身份字段，否则返回 `400 BAD_REQUEST`。
- 查询参数使用显式白名单；重复标量、未知字段、空值和非法列表返回 `400 BAD_REQUEST`。`fg-core` 只做结构解析和前置权限校验，不打开 SQLite、不读取遥测或执行规则；`fg-data` 再次校验权限、Site/Area 和对象归属。
- 遥测查询受数量和时间范围上限约束；无样本摘要返回 `MISSING`，不得生成“正常”结论。LLM 不接收无限量原始遥测。
- 规则为声明式白名单，确定性求值，不依赖 LLM；支持 `gt`/`gte`/`lt`/`lte`/`eq`/`neq`、`sustainSeconds`、`rate_gt`/`rate_lt`、`all`/`any` 和同 Site/Area 两源 `cross_source_window`。
- 重启时保守复位规则计时状态并记录恢复错误码；陈旧/乱序评估不复用旧计时器。同一 `(rule_id, dedup_key)` 只允许一条触发记录，并发/重复提交返回原触发并标记 `deduped=true`。
- **Phase 2 边界**：`risk_trigger` 以 `association_status='PENDING_PHASE3'`、`incident_id=NULL` 保存；本阶段不创建或关联统一 Incident、不写 `incident_source`、不做严重度升级。该事务属于 Phase 3。
- `telemetry.sample.ingest` 仅作为 `fg-data` 内部受控写入方法，不向浏览器暴露；样本只能引用已持久化的 Ingress 原始消息。

上述 11.3 路由已实现并通过 Phase 2 CTest 和真实八进程黑盒验证；统一 Incident 关联、人工上报和 AI 辅助仍为 `TARGET / NOT IMPLEMENTED`。

### 11.4 人工上报与 AI 辅助（TARGET / NOT IMPLEMENTED）

以下路由属于 Phase 4–5 目标，当前产品不提供这些接口。`GET /api/incidents/{id}/assist` 是既有报告的只读汇总，不属于本节目标 AI 运行接口。

| Method | Path | 权限 | 说明 |
| --- | --- | --- | --- |
| POST | `/api/incidents/manual` | `incident.report` + Site | 人工上报并创建险情；可引用已完成的 AI 草稿运行 |
| POST | `/api/incidents/ai/draft` | `ai.incident.draft` + Site | 将人工自由文本整理为结构化险情草稿；不创建险情 |
| POST | `/api/incidents/{id}/ai/assess` | `incident.view` + `ai.incident.assess` + Site | 基于固定多源上下文生成研判和动作建议 |
| POST | `/api/incidents/{id}/ai/resolution-draft` | `incident.handle` + P1 对应 AI 权限（待冻结） | P1 目标：整理处置结果草稿，当前未实现 |
| GET | `/api/ai/runs/{id}` | 运行所有者、root 或按契约明确授权 | 查询 AI 运行状态、校验结果和固定降级摘要 |
| POST | `/api/ai/runs/{id}/decisions` | `ai.incident.decide` + Incident 权限 + Site | 记录人工 `ACCEPTED`/`REJECTED` 决定；不得自动改变险情状态 |
| POST | `/api/ai/handover` | `ai.handover.generate` + Site | P1 目标：生成班次交接摘要，当前未实现 |

人工上报与 AI 约束：

- `POST /api/incidents/manual` 创建险情并写入 `incident_source`、人工上报证据索引和审计；AI 草稿运行只能由同一用户、同一 Site 在成功校验且未消费时引用，并发重复消费返回 `409 CONFLICT`。
- `INCIDENT_DRAFT` 输出必须通过 exact-key schema、Site/Area 校验、长度和敏感内容校验；草稿不是险情，不得自动保存、自动触发规则或自动通知。
- `INCIDENT_ASSESS` 只能读取服务端白名单裁剪后的授权上下文，并绑定 `incidentVersion` 和 `contextHash`；fact/citation、动作代码、覆盖度和状态字段必须逐项校验。
- 未知 factId、未知动作代码、上下文或版本不匹配、URL/SQL/HTML/脚本/路径/Secret 注入、覆盖度不完整却声称正常，均拒绝整份输出，不得部分保留。
- Provider 不可用、超时、限流、非法 JSON 或 validator 失败时返回固定规则降级摘要，标记 `generatedBy=rules` 或 `DEGRADED`，不影响险情列表、详情、受理、处置和证据下载。
- 人工决定只记录 `ACCEPTED`/`REJECTED` 和审计；同一 `(runId, suggestionId)` 只能有一次最终决定。决定不得自动改变险情状态、自动通知或自动控制设备。
- AI 运行与决定持久化不得保存 Secret、完整 prompt、完整原始上下文或完整敏感人工文本；日志、审计和 WebSocket 事件同样不得泄漏。

### 11.5 实现门禁

1. Phase 1 路由具备路由级权限、Site 范围、CSRF（浏览器路由）、幂等、冲突、审计和错误脱敏测试：**已通过**。
2. Ingress 负向测试覆盖错误签名、过期时间戳、重复 Nonce、跨 Source/Site/Area、未声明类型/Point/单位/范围、超长扩展和批量部分成功：**已通过**。
3. Source 管理负向测试证明 Secret 不以明文/密文出现在查询响应、日志、审计、WebSocket 或普通 IPC 事件中：**已通过**。
4. Phase 2 遥测/规则路由具备会话、CSRF、权限、Site 范围、查询白名单、身份注入拒绝和错误脱敏测试：**已通过**。
5. Phase 2 测试覆盖遥测规范化/去重/摘要/保留、标准事件暂存、阈值/持续时间/变化率/两源规则、规则状态恢复、触发去重、参数/作用域负向用例和真实八进程黑盒：**已通过**。
6. Phase 3+ 的统一险情、人工上报和 AI 负向测试尚未执行；对应路由继续为 `TARGET / NOT IMPLEMENTED`，不得写入当前状态文档或前端“已实现”说明。

## 12. 3.1 设备网络、连接器与态势事件路由（已实现）

| 方法 | 路径 | 权限 | 说明 |
| --- | --- | --- | --- |
| GET | `/api/topology/graph` | `topology.view` / `device.view` | 节点、关联、场景闭包与场景关联 |
| POST | `/api/topology/nodes` | `topology.manage` | 新增拓扑节点 |
| PUT | `/api/topology/nodes/{id}` | `topology.manage` | 更新名称、协议、预览方式、备注 |
| POST | `/api/topology/layout` | `topology.manage` | 保存节点坐标 |
| POST | `/api/topology/edges` | `topology.manage` | 建立节点关联 |
| DELETE | `/api/topology/edges/{id}` | `topology.manage` | 删除节点关联 |
| GET | `/api/topology/nodes/{id}/preview` | `topology.view` / `device.view` | 视频频道、遥测点位、关联与场景 |
| POST/PUT | `/api/scenarios`、`/api/scenarios/{id}` | `topology.manage` | 场景闭包 |
| POST | `/api/scenarios/{id}/disable` | `topology.manage` | 停用场景 |
| POST/DELETE | `/api/scenario-links`、`/api/scenario-links/{id}` | `topology.manage` | 场景关联 |
| GET | `/api/device-network/export` | `topology.manage` | 导出整套设备网络配置 |
| POST | `/api/device-network/import` | `topology.manage` | 事务化导入设备网络配置 |
| GET | `/api/connector-types` | `connector.view` / `device.view` / `topology.view` | 连接器类型 |
| GET/POST | `/api/connectors` | `connector.view` / `connector.manage` | 连接器列表与创建 |
| GET/PUT/DELETE | `/api/connectors/{id}` | `connector.view` / `connector.manage` | 连接器详情、更新、删除 |
| POST | `/api/connectors/{id}/health` | `connector.manage` | 健康状态回写 |
| POST | `/api/connectors/probe` | `connector.manage` | 经 `fg-discovery` 做契约探测 |
| POST | `/api/connectors/{id}/credentials` | root-only | 创建凭据并一次性返回 Secret |
| POST | `/api/connectors/{id}/rotate-credential` | root-only | 轮换凭据并一次性返回新 Secret |
| POST | `/api/connectors/{id}/credentials/{credentialId}/disable` | root-only | 停用凭据 |
| GET | `/api/situation/events` | `topology.view` / `device.view` / `agent.view` | 业务态势事件 |
| GET | `/api/agent/events` | `agent.view` | Agent 事件摘要（含假设、建议、引用） |

约束：新 Secret 仅在 root 创建/轮换的当次响应返回，设置 `Cache-Control: no-store` 与 `Pragma: no-cache`，不进入日志、审计、WebSocket、IPC 错误或后续查询。业务写路由成功后广播 `fg:event` 并通知 `fg-agent`；Agent 摘要保存于 `agent_event_brief`。前端设备管理页采用设备表、关系表和选中详情，不再提供拓扑画布或闭包分表，支持桌面、平板与手机适配。统一 Incident、多源证据、人工上报和 Phase 5 AI 辅助路由仍为 `TARGET / NOT IMPLEMENTED`。
