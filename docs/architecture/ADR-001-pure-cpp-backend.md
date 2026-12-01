# ADR-001：FactoryGuard 3.0 纯 C++ 后端与总分模块拓扑

- 状态：Accepted for implementation；纯 C++ 七进程短时视频主链已通过，完整产品门禁仍待音频、出口能力和长期稳定性验收
- 日期：2026-11-30
- 决策者：项目负责人
- 影响范围：运行架构、IPC、构建、Agent、测试、部署和后续模块拆分
- 关联契约：`contracts/ipc-v2-draft.md`、`contracts/agent-snapshot-v1.md`、`contracts/http-api-v2-draft.md`

## 1. 决策摘要

FactoryGuard 智守 3.0 的产品运行时迁移到纯 C++：

```text
factoryguard-supervisor
├── fg-core
├── fg-data
├── fg-device
├── fg-media
├── fg-ops
└── fg-egress
```

- `factoryguard-supervisor` 只负责进程生命周期、进程组、信号、PID、日志和 socket 回收，不承载业务。
- `fg-core` 是唯一浏览器入口和业务编排中心，负责 HTTP、WebSocket、HLS/证据字节代理、用户会话和 Agent 快照报告流程。
- `fg-data` 是唯一可以打开 SQLite 的模块，持久化权限、险情、审计、证据元数据、Agent 运行和报告。
- `fg-device` 负责摄像头设备面网络：ONVIF、GB/T 28181、RTSP 控制、设备发现和媒体票据。
- `fg-media` 负责 RTSP/RTP、系统 libav、录像、HLS、MP4 和媒体文件所有权。
- `fg-ops` 负责 Linux `/proc` 主机指标、模块健康快照和阈值判断。
- `fg-egress` 负责 LLM、Webhook、SMTP、短信等外部应用层网络，不读取业务数据库或媒体文件。
- Vue 前端继续保留；浏览器只访问 `fg-core`。
- Python 在迁移完成后只作为模拟器、黑盒测试和开发工具，不进入产品运行路径。

这不是“单体 C++ 核心”：业务编排集中在 `fg-core`，但持久化、设备面、媒体面、运维面和外部网络面仍是独立进程、独立 CMake、独立 UDS、独立 `doctor` 和独立重启单元。模块之间不共享源码、内存或编译接口库。

## 2. 当前事实与目标状态

### 2.1 当前迁移实现

仓库已经具备以下 C++ 运行骨架：

```text
factoryguard-supervisor
  └── fg-core / fg-data / fg-device / fg-media / fg-ops / fg-egress
```

因此：

- `fg-core` 已代理 bootstrap/login、频道、设备、HLS、事件、险情、证据、权限、运维、系统、Agent 和 WebSocket 主路由，并有 CTest 与短时黑盒覆盖。
- fg-core、四个业务模块、fg-egress 与 supervisor 已统一使用 typed v2 帧；v1 编解码只在显式兼容测试中保留。
- `fg-data` 已持久化固定 Agent 报告，并拒绝旧 `agent.tool_*` / `agent.context.*` 请求。
- `python/` 产品栈已删除；Python 只保留模拟器、黑盒测试和开发工具。
- 用户写入、运维/系统聚合、固定快照 Agent、正式七模块 manifest、依赖就绪、正常停止回收和短时视频主链已通过黑盒流程。

### 2.2 当前实施进度

| 阶段 | 状态 | 事实 |
| --- | --- | --- |
| M0 文档与契约冻结 | 已建立 | ADR、IPC v2、HTTP v2、Agent Snapshot 契约已建立；按实现进度逐项标记 `IMPLEMENTED / PARTIAL / TARGET`。 |
| M1 HTTP/WS 与服务边界 | 短时主链通过 | `fg-core-selftest` 覆盖 health、SPA 路径安全、Keep-Alive、Range/HEAD、分块流和 WebSocket；七进程流程已验证 HLS/视频 MP4 和权限化 WS。HLS 音频、慢客户端与长期稳定性未验证。 |
| M2 supervisor / fg-egress | 生命周期短时通过；出口部分完成 | 正式七模块 manifest、依赖就绪、停止顺序和正常资源回收已通过黑盒流程；异常故障注入待补。Webhook allow-list 已验证，LLM/SMTP/短信和 Provider 管理路由仍未实现。 |
| M3 四模块协议 | 已实现 | fg-core 与四个业务模块统一使用 typed v2；fg-media 使用 transfer UUID、BINARY_CHUNK 和 BINARY_END。 |
| M4-M7 业务迁移与收口 | 短时视频主链完成 | login、频道、媒体、险情、证据、事件、用户写权限、运维/系统、C++ Agent、权限化 WS 和停止回收均已通过短时黑盒流程；音频、真实设备、异常恢复和长期稳定性仍待验证。 |

