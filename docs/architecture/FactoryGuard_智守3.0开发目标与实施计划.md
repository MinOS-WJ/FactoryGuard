# FactoryGuard 智守 3.0 开发目标与实施计划

> 文档版本：V4.2
> 修订日期：2026-12-01
> 修订说明：冻结纯 C++ 总分拓扑；记录七进程短时视频主链已通过，并把音频、异常恢复、出口能力和长期稳定性保留为未完成门禁。
> 产品形态：Ubuntu Linux、Vue 前端、纯 C++ 后端进程组
> 文档状态：纯 C++ 七进程短时视频主链已通过；HLS AAC 音频、出口能力、异常恢复和长期稳定性仍未完成

## 1. 项目定位

FactoryGuard 智守 3.0 是面向 Ubuntu x64 的 NVR、险情处置和安全态势平台，支持 GB/T 28181、ONVIF、RTSP 和通用事件接入。

三条主链：

- 媒体：4 路模拟 RTSP、实时 HLS、录像、MP4 证据。
- 事务：事件、险情、处置、复核、权限和审计。
- Agent：固定状态快照、固定提示词、固定 JSON 报告和规则降级。

当前唯一实机基线是 Ubuntu 26.04.1 LTS x64。真实摄像头兼容性、两小时稳定性、正式安装包和 systemd 服务化不属于本阶段完成项。

## 2. 当前事实与目标状态

### 2.1 当前实现

```text
factoryguard-supervisor
  └── fg-core / fg-data / fg-device / fg-media / fg-ops / fg-egress
```

- 七个独立 C++ 工程构成唯一产品后端；`fg-core` 代理登录、频道、设备、HLS、事件/险情和证据主链。
- 七个产品进程统一使用 8 字节 typed v2 帧；v1 仅保留为显式兼容测试。
- `fg-core` 已接入用户写权限、场所范围、运维查询/告警确认/模块重启、七模块聚合 health、system integrity/backup、固定快照 Agent 和权限化 WebSocket；正式七模块 manifest、依赖就绪和正常停止回收已通过短时黑盒流程。
- HLS AAC 音频、`fg-egress` 的 LLM/SMTP/短信、Provider 管理路由、异常故障注入、真实摄像头和两小时稳定性仍未完成。
- Python 只保留模拟器、黑盒测试和开发工具，不属于产品启动链、进程树或网络路径。
- 当前状态、已验证项和未完成项以 `FactoryGuard_智守3.0_纯C++实现状态.md` 为单一事实来源。

### 2.2 目标拓扑

```text
factoryguard-supervisor
├── fg-core
├── fg-data
├── fg-device
├── fg-media
├── fg-ops
└── fg-egress
```

v2 完成条件：

1. 7 个 C++ 进程均有独立 CMake、入口、doctor、CTest 和独立重启。
2. 浏览器 HTTP/WebSocket、HLS/证据字节代理全部由 `fg-core` 提供。
3. LLM、Webhook、SMTP、短信全部由 `fg-egress` 提供，目标受 allow-list 限制。
4. Python 不在正式启动脚本、测试包产品进程树或产品网络路径中。
5. HLS 视频和音频、事件、险情、MP4、权限、WebSocket、Agent 快照和停止回收全部黑盒通过。
6. 停止后没有遗留 PID、进程组、socket、端口和临时 PID 文件。

## 3. 不可突破的架构决策

1. 产品运行时使用纯 C++。
2. 保持总分结构：supervisor 管生命周期，fg-core 管入口和编排，业务模块独立。
3. 业务模块只与 fg-core 通过 UDS 星型通信；supervisor 不代理业务。
4. 不新增 fg-integration、集中式 C++ 核心、共享编译接口库或模块间直接调用。
5. 只有 fg-data 打开 SQLite。
6. 只有 fg-media 读取媒体/证据文件并直接链接 Ubuntu 系统 libav。
7. 只有 fg-device 接摄像头协议和设备凭据。
8. 只有 fg-egress 发起 LLM、Webhook、SMTP 和短信出站。
9. fg-core 不打开 SQLite、不读取媒体/证据文件、不调用 FFmpeg CLI、不直连摄像头协议。
10. 实时预览使用 HLS；FFmpeg CLI 只作为模拟器和排障工具。
11. Agent 是一次性固定快照报告，不设计 tool-call、自主查询、数据源选择或自动处置。
12. 系统只有一个应用 root；非 root 账号逐用户、逐项授权，无角色模板。
13. `ops.server.view` 不参与预览授权；预览使用 `media.preview.view` + 场所范围。
14. 证据下载使用 `evidence.view + evidence.export`。
15. 不保留 Windows 运行时、PowerShell 主链、Windows DLL、Named Pipe、Job Object 或 Windows 安装包。

## 4. 模块职责

