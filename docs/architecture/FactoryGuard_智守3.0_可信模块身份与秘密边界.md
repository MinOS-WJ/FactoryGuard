# FactoryGuard 智守 3.0 可信模块身份与秘密边界

> 文档版本：V1.1
> 修订日期：2026-12-03
> 状态：P0-1/P0-2 对应代码与自动测试已落地，待最终交付验收和人工复审
> 文档职责：UDS 来源身份、用户授权双门禁、Agent 写入范围和秘密边界
> 架构导航：`README.md`
> 关联：`ADR-001-pure-cpp-backend.md`、`contracts/ipc-v2-draft.md`

本文只描述纯 C++ v2 运行时的内部安全边界。v1 Python 过渡路径不得用本文中的能力声明替代其实际验收结论。

## 1. 为什么不能信任 JSON 里的 caller

服务端收到的 JSON 字段都可以被同一 UID 下的进程伪造。以下字段只能作为追踪或业务参数，不能作为内部身份事实：

- `meta.caller`
- `meta.callerPid`
- `params.requesterUserId`
- `params.role`
- `params.isRoot`
- `params.siteIds`

真正的内部来源由 Linux 内核在连接建立时提供，再由服务端推导；用户身份由 `fg-core` 完成会话、CSRF 和权限校验后，作为业务参数传给 `fg-data`。

## 2. 服务端内部身份推导

所有 UDS 服务端在 accept 后执行：

1. 使用 `SO_PEERCRED` 读取对端 `pid`、`uid`、`gid`。
2. 校验 UID/GID 与当前服务进程所属专用服务账号一致。
3. 读取 `/proc/<pid>/exe`，解析真实可执行文件的 basename。
4. 只把 basename 与显式 allow-list 中的模块名匹配。
5. 将推导出的模块名保存为本次连接的唯一内部来源。

允许的映射至少包括：

| socket | 允许来源 | 允许用途 |
| --- | --- | --- |
| `factoryguard-data.sock` | `fg-core` | 全部业务读写、固定 Agent 持久化、运维指标写入和查询 |
| `factoryguard-data.sock` | `factoryguard-supervisor` | 仅 `ping`、`version.get`、`doctor.get`、`system.health`、`shutdown` |
| 其他业务 socket | `fg-core` | 本模块公开业务方法；另有明确的 supervisor shutdown 例外时单独记录 |
| `factoryguard-supervisor.sock` | `factoryguard-supervisor` | 全部生命周期查询和固定模块启停，不接受任意路径、PID、信号或命令 |
| `factoryguard-supervisor.sock` | `fg-core` | 仅 `supervisor.status`、`supervisor.process.list`、`supervisor.process.restart`、`supervisor.logs.tail` |

规则：

- 不接受 JSON 自报的调用来源作为授权依据。
- 未知可执行文件、无法读取 `/proc/<pid>/exe`、PID 已消失或 basename 不在 allow-list 时，服务端返回 `FORBIDDEN` 并关闭连接。
- `SO_PEERCRED` 的 `pid` 只用于解析本次连接的来源；日志只记录模块名和连接结果，不打印完整可执行文件路径。
- supervisor 自身可调用全部管理方法；`fg-core` 只能调用状态、进程列表、固定模块重启和日志尾部查询，不能调用 `supervisor.shutdown`、`start` 或 `stop`。
- 同一 UID 不是强沙箱。生产部署必须为 supervisor、core 和各业务模块使用独立系统账号，并通过目录 owner/group/mode 或 ACL 逐 socket 授权。

## 3. fg-core 是唯一业务调用者

`fg-data`、`fg-device`、`fg-media`、`fg-ops`、`fg-egress` 的业务方法只接受 `fg-core`：

- 浏览器不得连接任何 UDS。
- 业务模块之间不得直接连接。
- supervisor 不代理业务请求，也不调用设备、媒体、指标或外部发送方法。
- 内部来源校验在 `fg-core` 生成的用户会话上下文之外独立执行；来源通过不代表用户权限通过。

`fg-core` 每次调用 `fg-data` 时，必须把服务端会话中的用户 ID 写入业务参数；不得把浏览器请求体里的 `requesterUserId` 原样透传。

## 4. 固定 Agent 的身份与写入范围

Agent 不是独立网络服务，不拥有 tool-call、自主查询、历史会话或设备控制。它由 `fg-core` 的固定流程执行：

