# FactoryGuard IPC v2 Draft

- 状态：`IMPLEMENTED FOR PRODUCT RUNTIME FRAMES / DRAFT METHODS`；3.1 Phase 1–2 方法为 `IMPLEMENTED / PHASE 1–2`，Phase 3+ 方法为 `TARGET / NOT IMPLEMENTED`
- 契约版本：`ipc/v2`
- 冻结日期：2026-11-30
- 适用范围：纯 C++ v2 产品运行时
- 当前事实：`fg-core`、`fg-data`、`fg-discovery`、`fg-media`、`fg-ops`、`fg-egress`、`fg-agent` 与 supervisor 已使用本文的 8 字节 typed v2 帧。3.0 归档保留七进程/`fg-device` 历史记录；3.1 当前产品运行时为 supervisor + 7 个直接子模块的八进程拓扑。v1 编码仅作为 supervisor/客户端的显式兼容测试能力保留，不是产品默认协议；正式 manifest 必须选择 `v2`。

本文冻结 v2 的目标接口，不代表这些 socket、方法或二进制流已经实现。实现进度必须由 CTest、doctor 和黑盒验收报告单独证明。

## 1. 拓扑

v2 使用“总分结构”的星型 IPC：

```text
factoryguard-supervisor
  └── <run>/factoryguard-supervisor.sock   management only
  │
fg-core
  ├── <run>/factoryguard-data.sock
  ├── <run>/factoryguard-discovery.sock
  ├── <run>/factoryguard-media.sock
  ├── <run>/factoryguard-ops.sock
  ├── <run>/factoryguard-egress.sock
  └── <run>/factoryguard-agent.sock
```

规则：

- `fg-core` 是唯一浏览器 HTTP/WebSocket 入口和默认业务编排节点；外部机器 Ingress 也只能经 `fg-core` 进入。
- `fg-data`、`fg-discovery`、`fg-media`、`fg-ops`、`fg-egress` 以 `fg-core` 为主调用方；`fg-agent` 仅可按方法白名单直连 `fg-data`、`fg-discovery`、`fg-media`、`fg-ops`、`fg-egress`，`fg-egress` 仅可向 `fg-data` 调用 `provider.secret.lease`。
- `fg-agent` socket 只接受 `fg-core` 业务请求和 supervisor 生命周期请求；其他业务模块不得直接调用 `fg-agent`。
- 除上述两条受控白名单直连外，业务模块之间不得直接连接，也不得通过 supervisor 转发业务请求。
- supervisor 只提供生命周期管理接口，不保存业务状态，不代理数据、媒体、数据源发现或外部网络请求。
- 浏览器不得连接任何 Unix Domain Socket；前端只访问 `fg-core` 的本地回环或经 TLS 终止后的 HTTP/WebSocket。
- 不新增 `fg-ingress`、`fg-integration` 进程、共享 C++ 接口库或集中式内存总线。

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
- 内部来源必须由 `SO_PEERCRED` 的 PID 结合 `/proc/<pid>/exe` basename 推导，并与 socket 的显式 allow-list 匹配；JSON `meta.caller`/`meta.callerPid` 只能作为交叉检查，不能作为授权事实。详见 `docs/architecture/FactoryGuard_智守3.0_可信模块身份与秘密边界.md`。
- 业务 socket 以 `fg-core` 为默认唯一业务调用方；仅允许 `fg-agent` 的列明方法白名单直连和 `fg-egress` 的 `provider.secret.lease` 白名单直连。supervisor 只开放 `ping`、`version.get`、`doctor.get`、`system.health` 和 `shutdown` 等生命周期方法。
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
  "method": "incident.list",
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

### 6.1 正式 manifest

正式运行时只由 `factoryguard-supervisor --manifest <path> --autostart` 启动。manifest 是非敏感 JSON，不允许包含密码、令牌、设备凭据、真实媒体路径或任意 shell 片段。

```json
{
  "schemaVersion": "2.0",
  "modules": [
    {
      "name": "fg-data",
      "executable": "/opt/factoryguard/bin/fg-data",
      "arguments": [],
      "workingDirectory": "/opt/factoryguard",
      "environment": {"FG_RUN_DIR": "/run/factoryguard"},
      "protocol": "v2",
      "dependsOn": [],
      "autoStart": true,
      "startupTimeoutMs": 10000,
      "doctorTimeoutMs": 3000,
      "shutdownTimeoutMs": 3000,
      "termTimeoutMs": 3000
    }
  ]
}
```

字段约束：