因此当前仓库已经完成“纯 C++ 七进程短时视频主链”验收，但尚未满足完整产品完成门禁：HLS 音频、fg-egress LLM/SMTP/短信、异常故障注入、真实摄像头和两小时稳定性仍未验证。任何文档、doctor 或验收报告都必须引用实现状态文档，不得把短时主链写成完整产品验收通过。

### 2.3 v2 完成条件

只有同时满足以下条件，才可把仓库状态改为“纯 C++ 产品运行时”：

1. `factoryguard-supervisor`、`fg-core`、`fg-egress` 均有独立 CMake、进程入口、`doctor` 和 CTest。
2. 浏览器 HTTP/WebSocket、HLS 代理、MP4 下载全部由 `fg-core` 提供。
3. LLM、Webhook、SMTP、短信全部由 `fg-egress` 提供。
4. Python 不在启动脚本、测试包或正式进程树中。
5. 完整主链通过 v2 黑盒验收，包括 HLS 视频和音频、事件、险情、MP4、权限、WebSocket、Agent 快照和停止回收。
6. 停止后无遗留 PID、进程组、socket、端口和临时 PID 文件。

## 3. 模块边界

| 进程 | 唯一职责 | 明确禁止 | 持久状态 |
| --- | --- | --- | --- |
| `factoryguard-supervisor` | 启动顺序、进程组、信号、等待、PID、日志和 socket 回收 | 业务 API、SQLite、媒体读写、LLM/Webhook/SMTP/短信 | PID/运行状态文件，不保存业务状态 |
| `fg-core` | 浏览器 HTTP/WS、HLS/证据字节代理、会话、业务编排、Agent 快照和报告生成 | 打开 SQLite、读取媒体/证据文件、接摄像头协议、直接调用 FFmpeg CLI | 会话和短时缓存，可重建 |
| `fg-data` | 唯一 SQLite、权限、险情、审计、证据索引、Agent 持久化和密钥密文 | 读取媒体文件、接入设备协议、发起外部网络请求 | `factoryguard.db`、`agent_scheduler.db` |
| `fg-device` | ONVIF、GB/T 28181、RTSP 控制、发现、事件候选和媒体票据 | SQLite、媒体文件写入、浏览器 API | 设备会话和发现缓存，可重建 |
| `fg-media` | RTSP/RTP、系统 libav、录像、HLS、MP4 和媒体文件 | SQLite、浏览器 API、任意外部 HTTP | 录像、HLS、证据文件和媒体索引缓存 |
| `fg-ops` | `/proc` 主机指标、模块健康、阈值和当前快照 | SQLite、媒体文件、业务写操作 | 内存快照和短时历史 |
| `fg-egress` | LLM、Webhook、SMTP、短信和 URL allow-list | SQLite、媒体文件、设备协议、浏览器 API | 仅请求级状态 |

### 3.1 `fg-core` 的边界

`fg-core` 允许包含：

- HTTP/1.1、HTTPS、WebSocket 和静态资源交付。
- 登录会话、CSRF、权限展示所需的授权上下文缓存。
- 跨模块业务编排和幂等键生成。
- HLS/MP4 字节转发和背压控制。
- 固定快照构建、提示词渲染、模型输出校验和规则降级。

`fg-core` 不允许包含：

- SQLite 客户端或 SQL。
- 媒体文件路径拼接、媒体文件打开或本地证据读取。
- RTSP/RTP/SIP/ONVIF 协议实现。
- 直接发送 LLM、Webhook、SMTP 或短信请求。
- 任何共享 C++ 接口库。

`fg-core` 是一个业务进程，但不是新的 `fg-integration`。它不编译、不链接也不加载其他模块的实现；只通过 v2 UDS 契约调用。

### 3.2 模块不直接互连

v2 业务 IPC 采用星型拓扑：

