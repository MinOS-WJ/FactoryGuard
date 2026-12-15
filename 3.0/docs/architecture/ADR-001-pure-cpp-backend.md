# ADR-001：FactoryGuard 智守 3.0 纯 C++ 后端与总分模块拓扑

- 状态：Accepted for implementation
- 日期：2026-11-30
- 最后修订：2026-12-01
- 决策者：项目负责人
- 影响范围：运行架构、IPC、构建、Agent、测试和部署
- 当前实现状态：以 [`FactoryGuard_智守3.0_纯C++实现状态.md`](FactoryGuard_智守3.0_纯C++实现状态.md) 为唯一事实来源

## 1. 背景

FactoryGuard 3.0 需要同时处理浏览器 HTTP/WebSocket、设备协议、实时媒体、SQLite、主机指标和外部应用层网络。旧 Python 产品栈已被移除，但媒体、数据库、设备和应用网络仍然具有不同的故障模式、依赖和权限边界。

备选方向包括：

1. Python Gateway 加 C++ 媒体/数据辅助进程。
2. 单个 C++ 单体进程承载全部网络、业务和 IO。
3. 一个 C++ supervisor 加多个独立业务进程，保持星型 IPC。
4. 继续扩大模块数量，为每个业务对象建立独立进程。

本 ADR 选择第 3 种：保留“总分结构”，避免 Python 产品运行时，也避免形成一个无法独立重启的集中式 C++ 核心。

## 2. 决策

产品运行时由七个独立 C++ 进程组成：

```text
factoryguard-supervisor
├── fg-core
├── fg-data
├── fg-device
├── fg-media
├── fg-ops
└── fg-egress
```

- `factoryguard-supervisor` 只负责生命周期、进程组、信号、PID、日志和 socket 回收，不承载业务。
- `fg-core` 是唯一浏览器入口和业务编排中心，负责 HTTP、WebSocket、HLS/证据字节代理、用户会话和固定快照 Agent 流程。
- `fg-data` 是唯一可以打开 SQLite 的模块，持久化权限、险情、审计、证据元数据、Agent 运行和报告。
- `fg-device` 负责摄像头设备面网络：ONVIF、GB/T 28181、RTSP 控制、设备发现和媒体票据。
- `fg-media` 负责 RTSP/RTP、系统 libav、录像、HLS、MP4 和媒体文件所有权。
- `fg-ops` 负责 Linux `/proc` 主机指标、模块健康快照和阈值判断。
- `fg-egress` 负责 LLM、Webhook、SMTP、短信等外部应用层网络，不读取业务数据库或媒体文件。
- Vue 前端继续保留；浏览器只访问 `fg-core`。
- Python 只作为模拟器、黑盒测试和开发工具，不进入产品启动链、进程树或网络路径。

## 3. 模块职责与禁止项

| 进程 | 唯一职责 | 明确禁止 |
| --- | --- | --- |
| `factoryguard-supervisor` | 生命周期、进程组、信号、PID、日志、socket 回收 | 业务 API、SQLite、媒体、设备协议、LLM |
| `fg-core` | 浏览器 HTTP/WS、HLS/证据字节代理、会话、业务编排、Agent 快照 | SQLite、媒体文件、FFmpeg CLI、摄像头协议、外部应用网络 |
| `fg-data` | SQLite、权限、险情、审计、证据索引、Agent 持久化、密钥密文 | 媒体文件、设备协议、外部网络 |
| `fg-device` | ONVIF、GB/T 28181、RTSP 控制、发现、媒体票据 | SQLite、媒体文件、浏览器 API |
| `fg-media` | RTSP/RTP、系统 libav、录像、HLS、MP4、媒体文件 | SQLite、浏览器 API、任意外部 HTTP |
| `fg-ops` | `/proc` 指标、模块健康、阈值判断 | SQLite、媒体文件、业务写 |
| `fg-egress` | LLM、Webhook、SMTP、短信、URL allow-list | SQLite、媒体文件、设备协议、浏览器 API |

## 4. 不可突破的约束

