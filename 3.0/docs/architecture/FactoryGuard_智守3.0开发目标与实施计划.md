# FactoryGuard 智守 3.0 开发目标与实施计划

> 文档版本：V5.1
> 修订日期：2026-12-03
> 文档职责：目标、里程碑、执行顺序和验收门禁
> 当前状态：不在此文重复，统一见 [`FactoryGuard_智守3.0_纯C++实现状态.md`](FactoryGuard_智守3.0_纯C++实现状态.md)
> 架构决策：见 [`ADR-001-pure-cpp-backend.md`](ADR-001-pure-cpp-backend.md)

## 1. 项目目标

FactoryGuard 智守 3.0 是面向 Ubuntu x64 的 NVR、险情处置和安全态势平台。产品主体使用 C++20，Vue 只作为浏览器控制台，Python 只用于模拟器、黑盒测试和开发工具。

三条主链：

- 媒体：4 路模拟 RTSP、实时 HLS、录像、MP4 证据。
- 事务：事件、险情、处置、复核、权限和审计。
- Agent：固定状态快照、固定提示词、固定 JSON 报告和规则降级。

首版目标是形成可构建、可启动、可停止、可重复验证的 Ubuntu 七进程后端和二进制部署测试包，而不是正式发行版。

## 2. 完成定义

只有以下条件全部满足，才可把纯 C++ 产品运行时标记为完成：

1. 七个 C++ 工程均独立配置、构建、CTest 和 doctor 通过。
2. 正式 supervisor manifest 按依赖顺序启动全部模块，任一必备模块失败时整体失败并回收。
3. 浏览器只访问 `fg-core`；业务模块只通过 UDS 与 `fg-core` 通信。
4. `fg-data` 是唯一 SQLite 打开者；`fg-media` 是唯一媒体/证据文件打开者。
5. 登录、频道、HLS、事件、险情、MP4 证据、权限、WebSocket、Agent 和运维主链通过短时黑盒测试。
6. 停止后 PID、进程组、Unix Domain Socket、监听端口和临时 PID 文件全部回收。
7. 二进制部署测试包可在目标 Ubuntu 环境预检、启动、访问 `/health`、停止并清理运行时资源。
8. 未执行的音频、真实摄像头、异常恢复、出口能力和两小时稳定性明确标记为 `NOT RUN` 或 `PARTIAL`。

## 3. 架构约束

实现必须遵守 ADR 中的总分结构：

- supervisor 管生命周期，`fg-core` 管浏览器入口和业务编排。
- `fg-data`、`fg-device`、`fg-media`、`fg-ops`、`fg-egress` 各自拥有独立进程和资源边界。
- 模块之间不直接调用、不共享源码、不共享内存、不共享编译接口库。
- 不新增 `fg-integration` 或集中式 C++ 核心。
- 不保留 Windows 运行时、PowerShell 主链、Windows DLL、Named Pipe 或 Job Object。
- 不引入第二套 Python 产品网络路径。

业务规则以数据流文档和 contracts 为准；安全门禁以可信模块身份文档为准。

## 4. 实施顺序

### M0：文档与契约收口

交付：

- 架构文档导航和唯一职责说明。
- ADR、IPC v2、HTTP/WS v2、Agent Snapshot 和审核边界。
- 纯 C++ 实现状态基线。

门禁：

- 文档不再把历史 Python 路径写成当前产品路径。
- 目标、现状、未执行项分开记录。
- 构建目录和启动命令一致。

### M1：HTTP/WebSocket 与媒体代理

交付：

- Ubuntu 系统 Qt HttpServer/WebSockets。
- HTTP keep-alive、SPA fallback、HLS 分块流、MP4 HEAD/Range、WebSocket 鉴权和慢客户端处理。
- HLS/证据字节只经 `fg-core` 代理。

门禁：

- `fg-core-selftest` 覆盖协议夹具。
- 真实短时 HLS/MP4 流程有黑盒证据。
- 音频、慢客户端和长期稳定性另行记录，不以夹具代替。

### M2：supervisor 与基础模块

交付：

- supervisor JSON manifest、依赖顺序、进程组、doctor、PID、日志和 socket 清理。
- `fg-data`、`fg-ops`、`fg-device`、`fg-media`、`fg-egress` 独立 CMake 和入口。

门禁：

- 正常启动和停止无孤儿进程、残留 socket 或端口。
- 异常故障注入单独立项，不能用正常停止结果替代。

### M3：v2 星型 IPC

交付：

- 8 字节 typed v2 帧。
- `SO_PEERCRED`、可执行文件 allow-list、用户权限和场所范围双门禁。
- 二进制 `BINARY_CHUNK` / `BINARY_END`、背压、取消和超时。

门禁：

- 伪造 caller/requester 不能提升权限。
- 非 allow-list 来源被拒绝。
- SQLite 和媒体文件没有越界打开。

### M4：业务主链

交付：

- 登录、会话、CSRF、频道、设备、事件、险情、证据、权限、审计、运维、系统状态和 WebSocket。
- 单一 root 和逐用户逐项授权。

门禁：

- 每个写路由校验真实请求者身份。
- 越权、越场所、错误状态转换有负向测试。
- 不引入角色模板或前端隐式权限。

### M5：固定快照 Agent

交付：

- SnapshotBuilder、固定 PromptRenderer、一次 LLM 或规则报告、固定 JSON validator、`fg-data` 持久化和 WebSocket 通知。
- Agent 只读业务数据，只写自身任务、置顶、优先级、运行状态和报告。