| 字段 | 约束 |
| --- | --- |
| `name` | 唯一；匹配 `^[a-z][a-z0-9-]{1,31}$`；不得冒用 supervisor 名称 |
| `executable` | 绝对路径且当前用户可执行；禁止 shell 字符串和命令行拼接 |
| `arguments` | 字符串数组，按原样传给 `QProcess`，不经过 shell |
| `workingDirectory` | 可省略；存在时必须是绝对目录 |
| `environment` | 可省略；只允许字符串键值，不继承 manifest 外的隐式秘密 |
| `protocol` | 产品 manifest 必须为 `v2`；`v1` 只保留给显式兼容测试，不得作为正式部署配置 |
| `dependsOn` | 必须引用 manifest 中已存在模块，且依赖图无环 |
| `autoStart` | 默认 `true`；固定核心模块不得关闭 |
| `startupTimeoutMs` | 进程启动和首次 doctor 门禁的总期限，范围 `200..30000` |
| `doctorTimeoutMs` | 单次 `doctor.get` 的期限，范围 `200..10000` |
| `shutdownTimeoutMs` | UDS shutdown 后等待正常退出的期限，范围 `200..30000` |
| `termTimeoutMs` | `SIGTERM` 后等待退出的期限，范围 `200..30000` |

固定模块集合为 `fg-data`、`fg-ops`、`fg-discovery`、`fg-media`、`fg-egress`、`fg-agent`、`fg-core`。正式 manifest 必须完整包含七个直接子模块（加 supervisor 共八个产品进程）；测试 manifest 可以附加 fixture，但 fixture 不得使用核心保留名称。

仓库提交的正式 manifest 模板不得写入开发机绝对路径或秘密。启动脚本必须根据仓库根目录、构建产物位置、`FG_RUN_DIR` 和 `FG_WEB_ROOT` 在运行时生成临时 manifest。
停止入口只发送目标 supervisor 的 `supervisor.shutdown`，随后等待 PID/PGID 退出并复核 socket 与 PID 文件清理；不得使用 `pkill -f` 或按名称模糊匹配。

### 6.2 启动顺序与 READY 门禁

启动顺序固定为：

```text
fg-data -> fg-ops -> fg-discovery -> fg-media -> fg-egress -> fg-agent -> fg-core
```

每一模块启动后，supervisor 必须等待其模块 UDS 出现并在期限内调用 `doctor.get`。只有以下条件全部满足，模块状态才可从 `STARTING` 变为 `RUNNING`：

1. 进程仍由该 `QProcess` 持有且 PID 未变化。
2. `doctor.get` 的 `pid` 与进程 PID 一致。
3. `doctor.get` 的 `status` 为 `READY`。
4. 所有 `dependsOn` 模块已经处于 `RUNNING`。

`STARTING`、`DEGRADED`、`FAILED`、超时、PID 不一致或 doctor 不可达都表示启动失败。`fg-core` 只有在其余六个业务模块 READY 后才允许启动；在纯 C++ 产品主链中，不得由 Python 或测试工具提前开放浏览器入口。

模块的 `protocol` 决定帧格式：

- `v1`：4 字节小端 payload 长度 + UTF-8 JSON。
- `v2`：本文第 3 节的 8 字节头 + UTF-8 JSON。

产品运行时的所有模块使用 `v2`。supervisor 的 `v1` 编解码只用于迁移兼容测试；不能把 v2 帧写给显式声明为 v1 的测试夹具。

### 6.3 停止顺序与协议兼容

停止顺序固定为启动顺序的逆序：

```text
fg-core -> fg-agent -> fg-egress -> fg-media -> fg-discovery -> fg-ops -> fg-data
```

`shutdownAll()` 必须按上述顺序停止，不得依赖 `QMap` 字母序。普通停止流程为：

1. 按该模块 manifest 的 `protocol` 发送 `shutdown` 请求。
2. 在 `shutdownTimeoutMs` 内等待进程正常退出。
3. 向进程组发送 `SIGTERM`，在 `termTimeoutMs` 内等待。
4. 向进程组发送 `SIGKILL`，等待并确认 PID 消失。
5. 清理 PID 文件和 supervisor 管理的模块 socket。

UDS shutdown 失败不得跳过剩下来的信号与 PID 复核步骤，但必须以错误日志记录；最终结果仍以“进程组已退出、PID 不再存在、资源已清理”为准。

### 6.4 失败回滚

`startAll()` 任一步失败时必须：

1. 停止继续启动后续模块，尤其不得在依赖未就绪时启动 `fg-core`。
2. 按已成功启动模块的逆序执行停止流程。
3. 清理已创建的子进程组、PID 文件、socket 和 supervisor 监听 socket。
4. 返回非零状态和明确失败模块；不得把整体状态报告为 `READY`。