```text
           factoryguard-supervisor
                │ 仅生命周期控制
                ▼
浏览器 ◀── HTTPS/WSS ── fg-core ── UDS ── fg-data
                         │               fg-device
                         │               fg-media
                         │               fg-ops
                         │               fg-egress
                         │
                         └── 不直接访问 SQLite/媒体文件/摄像头协议
```

- 业务模块之间不建立 socket、不直接调用、不共享内存。
- `fg-egress` 只接收 `fg-core` 的外部网络请求，不反向查询其他模块。
- `fg-media` 只向 `fg-core` 返回媒体字节，不把文件路径交给 `fg-core`。
- `fg-device` 只向 `fg-core` 返回设备事实和加密票据。
- `fg-data` 只响应 `fg-core` 的高层命令，不接受任意 SQL。
- supervisor 的 socket 是管理面，不属于业务数据面；它只接受 `fg-core` 或本机 root CLI 的生命周期命令。

## 4. 进程、启动和停止

### 4.1 启动顺序

```text
1. factoryguard-supervisor
2. fg-data
3. fg-ops
4. fg-device
5. fg-media
6. fg-egress
7. fg-core
```

supervisor 在每个模块启动后通过 UDS `doctor.get` 等待 `READY` 或 `DEGRADED`；超过超时则记录失败并保持现场，不把失败进程误报为成功。

### 4.2 停止硬约束

每个进程的停止必须按以下顺序执行，不能使用 `pkill -f` 作为产品停机手段：

1. 通过 UDS 发送 `shutdown`，进入 drain。
2. 等待正常退出，超时后进入下一步。
3. 向该进程所在进程组发送 `SIGTERM`。
4. 再次等待。
5. 仍未退出时发送 `SIGKILL`。
6. 确认 PID 和进程组消失。
7. 删除对应 socket 和 PID 文件。
8. 任一步失败，supervisor 返回非零并保留可诊断日志，不打印虚假成功。

所有子进程必须使用独立进程组。supervisor 失败或被终止时，不得留下孤儿模块；实现阶段必须通过 `PR_SET_PDEATHSIG`、进程组和 PID 复核组合验证。

### 4.3 重启策略

- 默认不自动无限拉起，避免掩盖崩溃和权限问题。
- 每个模块可被 supervisor 独立重启。
- `fg-core` 重启后通过反向连接外的固定客户端重新握手全部模块。
- 首版不提供热更新；替换二进制必须停止、替换、重新启动并重新执行 doctor。

## 5. IPC 与媒体字节

v2 使用 Linux Unix Domain Socket：

- 运行目录权限 `0700`。
- socket 权限 `0600`。
- 控制帧为 8 字节 typed v2 头（类型、flags、reserved、4 字节小端长度）+ UTF-8 JSON，最大 1 MiB。
- 媒体字节使用 16 字节 transfer UUID + `BINARY_CHUNK`，以 `BINARY_END` 标记完整传输，不嵌入 JSON，不返回本地文件路径。
- 每次连接检查 `SO_PEERCRED` 的 UID/GID。
- 所有请求带 `traceId`、`schemaVersion`，需要幂等的方法带 `idempotencyKey`。
- `doctor.get` 字段与 v1 保持同类语义，但运行模块集合扩展为 v2。

详细消息、方法和媒体流约束见 `contracts/ipc-v2-draft.md`。

## 6. HTTP、WebSocket 与依赖选择

### 6.1 选型结论

v2 首选 Ubuntu 系统 Qt 6 组合：

| 能力 | 目标实现 | 当前环境 |
| --- | --- | --- |
| JSON、容器、事件循环 | Qt Core | 6.10.2 已安装 |
| HTTP/TLS 客户端 | Qt Network | 6.10.2 已安装 |
| HTTP/HTTPS 服务端 | Qt HttpServer | 系统包 Qt 6.10.2 已安装；M1 `fg-core-selftest` 已通过 |
| WebSocket | Qt WebSockets | 系统包 Qt 6.10.2 已安装；M1 hello/ping/pong 已通过 |
| 加密 | OpenSSL | 3.5.5 已安装 |
| 媒体 | Ubuntu system libav | 8.0.1 已安装 |
| 数据库 | SQLite amalgamation | 3.54.1 仓库内固定版本 |

