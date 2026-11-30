# FactoryGuard HTTP/WebSocket API v2 Draft

- 状态：`PARTIAL IMPLEMENTATION / DRAFT`
- 契约版本：`http/v2`
- 冻结日期：2026-11-30
- 提供者：`fg-core`
- 当前事实：`fg-core` 已实现主要浏览器路由和 UDS 代理；用户写入、场所范围写入、运维聚合和七模块 health 已接入；系统完整性、备份和固定快照 Agent 路由仍待实现。逐项状态见 `docs/architecture/FactoryGuard_智守3.0_纯C++实现状态.md`。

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
| POST | `/api/agent/reports/run` | `agent.view` + site scope |
| GET | `/api/agent/reports` | `agent.report.view` |
| GET | `/api/agent/reports/{id}` | `agent.report.view` + scope |
| GET | `/api/agent/findings` | `agent.finding.view` + scope |
| GET | `/api/agent/provider` | `agent.provider.manage` |
| PUT | `/api/agent/provider` | `agent.provider.manage` |
| POST | `/api/agent/provider/test` | `agent.provider.manage` |

运行请求只允许：

```json
{"reportType":"situation","siteId":"site-demo"}
```

`reportType` 只能是 `situation` 或固定巡检类型。不接受自由文本对话、history、tool、query、SQL、URL 或用户身份字段。

运行接口同步完成一次快照、固定提示词调用/规则降级、校验和持久化，并返回：

```json
{
  "runId": "uuid",
  "reportId": "uuid",
  "mode": "rules",
  "report": {}
}
```

`mode` 只能是 `llm` 或 `rules`。HTTP 响应不得只返回 `queued`；若上游失败，
必须返回确定性规则报告或明确错误，不得伪造完成。成功后仍通过 WebSocket 广播
`agent.report.ready`，供其他已打开页面刷新，但调用页面不依赖该通知取得结果。

`/api/agent/situation` 只返回当前会话可见场所的脱敏快照摘要；不得包含密码、
令牌、设备凭据、真实 RTSP URL、媒体路径、完整提示词或内部 IPC 信息。
Provider 写入接口只接受固定字段，读取接口只返回配置摘要和“是否已配置密钥”，
不得回传明文密钥。Provider 测试只验证 allow-list 内的连接和鉴权，不得发送业务数据。

v2 删除 `/api/agent/query` 和所有 tool/context API。Agent 细节见 `agent-snapshot-v1.md`。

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