单模块重启必须只重启该模块及其依赖方允许的受影响范围；首版由 `fg-core` 调用 supervisor 进行单模块重启时，必须先确认目标模块存在、名称在允许列表内，并在重启后重新执行 READY 门禁。浏览器不能指定可执行文件、参数、PID 或信号。

### 6.5 生命周期验收

supervisor CTest 至少覆盖：

- 固定启动与停止顺序。
- 依赖未 READY 时 `fg-core` 不启动。
- v1 与 v2 的 `doctor.get`/`shutdown` 帧编码。
- READY 超时、doctor 状态非 READY、PID 不一致和启动失败逆序回收。
- UDS shutdown 正常退出、UDS 失败后 SIGTERM、SIGTERM 失败后 SIGKILL。
- 进程 PID/PGID、PID 文件、模块 socket、supervisor socket 和临时文件清理。
- 重复启动/停止/重启不遗留同名 socket 或旧进程组。

## 7. 业务方法族

### 7.1 `fg-data`

身份与权限：

- `auth.bootstrap_status`
- `auth.bootstrap_root`
- `auth.login`
- `auth.validate`
- `auth.logout`
- `auth.change_password`
- `authz.catalog`
- `authz.check`
- `user.list`
- `user.create`
- `user.update`
- `user.status.set`
- `user.password.reset`
- `user.permission.set`
- `user.scope.set`

拓扑与业务：

- `topology.sites`
- `topology.channels`
- `topology.channel.get`
- `topology.devices`
- `topology.device.upsert`
- `topology.device.update`
- `event.ingest`
- `incident.list`
- `incident.detail`
- `incident.assist`
- `incident.create`
- `incident.transition`
- `incident.timeline`
- `evidence.status`
- `evidence.lookup`
- `evidence.update`
- `recording.segment.complete`
- `media.timeline`

用户管理与险情只读辅助摘要约束：

- `user.list` 返回 `mustChangePassword`、`createdAt`、`updatedAt`，不得返回密码哈希。
- `user.update`、`user.status.set`、`user.password.reset`、`user.permission.set`、`user.scope.set` 仅 root 可调用；root 账号不可通过管理员状态或重置密码接口停用/重置。
- `user.password.reset` 只接受非 root 目标，默认 `requireChange=true`，撤销目标用户全部会话；`auth.change_password` 校验当前密码，新密码 12–128 位且不同于旧密码，成功后撤销全部会话。
- `incident.assist` 只读聚合已有固定快照报告、`agent_event_brief`、规则建议、关联拓扑/场景与业务事件；不创建 AI 运行、不改变险情状态、不写通知或设备控制；返回事实引用与只读声明。

Agent 固定快照持久化：

- `agent.run.begin`
- `agent.run.finish`
- `agent.report_create`
- `agent.report.get`
- `agent.reports.list`
- `agent.findings.list`
- `agent.schedule_due`
- `agent.task_upsert`

浏览器发起的 `agent.run.begin` 必须同时携带 `requesterUserId`、`siteId`、`snapshotId`、`reportType`、`triggerType=MANUAL`、`idempotencyKey` 和 `requestHash`。`idempotencyKey` 为 8–128 个安全 ASCII 字符；`requestHash` 是 `fg-core` 对规范化请求体计算的 64 位小写十六进制 SHA-256。`fg-data` 在同一个 `agent_scheduler.db` `BEGIN IMMEDIATE` 事务中插入幂等记录和 `agent_run`，并以 `(requester_user_id,idempotency_key)` 唯一约束保证并发请求只产生一个 run。

`agent.run.begin` 的重放语义固定为：`RUNNING` 返回 `CONFLICT` 且 `retryable=true`；`COMPLETED` 返回原 `runId`、`reportId`、`mode`、嵌入报告和 `replayed=true`；`FAILED` 返回 `CONFLICT` 并要求新键；同键不同 `requestHash` 返回 `CONFLICT`。完成重放只要求请求者对目标报告仍有 `agent.view` 和场所范围，不得扩大普通 `agent.report.get` 的 `agent.report.view` 权限。

`agent.run.finish` 只能由 run 创建者调用。带幂等键的完成必须同时提交与 run 匹配的 `reportId`、`mode` 和 `requestHash`；`fg-data` 在同一事务中更新 `agent_run` 与幂等记录。相同完成请求重放返回原完成状态，竞争性或冲突的完成结果返回 `CONFLICT`，不得覆盖首次结果。`FAILED` 不生成报告，幂等记录标记为 `FAILED`。

外发邮件草稿与一次性确认：

