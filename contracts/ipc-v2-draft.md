# FactoryGuard IPC v2 Draft

- 状态：`PARTIAL IMPLEMENTATION / DRAFT`
- 契约版本：`ipc/v2`
- 冻结日期：2026-11-30
- 适用范围：纯 C++ v2 产品运行时
- 当前事实：supervisor 与 `fg-egress` 的管理面使用本文的 typed v2 帧；四个业务模块与 `fg-core` 仍使用 `ipc-v1.md` 的 4 字节长度前缀。本阶段不把混用协议宣称为统一 v2 完成。

本文冻结 v2 的目标接口，不代表这些 socket、方法或二进制流已经实现。实现进度必须由 CTest、doctor 和黑盒验收报告单独证明。

## 1. 拓扑

v2 使用“总分结构”的星型 IPC：

```text
factoryguard-supervisor
  │ management only
  ├── <run>/factoryguard-supervisor.sock
  │
fg-core
  ├── <run>/factoryguard-data.sock
  ├── <run>/factoryguard-device.sock
  ├── <run>/factoryguard-media.sock
  ├── <run>/factoryguard-ops.sock
  └── <run>/factoryguard-egress.sock
```

规则：

- `fg-core` 是唯一业务编排节点，也是唯一浏览器 HTTP/WebSocket 入口。
- `fg-data`、`fg-device`、`fg-media`、`fg-ops`、`fg-egress` 只接受 `fg-core` 的业务请求。
- 业务模块之间不得直接连接，不得通过 supervisor 转发业务请求。
- supervisor 只提供生命周期管理接口，不保存业务状态，不代理数据、媒体、设备或外部网络请求。
- 浏览器不得连接任何 Unix Domain Socket；前端只访问 `fg-core` 的本地回环或经 TLS 终止后的 HTTP/WebSocket。
- 不新增 `fg-integration` 进程、共享 C++ 接口库或集中式内存总线。

## 2. 运行目录与权限

`<FG_RUN_DIR>` 按以下顺序解析：

1. `$FG_RUN_DIR`。
2. `$XDG_RUNTIME_DIR/factoryguard`。
3. `/tmp/factoryguard-$UID`。

约束：

- 运行目录权限必须为 `0700`。
- socket 文件权限必须为 `0600`。
- 服务端必须使用 `SO_PEERCRED` 取得对端 PID、UID 和 GID。
- 首版允许同一专用服务 UID 下运行，但每个方法仍必须校验 capability 和调用来源。
- 生产部署建议为模块使用独立系统账号，并由目录属组/ACL 逐项开放 socket 连接。
- 不接受基于 JSON 自报的 `uid`、`role`、`isRoot` 或 `siteIds` 作为身份事实。
- socket 路径不得包含秘密；日志不得打印完整媒体路径、设备 URL 或凭据。

## 3. 帧格式

所有控制帧使用固定 8 字节头：

```text
offset  size  field
0       1     frame_type
1       1     flags
2       2     reserved, must be zero
4       4     payload_length, little-endian
8       ...   payload
```

帧类型：

| 值 | 名称 | 载荷 |
| --- | --- | --- |
| `0x01` | `JSON` | UTF-8 JSON，最大 1 MiB |
| `0x02` | `BINARY_CHUNK` | 16 字节 transfer UUID + 原始字节 |
| `0x03` | `BINARY_END` | 16 字节 transfer UUID，无其他字节 |
| `0x04` | `CANCEL` | UTF-8 JSON `{requestId, transferId}` |

约束：

- JSON payload 不得包含 base64 媒体、证据文件或大块二进制数据。
- 每条连接同一时刻最多一个未完成 JSON 请求；客户端可并发建立多条连接。
- 二进制传输只能由同一连接上已经成功返回的 JSON 结果开启。
- 单个二进制块建议不超过 64 KiB；服务端必须处理慢客户端、写背压和取消。
- `BINARY_END` 表示成功完成；连接中断、CANCEL 或超时都不得被解释为完整文件。
- 控制帧读取超时为 30 秒；流式媒体空闲超时由具体方法和 `streamId` 生命周期决定。