1. 业务模块只通过受权限保护的 Linux Unix Domain Socket 与 `fg-core` 通信，形成星型拓扑。
2. supervisor 不代理业务请求；业务模块之间不直接连接。
3. 不建立 `fg-integration`、集中式 C++ 核心、共享编译接口库、共享内存或模块间直接函数调用。
4. 每个模块拥有独立进程、独立 CMake 工程、独立 `doctor` 和独立重启能力。
5. 只有 `fg-data` 编译并打开 SQLite。
6. 只有 `fg-media` 读取媒体/证据文件，并通过 `pkg-config` 直接链接 Ubuntu 系统 shared libav；FFmpeg CLI 不是产品主路径。
7. 只有 `fg-device` 接摄像头协议和设备凭据。
8. 只有 `fg-egress` 发起 LLM、Webhook、SMTP 和短信出站请求，所有目标受 allow-list 限制。
9. 浏览器只访问 `fg-core`；前端不访问 UDS、SQLite、媒体目录或摄像头地址。
10. 首版不提供模块热更新。
11. Agent 只读业务数据，只能写自身任务、置顶、优先级、运行状态和报告；不存在 tool-call、自主查询、业务动作单或自动处置路径。
12. 系统只有一个应用 root；其他账号由 root 逐用户、逐项授权，无角色模板。
13. `ops.server.view` 不参与预览授权；预览使用 `media.preview.view` 加场所范围。
14. 证据下载使用 `evidence.view + evidence.export`。
15. 产品只支持 Ubuntu/Linux；不保留 Windows 运行时、PowerShell 主链、Windows DLL、Named Pipe、Job Object 或 Windows 安装包。

## 5. 为什么不是更多模块

按业务对象继续拆成 Agent、事件、险情、录像等独立进程，会增加以下成本：

- UDS 链路、超时、重试、幂等和审计组合爆炸。
- supervisor 启动/停止顺序和故障恢复更复杂。
- 同一业务事务跨更多进程，难以保持一致性和可观测性。
- 小团队维护成本高于隔离收益。

因此模块按**资源所有权和故障边界**划分，而不是按页面或数据表划分。只有在出现新的独占资源、明确的安全域或独立扩展需求时，才通过新 ADR 增加模块。

## 6. 被拒绝的方案

### 6.1 保留 Python Gateway

拒绝原因：应用层网络、会话、编排和 Python/C++ IPC 继续形成双运行时，部署、依赖和故障定位复杂，且与“主体纯 C++ 化”的目标冲突。

### 6.2 单个 C++ 单体

拒绝原因：SQLite、libav、设备协议和外部网络共享同一故障域；任一依赖阻塞或崩溃都会影响全部业务，也无法实现独立重启。

### 6.3 每个业务对象一个进程

拒绝原因：超过当前团队和验收能力，跨进程事务和生命周期复杂度显著增加，不能改善首版主链可靠性。

## 7. 后果

正面后果：

- 产品运行时不依赖 Python。
- SQLite、媒体文件、设备协议和外部网络各自独占。
- 模块可独立构建、测试、诊断和重启。
- 浏览器入口和业务编排集中在一个可审计的 C++ 进程。

代价：

- 七个进程的启动、停止和健康门禁更复杂。
- 需要严格维护 v2 IPC 契约、来源校验和二进制流背压。
- 需要系统 Qt、OpenSSL 和 libav 动态库，二进制测试包不是自包含发行包。

上述代价通过 supervisor、独立 doctor、契约测试、黑盒全流程和二进制预检控制，不能通过回退 Python 或合并成单体来规避。

## 8. 相关文档

- 文档导航：[`README.md`](README.md)
- 当前实现状态：[`FactoryGuard_智守3.0_纯C++实现状态.md`](FactoryGuard_智守3.0_纯C++实现状态.md)
- 安全边界：[`FactoryGuard_智守3.0_可信模块身份与秘密边界.md`](FactoryGuard_智守3.0_可信模块身份与秘密边界.md)
- 业务与数据流：[`FactoryGuard_智守3.0_数据流与业务设计.md`](FactoryGuard_智守3.0_数据流与业务设计.md)
- Ubuntu 部署：[`FactoryGuard_智守3.0_Ubuntu部署设计.md`](FactoryGuard_智守3.0_Ubuntu部署设计.md)
- 实施计划：[`FactoryGuard_智守3.0开发目标与实施计划.md`](FactoryGuard_智守3.0开发目标与实施计划.md)
- IPC 契约：`contracts/ipc-v2-draft.md`
- HTTP/WS 契约：`contracts/http-api-v2-draft.md`
- Agent 快照契约：`contracts/agent-snapshot-v1.md`