- `notification.draft.create`
- `notification.draft.get`
- `notification.confirm`
- `notification.delivery.get`
- `notification.delivery.complete`
- `notification.smtp.config.get`
- `notification.smtp.config.set`

`notification.draft.create` 只接受已发布报告、固定模板 `situation-email/v1`、1–5 个服务端域白名单收件人、固定审核结构和 Core 计算的 SHA-256 内容哈希。`fg-data` 自行生成 32 字节一次性确认令牌，只在创建响应中返回明文一次，数据库仅保存其 SHA-256。

`notification.confirm` 必须同时校验请求用户、场所范围、`agent.notification.send`、`integration.smtp.send`、草稿所有者、内容哈希、令牌摘要、过期时间和唯一幂等键。草稿状态迁移与 Outbox 入队位于同一个 `factoryguard.db` `BEGIN IMMEDIATE` 事务中；Outbox payload 只保存 `draftId`，不保存正文或收件人。重复确认返回 `CONFLICT`，不得恢复明文令牌或再次入队。

`outbox.claim` 只领取 `PENDING`，以及非 `notification.send` 的到期 `FAILED` 任务；领取使用条件更新并检查影响行数。`notification.send` 一旦领取绝不自动重领。`notification.delivery.get` 仅对已领取、已确认的草稿返回一次投递材料和运行时解密后的 SMTP 配置；`notification.delivery.complete` 只允许 `SENT/FAILED`，并在同一事务更新 Outbox 与草稿状态。失败邮件只能由用户重新起草，不能自动重试。

`notification.smtp.config.set` 仅 root 可调用，密码用 AES-256-GCM 加密保存；普通配置读取只返回 `hasPassword`，不返回密码或密文。审计只记录草稿 id、内容哈希、状态和错误码，禁止记录正文、收件人、令牌或 SMTP 密码。

运维、审计与秘密：

- `ops.ingest_batch`
- `ops.metrics.query`
- `ops.alerts.list`
- `ops.alert.ack`
- `ops.alert_rule.command`
- `provider.config.get`
- `provider.config.set`
- `provider.secret.get`
- `provider.secret.lease`
- `integration.secret.set`
- `integration.secret.get`
- `outbox.claim`
- `outbox.complete`
- `audit.append`
- `audit.query`
- `system.integrity`
- `system.backup`

`provider.secret.get` 是保留的内部取密方法，成功响应固定为
`{"secret":"<runtime secret>"}`。它不是浏览器 API，调用方不得记录、缓存或回显
该字段；`provider.config.get` 只返回 `hasApiKey`，不返回密钥或密文。

`provider.secret.lease` 仅允许 `fg-egress` 调用，用于单次外部出站请求。响应只在该次请求内使用，不得写入日志、审计、错误详情、WebSocket 或后续查询；`fg-egress` 不得缓存租约密钥。

3.1 Phase 1 的 SourceType/Source/Point/凭据/健康和 Ingress 方法族见第 12.1、12.2 节，已实现并通过 Phase 1 门禁。

### 7.2 `fg-discovery`

- `source.discover`
- `source.discovery.candidates`
- `source.health`
- `device.discover`
- `device.health`
- `device.media_ticket`
- `event.candidate`
- `device.control`
- `event.ingest_external`

`fg-discovery` 负责发现摄像头、传感器等数据源候选，以及 ONVIF/GB28181/RTSP 探测、媒体票据和既有摄像头控制接口。候选 `suggestedName` 可在注册 Source 时改名，注册后的 `sourceId` 保持稳定。真实设备凭据、真实 RTSP URL 和摄像头网络请求只在 `fg-discovery` 内处理；`fg-agent` 仅可调用 `source.discover`、`source.discovery.candidates`、`device.discover`、`device.health`、`source.health` 等只读发现方法。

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

所有目标必须通过服务端 allow-list、scheme、端口和 DNS/IP 策略校验。`fg-egress` 不接受任意 URL 代理，不读取 SQLite 或媒体文件。Provider Secret 由 `fg-egress` 向 `fg-data` 调用 `provider.secret.lease` 获取，只在当次外发流程内使用。

当前实现状态：`egress.llm.complete` 和 `egress.webhook.send` 已实现并有本地 CTest；`egress.smtp.send` 已实现 SMTPS/强制 STARTTLS 传输和本地 SMTPS TLS 夹具；`egress.sms.send` 已实现固定 HTTP JSON 适配器和本地网关夹具。邮件草稿、内容策略自审核、SHA-256 内容哈希、一次性确认、并发状态检查、Outbox 投递成功/失败/超时和事件脱敏已有 C++ 组件链 CTest。真实企业 SMTP、STARTTLS 过程夹具、AUTH LOGIN/OAuth2、前端邮件操作页、投递回执和真实短信网关仍未验证。