## 4. JSON 信封

请求：

```json
{
  "jsonrpc": "2.0",
  "id": "uuid",
  "method": "data.incident.list",
  "params": {},
  "meta": {
    "schemaVersion": "2.0",
    "traceId": "uuid",
    "caller": "fg-core",
    "callerPid": 1234,
    "authzVersion": 7,
    "idempotencyKey": "optional"
  }
}
```

成功：

```json
{"jsonrpc":"2.0","id":"uuid","result":{},"error":null}
```

失败：

```json
{
  "jsonrpc":"2.0",
  "id":"uuid",
  "result":null,
  "error":{
    "code":"FORBIDDEN",
    "message":"permission denied",
    "retryable":false,
    "details":{}
  }
}
```

`caller` 和 `callerPid` 只用于交叉检查，权威身份来自 `SO_PEERCRED` 和服务端会话上下文。错误码继续使用 `error-codes.md`，不得在 `details` 中返回对象存在性、完整路径、秘密或摄像头凭据。

## 5. 公共方法

每个模块必须实现：

- `ping`
- `version.get`
- `doctor.get`
- `shutdown`

`doctor.get` 最小结果：

```json
{
  "module": "fg-media",
  "version": "2.0.0",
  "pid": 1234,
  "status": "READY",
  "startedAt": "2026-11-30T09:00:00.000Z",
  "checks": [{"name":"libav","status":"OK","message":""}],
  "dependencies": [],
  "lastError": null,
  "capabilities": ["media.hls.open", "media.evidence.open"],
  "metrics": {}
}
```

状态限定为 `STARTING`、`READY`、`DEGRADED`、`FAILED`、`STOPPING`。

## 6. supervisor 管理面

supervisor socket 只允许本机管理客户端连接。允许方法：

- `supervisor.status`
- `supervisor.process.list`
- `supervisor.process.start`
- `supervisor.process.restart`
- `supervisor.process.stop`
- `supervisor.shutdown`
- `supervisor.logs.tail`

`supervisor.process.stop` 顺序固定为：

1. 通过目标模块 UDS 调用 `shutdown`。
2. 在期限 A 内等待正常退出。
3. 向目标进程组发送 `SIGTERM`。
4. 在期限 B 内等待退出。
5. 向目标进程组发送 `SIGKILL`。
6. 等待并确认 PID 不再存在。
7. 删除该模块的 PID 文件和 socket。
8. 任一步失败则返回非零状态，不得输出虚假的成功。

禁止以 `pkill -f`、按进程名模糊匹配或未确认 PID 的方式作为产品停机手段。启动必须使用独立进程组；重启不得遗留旧 socket、监听端口或子进程。

## 7. 业务方法族

### 7.1 `fg-data`

身份与权限：

- `data.bootstrap.status`
- `data.bootstrap.root`
- `data.auth.login`
- `data.auth.validate_session`
- `data.auth.logout`
- `data.authz.catalog`
- `data.authz.check`
- `data.user.list`
- `data.user.create`
- `data.user.permission.set`
- `data.user.scope.set`

拓扑与业务：

- `data.site.list`
- `data.channel.list`
- `data.channel.get`
- `data.device.list`
- `data.device.upsert`
- `data.device.update`
- `data.event.ingest`
- `data.incident.list`
- `data.incident.detail`
- `data.incident.create`
- `data.incident.transition`
- `data.incident.timeline`
- `data.evidence.status`
- `data.evidence.lookup`
- `data.evidence.update`
- `data.recording.segment.complete`
- `data.media.timeline`

Agent 固定快照持久化：

- `data.agent.run.begin`
- `data.agent.run.finish`
- `data.agent.report_create`
- `data.agent.report_get`
- `data.agent.reports.list`
- `data.agent.findings.list`
- `data.agent.schedule_due`
- `data.agent.task_upsert`

运维、审计与秘密：