```text
会话与权限
  -> 固定状态快照
  -> 固定脱敏提示词
  -> 一次 LLM 或规则报告
  -> 固定 JSON validator
  -> fg-data 持久化
  -> WebSocket 报告通知
```

`fg-data` 必须校验：

- `agent.run.begin`：调用者必须是 `fg-core`；requester 必填；requester 具有 `agent.view`，且对请求 `siteId` 有场所范围。浏览器发起的人工运行还必须携带安全 `idempotencyKey` 与规范化请求的 SHA-256；同键不能创建第二个 run。
- `agent.run.finish`：requester 必须是该 run 的创建者，或由明确授权的内部调度流程以同一身份完成；成功完成必须提交匹配的 `reportId` 与 `mode`，并与幂等记录在同一事务更新。
- `agent.report_create`：requester 必须是该 run 的创建者；run 的 site、snapshot、report type 必须与报告一致；报告 citations 只能引用快照事实。
- `agent.task_upsert`：只允许 `fg-core` 的固定 Agent 逻辑调用；任务所有者固定为 `factoryguard-agent`；run 必须属于同一 site 和同一 requester。
- Agent 不得写入险情、设备、证据、用户、权限或其他业务表。

## 5. 秘密的单次内部使用

密钥密文只保存在 `fg-data`，并使用两个相互独立的本地 32 字节密钥域：

- Provider、Webhook、SMTP 和短信密钥使用 AES-256-GCM 加密。
- 秘密主密钥由 `FG_SECRET_KEY_FILE` 指定，默认 `data/.factoryguard.key`，信封前缀为 `FGA1`。
- 媒体和证据票据密钥由 `FG_TICKET_KEY_FILE` 指定，默认 `data/.factoryguard-ticket.key`，信封前缀为 `FGT1`。
- `fg-device` 与 `fg-media` 只读取票据密钥；Provider、Webhook、SMTP 和短信秘密只使用秘密主密钥。
- 两把密钥必须为 32 字节普通文件、当前服务账号所有、精确 `0600`、拒绝符号链接，且内容不得相同。
- 任何密钥均不得由 `fg-core`、浏览器或其他非授权模块直接读取。
- 明文秘密不出现在 HTTP 响应、WebSocket 消息、IPC 事件、日志、错误详情或前端构建产物中。
- `fg-core` 只能在一次受控出站流程中，向 `fg-egress` 传递当次请求所必需的最小秘密；不得缓存、持久化或回显。
- `fg-egress` 只接受 allow-list 目标和固定模板请求，不提供任意 URL 代理。
- 浏览器不存在读取 Provider、Webhook、SMTP 或短信 secret 的路由。
- `integration.secret.get`、`provider.secret.get` 属于内部方法；即使被 `fg-core` 调用，也只允许用于服务端验证或出站编排，不能映射为浏览器 API。

## 6. 来源白名单和用户权限是两道独立门禁

任一业务方法必须同时满足：

1. 连接来源是允许的 C++ 模块。
2. 请求携带由 `fg-core` 建立的服务端会话用户身份。
3. 该用户具有方法要求的权限点。
4. 该用户对目标 site 具有场所范围。
5. 对象 ID 和状态转换合法、幂等，并写入审计。

任一门禁失败都返回明确错误，不通过返回空结果、默认 root 或静默成功来掩盖失败。

## 7. 测试门禁

实现至少覆盖：

- `fg-core` 可连接并调用 data 业务方法。
- 非 allow-list 可执行文件连接 data 时被拒绝。
- `meta.caller`、`meta.callerPid` 或 `params.requesterUserId` 伪造不能提升为 root。
- `fg-data` 的 supervisor 来源只能调用生命周期方法。
- supervisor 来源可调用全部管理方法；`fg-core` 来源不能调用 `supervisor.shutdown`、`start` 或 `stop`。
- 秘密主密钥和票据密钥缺失、权限错误、为符号链接或内容相同时，服务必须拒绝启动。
- 使用 `FGA1` 信封无法由票据密钥解开，使用 `FGT1` 信封无法由秘密主密钥解开。
- Agent requester、run owner、site scope 和 report snapshot 不一致时被拒绝。
- 非 root 无 `ops.server.view` 时不能查询运维指标；敏感字段被裁剪。
- 浏览器路由不存在 secret 明文读取路径。
- 日志、HTTP 和 WS 不出现测试 secret。