不选 `libcurl` 作为首版依赖：Qt Network 已能覆盖 LLM、Webhook 和短信 HTTP 客户端。SMTP 由 `fg-egress` 使用 Qt TLS socket 实现受控客户端。

### 6.2 原型门禁

在删除 Python 主链前，必须先做一个独立的最小原型并记录结果，验证：

1. HTTP/1.1 keep-alive、静态资源、SPA fallback。
2. HLS playlist 和 segment 流式响应，不一次性读入大段视频。
3. MP4 Range 请求和下载背压。
4. WebSocket 握手、鉴权、心跳和断线关闭。
5. 并发连接、慢客户端和客户端取消不会阻塞 `fg-core` 事件循环。
6. Qt HttpServer/WebSockets 的系统包来源、许可证和 CMake 发现方式。

若 Qt HttpServer 不满足 HLS 流式、背压或 WebSocket 需求，必须先提交 ADR 变更，再选择替代方案。不得静默引入新的重量级依赖，也不得退回 Python 网络层。

## 7. Agent：固定快照 + 固定提示词

Agent 不是自主工具型 Agent。v2 首版不创建独立 Agent 进程，也不设计 tool call：

```text
业务状态
  -> fg-core 一次性构建 AgentSnapshot
  -> PromptRenderer 渲染固定提示词
  -> fg-egress 调用 LLM
  -> ReportValidator 校验 JSON、引用和敏感信息
  -> fg-data 保存 Agent 运行和报告
  -> fg-core 通过 WebSocket 通知前端
```

硬边界：

- LLM 不能追加查询、选择数据源、扩大场所范围或指定用户身份。
- 不提供 `tool_schema`、`tool_query`、`agent.context.install` 或 tool-call loop。
- 快照由 `fg-core` 在调用 LLM 前一次性固定；模型只能分析快照中的事实。
- 报告引用只能使用快照内的 `fact_id`。
- LLM 失败、超时、输出不合规或 provider 未配置时，`fg-core` 使用确定性规则报告。
- Agent 只能写自身任务、置顶、优先级、运行状态和报告；`fg-data` 负责 Schema、状态机、范围和幂等校验。
- 不存在业务动作单、确认后执行、设备控制或自动处置路径。

详细结构见 `contracts/agent-snapshot-v1.md`。

## 8. 安全边界

- 全系统只有一个应用 root；非 root 账号由 root 逐用户、逐条授权，无角色模板。
- `ops.server.view` 不参与预览授权；预览使用 `media.preview.view` 加场所范围。
- 证据下载使用 `evidence.view + evidence.export`。
- 密码哈希和密钥密文只在 `fg-data` 内处理；`fg-core` 不持久化明文密钥。
- `fg-egress` 只接受结构化、受 allow-list 限制的目标；不接受任意 URL 代理。
- 日志、WebSocket、HTTP 响应和 IPC 错误中不出现密码、令牌、设备凭据、完整媒体路径或明文密钥。
- 前端不直接访问 UDS、SQLite、媒体目录或摄像头地址。
- 同 UID 进程之间不是强沙箱；v2 通过专用服务账号、`0700` 目录、`0600` socket 和 `SO_PEERCRED` 降低越权风险，正式部署仍需 OS 账户和文件权限加固。

## 9. 编译器和第三方策略

当前 Ubuntu 26.04.1 验证环境：

- GCC/G++ 15.2.0，Ubuntu 原生，不交叉编译。
- CMake 4.2.3，Ninja 1.13.2，pkg-config 2.5.1。
- C++20。
- Qt 6.10.2 Core/Network 已安装。
- OpenSSL 3.5.5 已安装。
- 系统 libav/FFmpeg 8.0.1 已安装，`fg-media` 使用 `pkg-config` 直接链接系统 shared libav。
- SQLite 3.54.1 amalgamation 已固定在仓库，只有 `fg-data` 编译并打开。
- Qt HttpServer 6.10.2 和 Qt WebSockets 6.10.2 已通过 Ubuntu 官方包安装；CTest 和七进程短时流程均已实际通过，慢客户端、背压和长期稳定性仍未验证。

构建约束：