门禁：

- 不接受 tool schema、tool-call、自由查询或历史会话。
- LLM 未配置、超时、非法 JSON、越权 citation 和敏感信息均进入规则降级。
- Agent 不存在设备控制、业务动作单或自动处置路径。

### M6：短时全流程

交付：

- 4 路模拟 RTSP、HLS 视频与 AAC、模拟事件、险情、视频 MP4 证据、下载校验、权限、WebSocket、Agent 和正常停止回收。
- Python 模拟器独立运行，不属于产品进程树。

门禁：

- 全流程可重复执行。
- 证据大小、Range、SHA-256 和审计均有输出。
- 停止后资源回收检查通过。

### M7：二进制部署测试包

交付：

- `scripts/package_linux.sh` 组装七个 C++ ELF、Vue 生产构建、启停脚本、预检、smoke、构建信息和依赖清单。
- 最终只保留 `test/artifacts/` 下的一版 tar.gz 和 SHA-256。
- 打包 staging、七模块构建和 Vue 构建中间产物统一在成功后清理。

门禁：

- 包内没有 Python 运行时、数据库、密钥、日志、媒体、证据、FFmpeg CLI、MediaMTX 或构建目录。
- 正式推荐 Ubuntu 26.04 LTS x86_64 的动态依赖预检通过；Ubuntu 24.04 LTS 只作最低源码兼容构建。
- 包内 smoke 完成启动、`/health`、bootstrap status 和停止回收。
- 明确标注这是部署测试包，不作为生产发布包。

### M8：后续可靠性门禁

必须单独立项并通过后才可宣称完整产品验收：

- 真实摄像头 AAC/非 AAC 编码矩阵、浏览器端音频播放、长时音画同步和现场时延。
- 慢客户端背压和取消。
- 数据/媒体模块特定崩溃语义、模块服务端半关闭、二进制传输中断恢复、整机磁盘满/WAL 写满和 supervisor 自身故障；通用子模块连续两次 SIGKILL 后独立重启、fg-core 对端响应帧中途断开、备份目标不可创建/在线备份失败及 HTTP 503 传播均已有 CTest。
- 其他企业 Provider、企业代理、SMTP/短信网关联调、SMTP STARTTLS 过程夹具、AUTH LOGIN/OAuth2、前端邮件操作页和现场投递回执；DeepSeek 官方 `deepseek-flash` 的 `chat_completions` 与 `responses` 已完成真实 smoke。
- 真实 ONVIF/GB/T 28181/RTSP 摄像头兼容矩阵。
- 两小时稳定性测试；30 分钟四路采样已完成，不能替代两小时结论。
- Ubuntu 24.04/26.04 的本轮实际编译门禁；正式发布矩阵不包含其他 Linux 发行版、Ubuntu 22.04 及更早版本、RHEL 系列和非 x86_64 架构。历史 Fedora 43、Arch Linux、openSUSE Tumbleweed、AlmaLinux 10.3 和 Debian 12 结果只作兼容性证据。
- 最终 tar.gz 的升级/回滚、另一台干净主机安装与卸载恢复、故障恢复和动态运行库分发；当前 clean 包已完成本机覆盖安装和重启验证，HTTPS 终止和自动升级仍待完成。

## 5. 验证分层

| 层 | 目的 | 典型命令 |
| --- | --- | --- |
| 单元/契约 | 协议、解析、权限、错误码 | 各模块 `ctest` |
| 静态检查 | Python 测试工具质量 | `ruff`、`mypy` |
| 前端构建 | Vue 可生产构建 | `npm run build` |
| 模块构建 | Ubuntu 24.04/26.04 七工程独立编译；测试另行执行 | `test/scripts/test_cpp_linux_matrix.sh --build-only` |
| 短时全流程 | 模拟源、事件、证据、权限、Agent、回收 | `test/simulators/full_flow_smoke.py` |
| 二进制包 | 无源码构建依赖的启动/停止自检 | `scripts/package_linux.sh --smoke` |

任何单层通过都不能替代其他层。夹具通过不等于真实媒体通过，正常停止不等于异常恢复通过，健康检查不等于完整业务验收。

## 6. 本轮明确不做

- 两小时稳定性压测。
- 真实摄像头厂商兼容矩阵。
- 复杂前端改版。
- 高级 Agent、自主查询、tool-call 或多智能体开发。
- tar.gz 的升级/回滚、跨主机卸载恢复、自动升级和跨发行版便携包；当前 clean 包的本机安装、systemd 启停和可配置监听已完成，历史 `.deb` 结果只作参考。
- 将 Python 重新引入产品网络路径。

## 7. 风险和停止条件

出现以下任一情况时停止扩展功能，先修复门禁：

- 模块直接打开不属于自己的资源。
- 浏览器可绕过 `fg-core` 访问 UDS、数据库、媒体或设备。
- 停止后存在孤儿进程、socket、端口或 PID 文件。
- 文档把 `PARTIAL`、`TARGET` 或 `NOT RUN` 写成通过。
- 部署测试包包含秘密、数据库、媒体、日志、Python 运行时或构建产物。
- 为完成演示而引入未记录的共享库、集中式核心或第二套网络栈。

## 8. 退出条件

本阶段在二进制部署测试包完成可重复预检、启动、health、bootstrap status 和停止回收后停止，等待人工审核。未进入 M8 的项目保持未执行状态，不自动扩大范围。