| 进程 | 唯一职责 | 明确禁止 |
| --- | --- | --- |
| `factoryguard-supervisor` | 生命周期、进程组、信号、PID、日志、socket 回收 | 业务 API、SQLite、媒体、设备协议、LLM |
| `fg-core` | 浏览器 HTTP/WS、HLS/证据字节代理、会话、编排、Agent 快照 | SQLite、媒体文件、FFmpeg CLI、摄像头协议、外部应用网络 |
| `fg-data` | SQLite、权限、险情、审计、证据索引、Agent 持久化、密钥密文 | 媒体文件、设备协议、外部网络 |
| `fg-device` | ONVIF、GB/T 28181、RTSP 控制、发现、媒体票据 | SQLite、媒体文件、浏览器 API |
| `fg-media` | RTSP/RTP、libav、录像、HLS、MP4、媒体文件 | SQLite、浏览器 API、任意外部 HTTP |
| `fg-ops` | `/proc` 指标、模块健康、阈值判断 | SQLite、媒体文件、业务写 |
| `fg-egress` | LLM、Webhook、SMTP、短信、URL allow-list | SQLite、媒体文件、设备协议、浏览器 API |

### 4.1 fg-core 边界

允许：

- HTTP/1.1、HTTPS、WebSocket、静态资源。
- 登录会话、CSRF、权限展示缓存。
- 跨模块业务编排和幂等键。
- HLS/MP4 Range 字节转发和背压。
- 固定 AgentSnapshot、PromptRenderer、ReportValidator、规则降级。

禁止：

- SQLite 客户端、SQL、数据库文件。
- 媒体/证据路径拼接、文件打开、目录遍历。
- FFmpeg CLI、摄像头协议。
- 任意 LLM/Webhook/SMTP/短信目标。
- Agent tool schema、tool query 或自主循环。

### 4.2 Agent 固定流水线

```text
SnapshotBuilder
  -> AgentSnapshot
  -> PromptRenderer
  -> fg-egress LLM
  -> ReportValidator
  -> fg-data report_create
  -> fg-core WebSocket notify
```

约束：

- 快照由 fg-core 一次性构建，包含用户、场所、权限、时间窗和事实集。
- LLM 不能追加查询、选择数据源、扩大范围或指定用户身份。
- 输出固定 JSON；citations 只能引用本次快照中的 `factId`。
- LLM 未配置、超时、非法 JSON、越权 citation 或敏感信息时使用规则报告。
- 首版不单独创建 Agent 进程。
- 删除 `agent.tool_schema`、`agent.tool_query`、`agent.context.install/revoke`。

## 5. 外部接口

- 浏览器只访问 fg-core。
- v2 HTTP/WS 契约：`contracts/http-api-v2-draft.md`。
- v2 IPC 契约：`contracts/ipc-v2-draft.md`。
- Agent 快照契约：`contracts/agent-snapshot-v1.md`。
- v1 契约继续作为当前实现事实保留。
- v2 契约在实现和 E2E 验收前保持 `TARGET / NOT IMPLEMENTED`。

## 6. 编译器与第三方方案

当前 Ubuntu 26.04.1 环境：

- GCC/G++ 15.2.0，Ubuntu 原生系统编译器，不使用 MinGW/MSVC。
- CMake 4.2.3、Ninja 1.13.2、pkg-config 2.5.1。
- Qt 6.10.2 Core/Network，通过 `find_package`。
- OpenSSL 3.5.5，通过 `find_package`。
- 系统 libav/FFmpeg 8.0.1，通过 `pkg-config`。
- SQLite 3.54.1 amalgamation 固定在仓库，只由 fg-data 编译。
- C++20。

v2 HTTP/WS 候选：

- `qt6-httpserver-dev` `6.10.2-4build1`。
- `qt6-websockets-dev` `6.10.2-1`。

当前环境已安装 Qt 6.10.2 HttpServer/WebSockets，M1 原型已用内部夹具验证 health、SPA 路径安全、Keep-Alive、Range/HEAD、分块流和 WebSocket hello/ping/pong。该结果不替代真实 HLS/MP4 验收。若后续主链无法满足流式、背压和取消要求，先修改 ADR，再选择已记录来源和许可证的替代方案。

第三方规则：

- 每个依赖记录名称、版本、来源、许可证和需要时的 SHA-256。
- 不提交私有二进制包、Windows DLL、import library 或 FFmpeg 解压目录。
- 正式发行前复核 GPL/LGPL 组合和对应源码获取方式。
- 优先使用 Ubuntu 系统包和仓库内已固定的 SQLite amalgamation，不引入新的重量级依赖。

## 7. 构建与运行规则

统一构建目录为 `cpp/<module>/build`，当前七个 C++ 工程均按同一规则配置、构建和测试：

```bash
cd /home/fgdev/workspace/FactoryGuard
for m in factoryguard-supervisor fg-core fg-data fg-ops fg-device fg-media fg-egress; do
  cmake -S "cpp/$m" -B "cpp/$m/build" -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build "cpp/$m/build"
  ctest --test-dir "cpp/$m/build" --output-on-failure
done
```

运行目录：

```text
<FG_RUN_DIR>
  factoryguard-supervisor.sock
  factoryguard-data.sock
  factoryguard-device.sock
  factoryguard-media.sock
  factoryguard-ops.sock
  factoryguard-egress.sock
```