- `data.ops.ingest_batch`
- `data.ops.metrics.query`
- `data.ops.alerts.list`
- `data.ops.alert.ack`
- `data.ops.alert_rule.command`
- `data.provider.config.get`
- `data.provider.config.set`
- `data.provider.secret.get`
- `data.integration.secret.get`
- `data.outbox.claim`
- `data.outbox.complete`
- `data.audit.append`
- `data.audit.query`
- `data.system.integrity`
- `data.system.backup`

### 7.2 `fg-device`

- `device.discover`
- `device.list`
- `device.health`
- `device.media_ticket`
- `device.control`
- `device.event.candidate`
- `device.event.ingest_external`

设备凭据、真实 RTSP URL 和 ONVIF/GB28181 网络请求只在 `fg-device` 内处理。

### 7.3 `fg-media`

- `media.hls.open`
- `media.hls.segment`
- `media.status`
- `media.clip_enqueue`
- `media.clip_status`
- `media.evidence.open`
- `media.recording.health`
- `media.recording.segment.complete`

`media.hls.segment` 和 `media.evidence.open` 返回 JSON 流描述后，通过 `BINARY_CHUNK`/`BINARY_END` 传输原始字节。`fg-core` 只代理字节，不读取或拼接媒体路径。

### 7.4 `fg-ops`

- `ops.ingest_health`
- `ops.status`
- `ops.snapshot.pull`
- `ops.rules.apply`

`fg-ops` 读取 `/proc`、`statvfs` 和自身可观测状态，不读取 SQLite 或媒体文件。

### 7.5 `fg-egress`

- `egress.llm.complete`
- `egress.webhook.send`
- `egress.smtp.send`
- `egress.sms.send`
- `egress.allowlist.check`

所有目标必须通过服务端 allow-list、scheme、端口和 DNS/IP 策略校验。`fg-egress` 不接受任意 URL 代理，不读取 SQLite 或媒体文件。

## 8. 已删除的 v2 方法

以下 v1 Agent tool-call 方法在 v2 中禁止存在：

- `agent.tool_schema`
- `agent.tool_query`
- `agent.context.install`
- `agent.context.revoke`

v2 Agent 由 `fg-core` 一次性构建固定快照，然后调用 `fg-egress` 生成报告。LLM 不能选择数据源、追加查询、扩大场所范围、切换用户身份或执行任何业务写操作。

## 9. 媒体票据与流

- `media_stream_ticket` 由 `fg-device` 签发，绑定 channel、逻辑 sourceRef、动作、nonce 和有效期。
- `evidence_ticket` 由 `fg-data` 签发，绑定 evidence id、相对对象键、动作和有效期。
- `fg-device` 内部解析 sourceRef 到真实摄像头 URL；`fg-core` 永不接收真实 URL 或设备凭据。
- 只有 `fg-media` 解密并校验媒体票据，只有 `fg-media` 打开媒体/证据文件。
- HLS playlist、分片和 MP4 证据都经 `fg-core` 字节代理；不得把媒体目录暴露给浏览器或静态文件服务器。

## 10. 超时、幂等与取消

- 状态写请求必须携带 `idempotencyKey`；重复键返回同一结果。
- `fg-core` 为每个请求生成 `traceId`，并在所有下游调用中传播。
- 客户端断开时，`fg-core` 必须向正在流式传输的模块发送 `CANCEL` 或关闭连接。
- 模块不得在客户端取消后继续无限缓冲；媒体任务是否继续录像必须由业务状态决定，而不是由 HTTP 连接决定。
- 数据库写事务和 Outbox 状态转换由 `fg-data` 负责，`fg-core` 不假定跨模块分布式事务。

## 11. 实现门禁

v2 IPC 只有在以下条件全部满足后才可从 Draft 标记为 Frozen：

1. supervisor、fg-core 和五个业务模块均有独立 CMake、进程入口、doctor 和 CTest。
2. `SO_PEERCRED`、目录/socket 权限和错误路径有自动化测试。
3. HLS 分片和 MP4 Range 的字节流经过背压、取消和慢客户端测试。
4. `rg` 证明 v2 产品路径不存在 Agent tool-call 方法。
5. 完整 E2E 通过，且停止后无 PID、进程组、socket 或端口残留。
