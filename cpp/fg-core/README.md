# fg-core

`fg-core` is the v2 browser-facing C++ process. It owns HTTP, WebSocket, SPA
static serving and the HLS/evidence byte proxy. It must not open SQLite, read
media files, connect directly to cameras, or decrypt stored Source Secrets.

## Current migration status

The authoritative status is
[`FactoryGuard_智守3.1_Phase1实现与验证.md`](../../docs/architecture/FactoryGuard_智守3.1_Phase1实现与验证.md).
Phase 1 Source/Ingress routes are implemented; Phase 2+ capabilities remain
`TARGET / NOT IMPLEMENTED`.

- Qt 6 `QHttpServer` on `127.0.0.1`, default port `9995`.
- `/health` and `/api/bootstrap/status`; health aggregates `fg-data`,
  `fg-discovery`, `fg-media`, `fg-ops`, `fg-egress`, `fg-agent`, supervisor and
  `fg-core` itself as the eight-process runtime.
- `/ws/events` hello, ping/pong and authorized event broadcast.
- Secure SPA static fallback.
- Bootstrap/login/session, channel/device, incident, HLS and evidence proxy
  routes backed by Unix Domain Socket calls.
- Phase 1 routes for SourceType/Source/Point/Credential/Health, discovery
  candidates, single/batch Ingress and receipt lookup. Ingress requests are
  validated for Content-Type/charset, 1 MiB limit, UTF-8, JSON syntax and depth,
  then the limited raw body, authentication headers and trace id are forwarded
  to `fg-data`; `fg-core` never receives an already-stored Source Secret.
- Fixed-snapshot Agent routes are forwarded to the independent `fg-agent`
  process. `fg-core` performs session/CSRF/permission checks, computes the Agent
  request hash, forwards the request and broadcasts `agent.report.ready`; it
  does not build snapshots or call the LLM directly.
- User write routes, site-scope writes, ops routes, system integrity/backup and
  Provider management routes are implemented.
- `factoryguard-core.sock` provides typed v2 `ping`, `version.get`, `doctor.get`
  and supervisor-only `shutdown`; the runtime directory is `0700` and the socket
  is `0600` with `SO_PEERCRED` validation.
- HLS and evidence use the existing `fg-media`/`fg-data` Unix sockets. The
  current implementation buffers each proxied object before returning it; strict
  streaming/backpressure remains a target, not a completed claim.
- Source credential mTLS client-certificate verification is not implemented;
  credentials configured with `mtlsFingerprint` fail closed until that listener
  capability is delivered.

## Build and test

```bash
cmake -S cpp/fg-core -B cpp/fg-core/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build cpp/fg-core/build
ctest --test-dir cpp/fg-core/build --output-on-failure
```

## Run

```bash
cpp/fg-core/build/fg-core --host 127.0.0.1 --port 9995 --web-root web/dist --run-dir "${FG_RUN_DIR:-/tmp/factoryguard-$UID}"
```

## 3.1 设备网络、连接器与态势事件路由

- 新增 `/api/topology/*`、`/api/scenarios*`、`/api/scenario-links*`、`/api/device-network/export|import`、`/api/connector-types`、`/api/connectors*`、`/api/situation/events`、`/api/agent/events`。
- 连接器凭据创建/轮换/停用为 root-only，一次性 Secret 响应设置 `Cache-Control: no-store` 与 `Pragma: no-cache`。
- 业务写路由成功后广播 WebSocket `fg:event` 并调用 `fg-agent` 的 `agent.event.notify`；`/api/connectors/probe` 经 `fg-discovery` 的 `connector.probe` 执行契约探测。
- `fg-core` 仍不打开 SQLite、不读取媒体、不直连协议、不发起外部网络。


## 3.1 控制台增量路由

- 自助改密：`POST /api/auth/change-password`；成功后清除会话 Cookie 并要求重新登录。
- 用户管理：`PUT /api/users/{id}`（显示名）、`POST /api/users/{id}/status`（启停，root 保护）、`POST /api/users/{id}/reset-password`（管理员重置非 root 密码，默认强制改密并撤销会话）。
- 险情工作台：`GET /api/incidents/{id}/assist` 只读聚合既有快照报告、事件摘要、规则建议与关联拓扑/场景/业务事件，供处置页面展示摘要和建议；不自动改变险情状态，不是 Phase 5 AI 辅助已实现声明。
- 浏览器侧拓扑采用地铁线路图 / PCB 八方向走线、过孔拐点和按场景闭包自动排布；Agent 页面拆分为态势报告、事件摘要、自然问询和历史报告页签并采用渐进披露；用户权限页面支持新建、改名、启停、逐项授权和管理员重置密码。