`egress.sms.send` 只接受以下固定字段：

```json
{
  "endpoint": "https://sms-gateway.example.com/v1/messages",
  "token": "runtime-only-secret",
  "recipients": ["+8613800138000"],
  "templateId": "incident.alert",
  "variables": {"incidentId": "incident-1", "severity": 3},
  "idempotencyKey": "notification:incident-1:sms",
  "timeoutSeconds": 15
}
```

`endpoint` 必须通过 origin allow-list，不接受查询串、片段、userinfo 或重定向；`token` 只进入 `Authorization: Bearer`，不得写入日志、响应或请求体；`recipients` 为 1–5 个去重 E.164 号码；`templateId`、`idempotencyKey` 和变量名使用字符白名单；`variables` 只允许最多 16 个扁平字符串、有限数字或布尔值。服务端固定发送 `{recipients, templateId, variables}`，不提供任意请求头、任意 JSON 或供应商 SDK 代理。

### 7.6 `fg-agent`

- `agent.chat`
- `agent.run`
- `agent.situation`
- `agent.reports.list`
- `agent.report.get`
- `agent.findings.list`
- `agent.provider.get`
- `agent.provider.set`
- `agent.provider.test`

`fg-agent` 是独立固定快照 Agent 进程，由 `fg-core` 转发业务请求，并仅可按下述白名单调用其他模块：

- `fg-data`：`auth.context`、`authz.check`、`incident.list`、`incident.detail`、`source.list`、`telemetry.summary.query`、`risk.trigger.list`、`provider.config.get`、`provider.config.set` 与 `agent.*` 持久化方法；
- `fg-discovery`：`source.discover`、`source.discovery.candidates`、`device.discover`、`device.health`、`source.health`；
- `fg-media`：`media.status`；
- `fg-ops`：`ops.status`、`ops.snapshot.pull`；
- `fg-egress`：`egress.allowlist.check`、`egress.llm.complete`。

`fg-agent` 不打开 SQLite、不读取媒体/证据文件、不直接连接摄像头、不直接发起外部网络请求，也不接收 Provider Secret 明文。

## 8. 已删除的 v2 方法

以下 v1 Agent tool-call 方法在 v2 中禁止存在：

- `agent.tool_schema`
- `agent.tool_query`
- `agent.context.install`
- `agent.context.revoke`

v2 Agent 由独立 `fg-agent` 一次性构建固定快照，再通过白名单调用 `fg-egress` 生成报告和自然语言回答；`fg-core` 只负责入口校验、路由转发和 WebSocket 通知。自然对话只把经校验的问题文本作为不可信输入，不保存聊天历史，不提供 tool-call loop。LLM 不能选择数据源、追加查询、扩大场所范围、切换用户身份或执行任何业务写操作。`fg-agent` 独立线程轮询 `agent.schedule_due`，内部以 `SCHEDULED` 元数据触发报告，外部 `agent.run` 不能伪造调度字段。

## 9. 媒体票据与流

- `media_stream_ticket` 由 `fg-discovery` 签发，绑定 channel、逻辑 sourceRef、动作、nonce 和有效期。
- `evidence_ticket` 由 `fg-data` 签发，绑定 evidence id、相对对象键、动作和有效期。
- `fg-discovery` 内部解析 sourceRef 到真实摄像头 URL；`fg-core` 永不接收真实 URL 或设备凭据。
- 只有 `fg-media` 解密并校验媒体票据，只有 `fg-media` 打开媒体/证据文件。
- HLS playlist、分片和 MP4 证据都经 `fg-core` 字节代理；不得把媒体目录暴露给浏览器或静态文件服务器。

## 10. 超时、幂等与取消

- 状态写请求必须携带 `idempotencyKey`；重复键默认返回同一结果。外发确认是安全例外：所有重复确认必须返回 `CONFLICT`，不得再次入队。
- `fg-core` 为每个请求生成 `traceId`，并在所有下游调用中传播。
- 客户端断开时，`fg-core` 必须向正在流式传输的模块发送 `CANCEL` 或关闭连接。
- 模块不得在客户端取消后继续无限缓冲；媒体任务是否继续录像必须由业务状态决定，而不是由 HTTP 连接决定。
- 数据库写事务和 Outbox 状态转换由 `fg-data` 负责，`fg-core` 不假定跨模块分布式事务。
- 邮件草稿和 Outbox 必须位于同一 SQLite 数据库，以保证确认与入队原子化；`agent_scheduler.db` 中的报告只用于创建草稿时的只读核验，不参与该事务。

