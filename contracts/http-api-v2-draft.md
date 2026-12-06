# FactoryGuard HTTP/WebSocket API v2 Draft

- 状态：`PARTIAL IMPLEMENTATION / DRAFT`
- 契约版本：`http/v2`
- 冻结日期：2026-11-30
- 提供者：`fg-core`
- 当前事实：本文冻结 `fg-core` 的系统、Agent、Provider 和 WebSocket 目标语义；实现完成度必须以 CTest、黑盒报告和 `docs/architecture/FactoryGuard_智守3.0_纯C++实现状态.md` 为准。未执行的验证不得写成通过。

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
- `POST /api/users`、两个 `PUT` 路由必须校验会话、CSRF、root 身份，并由
  `fg-core` 注入真实 `requesterUserId`；浏览器不得提供或覆盖该字段。
- 非 root 用户写请求一律返回 `403`，不得把权限判断只留给下游模块。

## 6. 运维

| Method | Path | Permission |
| --- | --- | --- |
| GET | `/api/ops/status` | `ops.server.view` |
| GET | `/api/ops/metrics` | `ops.server.view` + field permission |
| GET | `/api/ops/alerts` | `ops.server.view` + `ops.alert.view` |
| POST | `/api/ops/alerts/{id}/ack` | `ops.server.view` + `ops.alert.ack` |
| POST | `/api/ops/modules/{name}/restart` | root |

非 root 的 ops 状态响应必须裁剪主机名、绝对路径、进程命令行和其他敏感字段。
`fg-core` 的 `/health` 聚合 `fg-data`、`fg-device`、`fg-media`、`fg-ops`、
`fg-egress`、supervisor 和自身状态；任一必备模块不可用时总体状态为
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

当前状态：三个 Provider 路由均已接入 `fg-core`，并有字段白名单、权限、CSRF、密钥脱敏和连接测试夹具。固定快照报告可以调用 `egress.llm.complete`，非法或不可用输出降级为规则报告。邮件草稿、查询和确认发送路由已接入 `fg-core`，并由 C++ selftest 覆盖创建、内容自审核、一次性令牌、幂等确认、Outbox 成功/拒绝/超时、状态持久化和事件脱敏；这仍不等于真实企业 SMTP 或现场投递已验收。

邮件草稿请求只允许 `reportId`、`templateId`、`recipients`。`fg-core` 从已发布报告生成 subject/body，浏览器不能覆盖正文、审核结果或内容哈希。GET 只返回白名单字段，不返回确认令牌、令牌摘要、请求者或 SMTP 配置。确认请求只允许 `draftId`、`contentHash`、`confirmationToken`、`idempotencyKey`；成功响应只表示 `CONFIRMED` 且已入队，不得返回或展示 `SENT`。

运行请求只允许：

```json
{"reportType":"situation","siteId":"site-demo"}
```

`POST /api/agent/reports/run` 必须携带 HTTP 头 `Idempotency-Key`。键长度为 8–128，且只能包含 `[A-Za-z0-9:._-]`；缺失或含非法字符均返回 `400`。HTTP 解析器按协议去除头值外围可选空白后，应用仍校验规范化值的长度和字符集。`reportType` 只能是 `situation`。请求对象只允许 `reportType`、`siteId` 两个字段；出现任意额外字段（包括 history、tool、query、SQL、URL、requesterUserId、userId 或其他身份字段）一律返回 `400`。请求者身份只能由 `fg-core` 根据当前会话注入，浏览器不得覆盖。

`fg-core` 对规范化后的 `{reportType,siteId}` 计算 SHA-256 `requestHash`，并把键、哈希和请求者身份一并传给 `fg-data`。同一请求者、同一 `Idempotency-Key` 的语义固定如下：

- 相同键、相同 `requestHash`、运行仍为 `RUNNING`：返回 `409 CONFLICT`，`retryable=true`，不得启动第二次快照、Provider 调用或 `agent.run`。
- 相同键、相同 `requestHash`、运行已成功完成：返回原 `runId`、`reportId`、`mode` 和嵌入 `report`，并标记 `replayed=true`；不得再次调用 Provider 或创建报告。
- 相同键、不同 `requestHash`、场所或报告类型：返回 `409 CONFLICT`，不得把旧结果用于新请求。
- 同键运行已失败：返回 `409 CONFLICT`，客户端必须使用新键；失败键不得自动重启。

成功响应固定包含 `replayed` 布尔值。首次执行返回 `false`，持久化成功后的重放返回 `true`。重放仍要求当前会话拥有 `agent.view` 和对目标场所的范围，但使用幂等记录中嵌入的已持久化报告，不额外要求普通报告查询的 `agent.report.view`；普通 `GET /api/agent/reports/{id}` 权限不变。

一次运行只生成一个 `snapshotId`，并贯穿 `agent.run.begin`、快照、报告、`agent.report_create` 和 `agent.run.finish`。`fg-core` 在 `agent.run.begin` 成功后必须保证所有退出路径都尝试调用 `agent.run.finish` 并写入 `FAILED`，包括快照构建、持久化和内部异常。成功完成时 `agent.run.finish` 必须同时提交 `reportId` 和 `mode`，由 `fg-data` 原子更新运行状态与幂等记录。

运行接口同步完成一次快照、固定提示词调用/规则降级、校验和持久化，并返回：

```json
{
  "runId": "uuid",
  "reportId": "uuid",
  "mode": "rules",
  "report": {},
  "replayed": false
}
```

`mode` 只能是 `llm` 或 `rules`。HTTP 响应不得只返回 `queued`；若上游失败，
必须返回确定性规则报告或明确错误，不得伪造完成。成功后仍通过 WebSocket 广播
`agent.report.ready`，供其他已打开页面刷新，但调用页面不依赖该通知取得结果。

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

固定意图问询 `/api/agent/chat` 只接受：

```json
{"siteId":"site-demo","question":"当前有哪些未关闭险情？"}
```

请求字段只允许 `siteId`、`question`；`question` 去除首尾空白后按 Unicode code point
计为 1 到 500 个字符。服务端每次请求生成新的 `snapshotId`，不接收历史、tool、SQL、
URL、身份或其他任意查询字段。响应为 `agent-dialogue/v1`，固定包含 `intent`、`answer`、
`facts`、`citations`、`coverage`、`generatedBy` 和 `disclosure`；输出事实与 citation
必须逐项来自本轮快照。问询正文不持久化，不写入普通日志或审计详情。

v2 删除开放 `/api/agent/query` 和所有 tool/context API；固定意图问询不是任意查询入口。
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