`FG_RUN_DIR` 解析顺序：显式环境变量、`$XDG_RUNTIME_DIR/factoryguard`、`/tmp/factoryguard-$UID`。目录 `0700`，socket `0600`。

## 8. 数据与安全

- 只有 fg-data 打开 SQLite。
- Provider、Webhook、SMTP、短信秘密使用 AES-256-GCM 和 0600 主密钥。
- root 密码 PBKDF2-HMAC-SHA256；初始化密钥只保存摘要。
- 前端、日志、IPC 和错误响应不出现秘密、完整媒体路径或设备凭据。
- 同 UID 进程不是强沙箱；生产部署需要专用服务账号和 OS 文件权限加固。
- 审计记录请求者、动作、对象 ID、结果、trace id，不记录秘密和未授权详情。

## 9. M0-M7 迁移阶段

| 阶段 | 交付 | 门禁 |
| --- | --- | --- |
| M0 | ADR、IPC v2、HTTP v2、Agent 快照、审核和验收边界 | 文档统一为纯 C++ 当前基线，历史 Python 明确隔离 |
| M1 | Qt HTTP/WS 原型 | keep-alive、SPA、HLS 流、Range、背压、慢客户端通过 |
| M2 | supervisor、fg-core、fg-egress 骨架 | 独立构建、doctor、生命周期测试 |
| M3 | fg-data/fg-ops/fg-device/fg-media 完成 v2 星型 IPC | SO_PEERCRED、权限和独立 CTest |
| M4 | fg-core 完成主业务路由 | 前端逐路由迁移，登录/HLS/险情/证据/权限/运维/WS |
| M5 | Agent 固定快照 | 删除 tool-call，validator 和规则降级通过 |
| M6 | 纯 C++ 短时全流程 | 4 路 RTSP、HLS 视频、事件、MP4、权限、WS、Agent 和正常停止回收已通过；HLS AAC 音频另列为未完成门禁 |
| M7 | Python 退出产品运行时 | 正式启动脚本、进程树和网络路径均不含 Python |

不得跳过 M1 或 M6。M1 失败时先改 ADR；M6 的视频短时流程已通过，但在 HLS AAC 音频、出口能力和异常恢复完成前不得宣称完整产品验收通过。

## 10. 本阶段 E2E 范围与执行状态

必须实际执行：

- 启动 supervisor 和全部模块。
- 4 路模拟 RTSP 推流。
- 登录、频道和 HLS 视频；HLS AAC 音频未执行。
- 推送模拟事件，生成险情。
- MP4 证据生成、下载、Range 和 SHA-256。
- 权限、场所范围和越权拒绝。
- WebSocket 连接、心跳和通知。
- Agent 固定快照和无 LLM 规则降级；可选 LLM 成功未执行。
- 停止后 PID、进程组、socket、端口全部回收。

不执行：

- 两小时稳定性压测。
- 真实摄像头厂商兼容矩阵。
- 复杂前端改版。
- 高级 Agent、自动处置或多智能体。
- 正式安装包、systemd 服务化、自动升级。

## 11. 团队责任边界

在当前单 Codex 窗口约束下，以下角色只代表审核分工，不创建额外开发团队：

1. 架构、fg-core、supervisor：浏览器入口、生命周期、业务编排、安全边界。
2. 数据与运维：fg-data、fg-ops、SQLite、权限、审计、指标。
3. 设备与媒体：fg-device、fg-media、libav、HLS、MP4、设备协议。
4. 前端与 E2E：Vue、HTTP/WS、HLS 播放、Range、全流程和停止回收。

## 12. 验收与报告规则

- 已执行、历史通过、失败和未执行必须分栏记录。
- 测试账号和初始化密钥只在运行时生成，不写真实秘密。
- 不以单个 pytest 通过代替整体验收。
- HLS AAC 音频缺失验证必须保留为 P1，直到有可复现的音视频验收证据；正常停止回收已通过，异常故障注入和重复恢复仍按 P1 管理。
- 两小时稳定性测试、真实摄像头兼容性、Ubuntu 22.04/24.04 回归必须标为未执行。
- v2 契约按实现进度逐项标记 `IMPLEMENTED / PARTIAL / TARGET`，任何未通过 CTest、doctor 或黑盒验收的条目不得写成完成。

## 13. 下一步

1. 完成 `fg-egress` 的 LLM、SMTP、短信发送和 `/api/agent/provider*` 产品路由。
2. 补齐 HLS AAC 音频端到端验证，并记录音视频证据。
3. 执行异常崩溃、SIGKILL、磁盘满、UDS 半关闭、慢客户端背压和重复恢复测试。
4. 对当前短时视频主链、正常停止回收和审核意见完成闭环；后续修改重跑受影响门禁。
5. 两小时稳定性、真实摄像头和 Ubuntu 22.04/24.04 回归保持未执行。
6. 人工审核通过后才讨论正式发行。