## 11. 实现门禁

v2 IPC 只有在以下条件全部满足后才可从 Draft 标记为 Frozen：

1. supervisor、fg-core 和六个业务模块均有独立 CMake、进程入口、doctor 和 CTest。
2. `SO_PEERCRED`、目录/socket 权限和错误路径有自动化测试。
3. HLS 分片和 MP4 Range 的字节流经过背压、取消和慢客户端测试。
4. `rg` 证明 v2 产品路径不存在 Agent tool-call 方法。
5. 完整 E2E 通过，且停止后无 PID、进程组、socket 或端口残留。

## 12. 3.1 多源接入与 AI 辅助方法（Phase 1–2 IMPLEMENTED；Phase 3+ TARGET / NOT IMPLEMENTED）

本节定义 FactoryGuard 3.1 的 `fg-data` 方法族。12.1、12.2 的 Phase 1 方法，以及 12.3 的 Phase 2 遥测/规则方法已实现并通过 CTest/8 进程黑盒门禁；12.4–12.5 仍为 `TARGET / NOT IMPLEMENTED`。业务仍经各模块 UDS 调用，不新增 `fg-ingress`、`fg-integration` 或共享 C++ 接口库；`fg-core` 不打开 SQLite，不读取媒体/证据文件，也不接收已存 Source Secret。

### 12.1 SourceType、Source、Point 与凭据（IMPLEMENTED / PHASE 1）

- `source_type.list`
- `source_type.get`
- `source_type.create`
- `source.list`
- `source.get`
- `source.create`
- `source.update`
- `source.disable`
- `source.health.get`
- `source.point.list`
- `source.credential.create`
- `source.credential.rotate`
- `source.credential.disable`
- `source.credential.list`

规则：

- `source_type.create`、`source.credential.create/rotate/disable` 仅 root 可调用；`fg-core` 先校验会话和权限，`fg-data` 再校验 `requesterUserId`、Site 范围和 root 身份。
- `source_type + version` 不可变；被引用的版本不得删除；SourceType Manifest 只允许声明式白名单字段，禁止 C++、SQL、Shell、脚本、任意 URL、路径或动态库。
- `source.credential.create/rotate` 的明文 Secret 只能在当次响应中返回一次；`fg-data` 以 AES-256-GCM 密文保存，`fg-core` 不得缓存、记录或转发到浏览器以外的路径。`source.credential.list` 只返回摘要。
- 不存在返回 Source Secret 明文或密文的通用 IPC 方法；Ingress 校验在 `fg-data` 内部完成。创建/轮换响应中的一次性 Secret 不得进入日志、审计、IPC 错误、WebSocket 或后续查询。
- 当前 `mtlsFingerprint` 配置的凭据在 HTTP 监听器未实现客户端证书校验前 fail-closed，不能据此宣称 mTLS 已实现。

### 12.2 Ingress 接收、Nonce 与原始消息箱（Phase 1–2 IMPLEMENTED；`ingress.raw.get` TARGET）

Phase 1 已实现：

- `ingress.message.accept`
- `ingress.batch.accept`
- `ingress.receipt.get`
- `ingress.nonce.prune`

后续目标（未实现）：

- `ingress.raw.get`

规则：

- `fg-core` 将受长度限制的原始请求体、Source 认证头和 traceId 传给 `fg-data`；`ingress.message.accept`/`ingress.batch.accept` 在 `fg-data` 内完成凭据解密、常量时间 HMAC 校验、时间窗校验、Nonce 去重、Source/Site/Area 绑定、`messageId` 幂等和 `ingress_message` 落库。
- 认证失败返回 `401 UNAUTHORIZED`，越权绑定返回 `403 FORBIDDEN`，语义校验失败返回 `422 VALIDATION_FAILED`；日志与错误详情不得包含 Secret、完整签名或完整原始报文。
- Phase 2 中，接收事务先提交原始消息和 receipt，随后由 `fg-data` 执行受控同步规范化并评估同一 Site/Area 的启用规则；`ingress.message.accept`/`ingress.batch.accept` 响应包含最终 `processingStatus` 和 `errorCode`。成功为 `PROCESSED`，失败为 `FAILED`/`RETRYING` 并保留原始消息，不得删除原始证据。
- 规范化仅在原始消息持久化之后进行；`telemetry`/`event` 分别写入 `telemetry_sample`/`standard_event_v3`，`heartbeat`/`status` 经校验后标记 `PROCESSED`。Phase 2 不创建或关联统一 Incident；规则触发只写 `risk_trigger`，保持 `PENDING_PHASE3`。
- `ingress.raw.get` 属于后续规范化/重试能力，尚未实现，绝不得经浏览器或静态资源暴露；`ingress.nonce.prune` 只清理超过认证时间窗和重放保护期限的 Nonce。
- 合法重试（同一 `messageId`、新 timestamp/nonce）必须返回已有 receipt，不重复写原始消息、不重复规范化，也不重复评估或触发规则；同一 `messageId` 不同正文仍返回 `CONFLICT`。