- 每个模块独立 `CMakeLists.txt`，单独 `cmake -S cpp/<module> -B cpp/<module>/build`。
- 不提交私有 Qt/libav 二进制目录。
- 不建立共享编译接口库；协议只共享文档和契约测试。
- 第三方名称、版本、来源、许可证和 SHA-256 记录在 `THIRD_PARTY_NOTICES.md`。

## 10. 迁移阶段

| 阶段 | 目标 | 不满足时的处理 |
| --- | --- | --- |
| M0 | 冻结 v2 ADR、IPC、HTTP、Agent 快照和验收边界 | 不开始删除 Python |
| M1 | 安装并验证 Qt HttpServer/WebSockets；完成 HTTP/Range/WS/分块流原型 | HTTP/WS 和短时媒体主链已通过；音频与长期稳定性仍属后续验证 |
| M2 | 建立 supervisor、fg-core、fg-egress 独立骨架和 doctor | 不接入业务 |
| M3 | 将 fg-data/fg-ops/fg-device/fg-media 适配 v2 星型 IPC | 保留 v1 契约，不破坏现状 |
| M4 | `fg-core` 完成登录、频道、HLS、险情、证据、权限、运维、WS | 逐路由迁移，保持前端可用 |
| M5 | 移除 Agent tool-call，改为固定快照和规则降级 | 旧 tool 方法只能留在 v1 兼容层 |
| M6 | 纯 C++ 全流程黑盒测试和停止回收验证 | 不宣称 v2 完成 |
| M7 | 删除 Python 产品运行时，Python 只保留模拟器/黑盒测试 | 完成 M6 后才允许 |

## 11. 验收边界

### 11.1 必须实际执行

- 7 个 v2 进程独立构建、独立 CTest、独立 doctor。
- `fg-core` HTTP/WS/HLS/Range selftest 和七进程短时完整视频主链。
- 4 路模拟 RTSP、HLS 视频和音频、事件到险情、MP4 证据、下载和 SHA-256。
- 权限、场所范围、WebSocket、Agent 快照、规则降级、停止回收。
- `git diff --check`、`bash -n scripts/verify_linux.sh`、`./scripts/verify_linux.sh`、`stability_test.py --help`。
- Python 只作为测试工具的 ruff/mypy/pytest，Vue 生产构建。

### 11.2 本阶段不执行

- 两小时稳定性压测。
- 真实摄像头厂商兼容矩阵。
- 正式 Linux 安装包、systemd 服务化和自动升级。

## 12. 风险与取舍

| 风险 | 影响 | 控制 |
| --- | --- | --- |
| Qt HttpServer 慢客户端和异常取消尚未验证 | 长时间播放或网络抖动下可能出现阻塞/资源累积 | 短时 HLS/MP4 主链已通过；后续必须做真实媒体 Range、取消、慢客户端和故障注入 |
| `fg-core` 职责过大 | 变成单体核心 | 只保留编排和代理；数据、媒体、设备、出口分离；按契约测试 |
| 7 个进程增加运维复杂度 | 启动和停止更复杂 | supervisor 统一生命周期；独立 doctor；无共享库 |
| 固定快照信息不足 | Agent 报告质量受限 | 明确信息缺口；规则降级；不赋予 LLM 查询能力 |
| libav 音频路径缺陷 | HLS 音频不可用 | 列为当前 P1；v2 媒体验收必须覆盖 AAC |
| 异常进程停止不可靠 | 孤儿进程和 socket 残留 | 正常短时回收已验证；继续执行 shutdown → TERM → KILL → PID 复核并补故障注入 |
| Ubuntu 包许可和发行组合 | 合规风险 | 记录来源/版本/许可证；发行前复核 |

## 13. 结论

采用“总分结构”的纯 C++ 后端：`factoryguard-supervisor` 管生命周期，`fg-core` 管浏览器入口和业务编排，其余五个模块按数据、设备、媒体、运维和外部网络边界独立运行。这样模块数量增加，但依赖方向保持单向星型，SQLite、媒体文件和设备协议仍各自独占，Agent 退化为固定快照驱动的报告生成器。

当前仓库已经具备七个独立 C++ 工程和 typed v2 主链骨架；旧 Python Gateway/launcher 只作为历史追溯材料，不属于产品运行路径。在正式七模块生命周期、固定快照 Agent/system 路由、权限化 WebSocket 和 M6 短时全流程全部通过前，不得宣称纯 C++ 产品运行时已经完成。