### 12.3 遥测与规则（IMPLEMENTED / PHASE 2；Phase 3 Incident 关联 TARGET）

- `telemetry.sample.ingest`
- `telemetry.sample.query`
- `telemetry.summary.query`
- `telemetry.retention.cleanup`
- `risk.rule.list`
- `risk.rule.create`
- `risk.rule.update`
- `risk.rule.enable`
- `risk.rule.disable`
- `risk.evaluate`
- `risk.state.get`
- `risk.trigger.commit`
- `risk.trigger.list`

规则：

- `telemetry.sample.ingest` 仅 root 可调用，必须引用已持久化的 `ingress_message`，校验 SourceType 版本、Point 类型/范围/单位/质量码，并按 `(source_id, sample_id)` 或 `(source_id, source_point_id, observed_at, value_hash)` 去重；同键不同内容返回 `CONFLICT`。
- `telemetry.sample.query` 支持 `latest`/`recent`/`range`、来源/Point/质量过滤、时间范围上限和签名游标；`telemetry.summary.query` 返回固定时间窗统计、趋势、质量、序号/缺测、覆盖度、bucket、`summaryHash` 和 `factId`，无样本返回 `MISSING` 而非“正常”。`telemetry.retention.cleanup` 仅 root 可调用，支持 `dryRun`/`asOf`，保留触发引用样本、触发记录和审计。
- 规则是声明式白名单，未知字段、脚本、SQL、URL、路径、动态库和未声明操作符一律拒绝；支持 `gt`/`gte`/`lt`/`lte`/`eq`/`neq`、`sustainSeconds`、`rate_gt`/`rate_lt`、`all`/`any` 和同 Site/Area 两源 `cross_source_window`。
- 规则评估是确定性计算；LLM 不能触发、覆盖或绕过规则结论。重启时保守复位活跃计时状态并记录恢复错误码；陈旧/乱序评估不复用旧计时器。
- `risk.trigger.commit` 在 Phase 2 的 `BEGIN IMMEDIATE` 事务内完成查重、`risk_trigger` 写入、规则状态更新和脱敏审计；`(rule_id, dedup_key)` 唯一，重复提交返回原触发并标记 `deduped=true`。Phase 2 的触发记录固定为 `association_status='PENDING_PHASE3'`、`incident_id=NULL`，不查找未关闭险情、不创建/关联 Incident、不写 `incident_source`、不做严重度升级；这些事务扩展属于 Phase 3，当前为 `TARGET / NOT IMPLEMENTED`。
- 规则定义与启停复用既有权限 `event_rule.manage` + Site 范围，触发查询使用 `telemetry.view` + Site 范围；`fg-data` 复核规则和 Source 的实际 Scope。清理任务不得删除审计、规则触发记录或证据摘要。

### 12.4 统一险情、多源来源与证据索引（TARGET / NOT IMPLEMENTED）

- `incident.manual.create`
- `incident_source.link`
- `incident_source.list`
- `incident_provider_evidence.create`
- `incident_provider_evidence.update`
- `incident_provider_evidence.list`
- `incident.timeline`

规则：

- `incident.area_id` 必填，`incident.channel_id` 可空，`incident.primary_source_id` 可空；视频只是可选来源，不是险情硬约束。
- `incident_source` 只接受合法 `(sourceKind, sourceId, relationType)`，同一关系重复提交返回已有关系；不同 Site/Area 的 Source 不得误关联。
- 视频证据文件仍由 `evidence_clip` 和 `fg-media` 负责；`evidence_clip.channel_id` 保持必填。传感器、事件集合、人工上报和系统快照通过 `incident_provider_evidence` 建立统一证据索引，不将非视频数据伪装成视频频道。
- `fg-media` 不解析传感器 JSON，`fg-discovery` 不承担所有工业协议；私有协议由外部 Adapter 转换为 `factoryguard.ingress/v1`。

### 12.5 AI Assist 运行与决定（TARGET / NOT IMPLEMENTED）

- `ai_assist.context.get`
- `ai_assist.run.begin`
- `ai_assist.run.finish`
- `ai_assist.run.get`
- `ai_assist.decision.record`

规则：

- `ai_assist.run.begin` 必须按 `(requesterUserId, idempotencyKey)` 幂等，返回已有运行或 `CONFLICT`；不得把失败键自动重启。
- `ai_assist.context.get` 只返回服务端白名单、按 Site/Incident 授权裁剪的最小上下文；不得返回密码、API Key、Token、Secret、Cookie、UDS、绝对路径、RTSP URL、SQL、HTML、完整原始报文或无上限遥测。
- `fg-core` 构建固定上下文和 `contextHash`，调用既有 `egress.llm.complete`；输出通过 exact-key schema、citation、覆盖度、动作白名单、长度和敏感信息校验后，才可调用 `ai_assist.run.finish` 持久化为 `COMPLETED`；校验失败、超时或 Provider 不可用记录为 `DEGRADED`/`FAILED` 并给出固定规则降级摘要。
- `ai_assist.decision.record` 只记录人工 `ACCEPTED`/`REJECTED`，同一 `(runId, suggestionId)` 只能有一个最终决定；不得自动改变险情状态、自动通知或自动控制设备。
- 继续复用 `egress.llm.complete`，不新增任意 URL 代理、工具调用或自主查询方法；第 8 节禁止的 `agent.tool_*`、`agent.context.*` 仍然不得出现。

### 12.6 实现门禁

Phase 1 已通过：

1. `fg-data` Phase 1 方法族具备权限、Site/Area 隔离、幂等、冲突、限流、迁移和审计 CTest；`fg-core` 不接触 SQLite 或媒体文件。
2. `SO_PEERCRED`、socket 权限、1 MiB 请求体上限、UTF-8/JSON 深度限制和错误脱敏覆盖 Phase 1 新方法。
3. Source Secret 解密、常量时间 HMAC、时间窗、Nonce 去重和原始消息落库只在 `fg-data`；负向测试证明 Secret 不进入 `fg-core` 响应、日志、审计或 WebSocket。

Phase 2 已通过：

4. V3 前向迁移完成备份、单事务、回滚、半迁移拒绝和旧表 `NOT NULL` 不变校验；遥测、标准事件暂存、规则、状态恢复、触发去重和保留清理具备 CTest。
5. Phase 2 真实八进程黑盒覆盖 Ingress 规范化、水浸/事件/两源窗口规则、窗口边界、重启恢复、去重保持、遥测查询/摘要、保留清理保持触发引用和 Secret/签名/原始载荷泄漏检查。
6. `risk_trigger` 的 Phase 2 结果保持 `PENDING_PHASE3` 且 `incident_id=NULL`，未伪造频道或统一险情。

Phase 3+ 尚未通过，继续保持 `TARGET / NOT IMPLEMENTED`：

7. 统一 Incident 查找/合并、`incident_source`、多源证据、统一时间线、旧表重建、无状态 AI 运行/决定和人工上报均未实现或验证。

## 13. 3.1 设备网络、连接器与态势事件增量（已实现）

1. `fg-data` 新增 `topology.graph.query`、`topology.node.upsert/update`、`topology.layout.save`、`topology.edge.upsert/delete`、`topology.scenario.upsert/disable`、`topology.scenario_link.upsert/delete`、`topology.node.preview`、`topology.export/import`。
2. `fg-data` 新增 `connector.type.list`、`connector.instance.list/get/create/update/delete/health`、`connector.credential.create/rotate/disable`；连接器 Secret 以 AES-256-GCM 密文保存，仅 root 可创建/轮换/停用，明文只在当次响应返回。
3. `fg-data` 新增 `situation.event.append`、`events.recent`、`events.subscribe`、`agent.event.cursor`、`agent.event.ack`、`agent.event_brief.save`、`agent.events.list`；业务事件 payload 做敏感字段过滤。
4. `fg-discovery` 新增 `connector.adapter.list`、`connector.probe`、`connector.discover`，作为协议无关设备网关；`connector.probe` 空配置返回 `DECLARATION_ONLY`，`reachability` 为 `NOT_ATTEMPTED`，不声明真实协议连通性。
5. `fg-agent` 新增 `agent.event.notify` 入口与事件驱动运行；快照新增拓扑、连接器与业务事件事实，报告新增 `SENSOR_FAULT_HYPOTHESIS`、`CONNECTOR_UNHEALTHY`、`SCENARIO_IMPACT` 等发现。
6. 旧表 `NOT NULL` 约束未在 V4 修改；统一 Incident、多源证据、人工上报与 Phase 5 AI 辅助仍为 `TARGET / NOT IMPLEMENTED`。
