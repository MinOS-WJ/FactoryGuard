# FactoryGuard 智守 3.0 开发目标与实施计划

> 文档版本：V3.7
> 修订日期：2026-11-30
> 修订说明：完成 Linux-only 运行时清理；C++ 使用 Ubuntu 原生工具链，Qt/OpenSSL/libav 使用系统包与 pkg-config；删除 Windows 打包和运行时基线。
> 项目周期：2026-11-24 至 2026-12-15
> 产品形态：Ubuntu Linux 上的 Python 业务服务 + 4 个独立 C++ 模块 + Python Agent
> 文档状态：开发实施基线

## 1. 项目定位

FactoryGuard 智守 3.0 是在 2.0 基础上完成的业务与架构全面升级。

系统由三部分组成：

1. **Python 业务层**：由 launcher 手动启动的 Linux 常驻进程，承载全部应用层网络，包括浏览器 HTTP/WebSocket、HLS 代理、LLM HTTP、Webhook、SMTP/短信和模块编排。
2. **独立 C++ 模块层**：负责重但相对确定的设备面与本地 IO，包括摄像头协议、媒体、文件、SQLite 和主机指标；不存在单一后端核心进程。
3. **Python Agent**：独立于业务主流程的窄范围智能分析模块，由业务层调度；通过 Python 网络层调用 LLM，只读取 C++ 模块提供的只读事实，生成安全态势摘要、风险提示和文字建议。

产品定位：

> 支持 GB/T 28181、ONVIF、RTSP 和通用事件接入的 Linux NVR、险情事务平台与自动安全态势系统。摄像头协议首版通过外部独立模拟器完成验收，真实设备兼容性只做补充冒烟。

三条业务主线：

- 媒体录像：实时预览、录像、回放、HLS 预览、MP4 证据片段；
- 事务处置：事件、险情、任务、复核、审计；
- Agent 态势：自动巡检、态势摘要、简单风险发现和处置建议。

## 2. 已确定的核心架构决策

1. 首版只支持 Ubuntu 26.04.1 LTS x64。
2. 不存在单一后端核心进程。C++ 由多个独立模块组成，每个模块独立进程、独立 IPC、独立 CMake 工程和独立编译产物。
3. Python 业务层由 launcher 手动启动，不设置开机自启，不自动拉起；Python 崩溃后由人工重启。
4. Python 业务层负责全部应用层网络和复杂调度，不直接访问 SQLite、媒体文件、FFmpeg 或摄像头设备协议。
5. 全部 SQLite 访问和数据库持久化只由唯一 C++ 数据库模块 `fg-data` 完成；其他 C++ 模块不打开 SQLite。
6. 每个 C++ 模块拥有独立本机 IPC 端点、独立进程、独立公开头文件和独立 `doctor` 诊断接口；不共享编译接口库，不依赖其他模块源码。
7. Python 与 C++、C++ 模块之间不通过 TCP/UDP 通信；Python 与 C++ 使用独立本机 IPC（本机 IPC；Ubuntu Unix Domain Socket），C++ 模块之间不直接调用。
8. `fg-data` 管理 `factoryguard.db` 和独立文件 `agent_scheduler.db`。两者逻辑隔离，但同属唯一数据库模块。
9. FFmpeg 由 `fg-media` 直接链接 libavformat、libavcodec、libavutil、libswscale、libswresample，不以 FFmpeg CLI 作为主媒体路径。
10. `fg-media` 直接链接 Ubuntu 系统 libav 开发包，由 `pkg-config` 发现并链接；项目自有源码优先 MIT，libav 链接和分发按 Ubuntu 包许可证要求处理。
11. 实时预览固定使用 HLS，目标端到端延迟不超过 15 秒；事件提供可下载 MP4 证据。
12. GB/T 28181、ONVIF、RTSP 和通用事件按完整业务接口实现，首版验收使用外部独立 Python 模拟脚本覆盖视频、事件和控制信令。
13. Python Agent 是独立 Python 进程，由业务层控制和调度；只读取 C++ 只读工具，只输出态势、风险和建议。
14. Agent 仅允许写入自身任务、置顶、优先级和运行状态；写入必须经过 `fg-data` 的 JSON Schema、状态机、范围和幂等校验。
15. 系统中只有一个应用 root 管理员，且不可删除、不可重复创建；只有 root 可以给其他账号逐用户、逐条授予权限点。
16. 不建立角色表、角色模板或身份预设。一般管理员只是对已获得部分管理权限的非 root 账号的展示标签，不参与鉴权。
17. 录像保留期、证据保留期、磁盘配额和 LLM 参数由 root 或被授予相应权限的账号配置。
18. 数据库加密和软件 RAID 不属于 3.0 应用范围；3.0 不配置、不管理、不监控、不验收这两项。部署环境可使用何种磁盘或卷方案由运维独立决定。
19. 当前使用 PyInstaller 生成 Linux 单目录测试包；Linux 正式安装包、服务单元和升级方案尚未开始，不纳入本阶段。

### 2.1 语言与组件结论

| 问题 | 结论 | 处理边界 |
| --- | --- | --- |
| 是否继续使用 Python | 继续 | Python 负责全部应用层网络、业务编排和 Agent，适合低带宽但调度复杂的网络流程 |
| 是否改用 C++ 处理 IO | 使用 C++ | C++ 承担重但简单的设备面与本地 I/O：摄像头协议、媒体、文件、SQLite、主机指标 |
| SQLite 如何便携交付 | 编译进 `fg-data` | 使用 SQLite amalgamation，不依赖外部数据库服务；数据库文件随部署目录管理 |
| FFmpeg 如何调用 | 直接链接系统 libav* | `fg-media` 通过 `pkg-config` 使用 Ubuntu 系统 libav 开发包；FFmpeg CLI 只用于模拟器和排障 |
| 为什么不让 Python 接数据库 | 不采用 | Python 只做网络和调度；数据库事务、文件和设备 I/O 留给 C++，降低状态耦合 |
| 是否需要单一 C++ 核心进程 | 不需要 | 多个独立模块由 Python 编排，单模块可独立重启 |

### 2.2 数据归属结论

| 数据 | 唯一写入者 | 数据库/文件 | 说明 |
| --- | --- | --- | --- |
| 用户、权限、拓扑、事件、险情、证据元数据、审计、运维指标 | `fg-data` | `factoryguard.db` | 业务主库 |
| Agent 任务、运行、工具调用、报告与引用 | `fg-data` | `agent_scheduler.db` | 独立数据库文件，不与业务主库混表 |
| 录像、HLS、MP4 证据和缩略图 | `fg-media` | 媒体目录 | 文件本体不进入数据库 |
| 运维当前快照 | `fg-ops` | 进程内环形缓冲 | Python 编排后交 `fg-data` 持久化 |
| LLM Provider 配置与密钥 | `fg-data` | AES-256-GCM / Linux AES-256-GCM 加密配置 | Python 调用网络时经 IPC 临时取用密钥，不持久化、不记录明文 |

### 2.3 权限关键澄清

- `ops.server.view` 只控制服务器总体状态和告警摘要，不控制媒体预览。
- HLS 预览必须使用 `media.preview.view` 加频道所在场所范围。
- 只有 `ops.server.view` 不能获得 HLS 会话或媒体分片。
- `ops.server.detail` 和 `ops.media.view` 是字段级扩展权限，必须叠加 `ops.server.view` 才能进入运维数据接口。
- 证据下载使用 `evidence.view + evidence.export + 场所范围`，不能只凭证据查看权限导出。
- 只有 `media.preview.view` 也不能查看 CPU、内存、磁盘、告警和模块状态。
- 唯一 root 拥有全部应用权限，并可修改部署级应用设置。
- 非 root 账号默认无业务权限；root 可以只给一个权限点，也可以逐条组合多个权限点。
- 非 root 账号不能给其他账号授权，不能创建权限点，不能绕过 C++ 的二次校验。

### 2.4 网络责任分工

| 网络/IO 类型 | 负责方 | 说明 |
| --- | --- | --- |
| 浏览器 HTTPS、WSS、HLS 代理 | Python | 调度复杂但带宽压力小 |
| LLM HTTP、Webhook、SMTP、短信 | Python | 全部应用层出站和入站网络 |
| GB/T 28181、ONVIF、RTSP/RTP 摄像头网络 | `fg-device` / `fg-media` | 属于设备面 IO，Python 不直接接触摄像头 |
| Python 与 C++ IPC | Unix Domain Socket | 不占用网络端口，不承载业务 HTTP |
| SQLite、录像、证据、主机指标 | C++ | 重但边界清晰的本地 IO |

- Python 负责应用层网络的重试、超时、退避、熔断和会话调度。
- C++ 负责设备面网络和本地重 IO，不承担 LLM、Webhook、SMTP 或短信。
- LLM/Webhook/通知密钥由 `fg-data` 加密保存，Python 仅在使用时临时取用。

## 3. 建设目标

### 3.1 产品目标

- Ubuntu Linux 服务器上以常驻进程方式运行 Python 业务层。
- 提供 Web 页面、REST、WebSocket、HLS 页面入口和 MP4 下载入口。
- C++ 模块独立构建、启动、停止和重启；首版不提供热更新。
- `fg-media` 直接链接 libav*，完成接入、录像、HLS、MP4 证据和缩略图。
- `fg-device` 完成 GB/T 28181、ONVIF、RTSP 发现、配置、事件和控制信令。
- `fg-data` 成为唯一 SQLite 入口，完成迁移、事务、备份、恢复、权限、险情、审计和 Agent 调度数据。
- `fg-ops` 完成主机、模块、数据库、媒体和 HLS 状态采集，不直接写数据库。
- Python 网络层完成 Webhook、通知出站、LLM HTTP、Provider 配置调用和 HMAC 验签。
- 支持唯一 root 逐用户授权，不设角色模板。
- 支持值班端按权限查看服务器状态。
- 支持 Agent 定时巡检、当前态势摘要、简单风险发现和文字处置建议。
- 支持服务器配置 OpenAI Responses 或 Chat Completions 兼容 API。
- 支持配置录像/证据保留期、磁盘配额和 LLM 参数。

### 3.2 成功标准

- 4 个模拟频道可同时接入并运行 2 小时。
- GB/T 28181、ONVIF、RTSP 模拟脚本覆盖注册、媒体流、事件和控制信令。
- HLS 预览端到端延迟不超过 15 秒。
- 默认 30 秒后置窗口下，险情触发后 60 秒内生成可下载 MP4 证据片段；自定义后置窗口按窗口时长顺延。
- 险情从上报到关闭具备完整状态、动作和审计。
- 唯一 root 可以逐用户、逐条勾选权限点和场所范围。
- 新建非 root 账号默认无权限。
- 一般管理员不能给其他账号授权。
- 服务器状态、媒体预览、Agent、证据和审计权限互相独立。
- `ops.server.view` 不能替代 `media.preview.view`。
- Agent 在无人提问时可生成当前安全态势摘要。
- Agent 只读 C++ 工具，不能修改险情、证据、设备、权限或模块生命周期。
- Agent 自身任务和置顶状态可通过严格校验写入。
- 所有 C++ 子项目可独立配置、编译和测试。
- 仅 `fg-device` 和 `fg-media` 允许按协议需要开启设备控制或媒体接收端口，且都不提供浏览器业务 API。
- 未安装或未配置 LLM 时，本地规则巡检和核心业务仍可工作。
- launcher、Python、4 个 C++ 模块和 Agent 可连续运行 2 小时。

## 4. 总体架构

```mermaid
flowchart LR
  L["Ubuntu Launcher"]
  PY["Python 业务服务<br/>应用网络 / Web / 编排 / 模块管理"]
  AG["Python Agent<br/>独立进程 / LLM / 定时巡检"]
  P1["Unix Domain Socket: device"]
  P2["Unix Domain Socket: media"]
  P3["Unix Domain Socket: data"]
  P4["Unix Domain Socket: ops"]
  DEV["fg-device<br/>GB28181 / ONVIF / 设备控制"]
  MED["fg-media<br/>RTSP/RTP / libav* / HLS / MP4"]
  DATA["fg-data<br/>唯一 SQLite 模块"]
  OPS["fg-ops<br/>指标 / 健康 / 阈值"]
  CAM["模拟摄像头 / NVR / 编码器"]
  MDB[("factoryguard.db")]
  ADB[("agent_scheduler.db")]
  FILES[("录像 / 证据 / HLS")]
  SECRET[("AES-256-GCM / Linux AES-256-GCM 加密配置")]
  EXT["LLM / Webhook / SMTP / 短信"]
  WEB["浏览器"]

  L --> PY
  WEB <-->|"HTTPS / WSS"| PY
  PY --> AG
  PY <--> P1
  PY <--> P2
  PY <--> P3
  PY <--> P4
  P1 <--> DEV
  P2 <--> MED
  P3 <--> DATA
  P4 <--> OPS
  DATA --> MDB
  DATA --> ADB
  DATA --> SECRET
  MED --> FILES
  DEV <-->|"SIP / ONVIF 控制"| CAM
  MED <-->|"RTSP / RTP 媒体"| CAM
  PY <-->|"HTTPS / Webhook / SMTP"| EXT
  AG <-->|"HTTPS LLM"| EXT
  AG <-->|"只读 Tool API"| P1
  AG <-->|"只读 Tool API"| P2
  AG <-->|"只读 Tool API"| P3
  AG <-->|"只读 Tool API"| P4
  PY -->|"doctor / 指标快照"| P4
  PY -->|"持久化命令"| P3
```

### 4.1 分层原则

- Python 业务层是全部应用层网络的唯一承载者：浏览器 HTTP/WebSocket、HLS 代理、LLM、Webhook、SMTP 和短信。
- Python 不打开 SQLite，不读取录像/证据文件，不链接 FFmpeg，不直接实现设备协议。
- C++ 负责重但简单的设备面和本地 IO：摄像头协议、媒体、文件、SQLite、主机指标。
- C++ 模块之间不直接调用、不共享源码、不共享内存、不共享生命周期。
- Python 与 C++ 的 IPC 不占用网络端口。浏览器业务 API 只由 Python 提供。
- `fg-device` 可以按协议要求监听 GB/T 28181 SIP、ONVIF HTTP/WS-Discovery 等设备控制端口。
- `fg-media` 可以按协议要求打开 RTSP/RTP 媒体接收端口，包括 GB/T 28181 的 RTP/PS 接收。端口必须绑定指定网卡、使用受限端口范围、写审计并在会话结束后关闭。
- 设备控制和媒体接收端口都不是业务 API；`fg-ops`、`fg-data` 不开放通用入站服务端口。
- 所有 SQLite 读写只由 `fg-data` 完成，其他模块没有数据库连接。
- `fg-ops` 只采集并判断当前状态；历史持久化由 Python 调用 `fg-data`。
- Agent 只调用白名单只读工具；自身任务写入由 `fg-data` 校验并持久化。
- 所有权限、状态和范围判断都在 Python 做业务前置校验，并由 C++ 再校验一次。

### 4.2 C++ 子项目独立边界

每个 C++ 子项目必须满足：

- 拥有独立 `CMakeLists.txt`；
- 拥有独立 `include/`、`src/`、`tests/`；
- 可单独执行 `cmake -S cpp/<module> -B cpp/<module>/build -G Ninja`；
- 不通过相对路径包含其他模块源码；
- 不链接其他模块内部 target；
- 拥有自己的进程入口、Unix Domain Socket、协议版本、日志目录和 `doctor`；
- 可单独启动、停止、重启和替换二进制；
- 不依赖顶层 CMake 才能编译。

统一规范不通过共享代码实现，只通过文档和契约测试约束：Unix Domain Socket 命名、4 字节长度前缀、JSON-RPC 风格消息、错误码、版本握手、`doctor` 字段和审计关联字段。

## 5. C++ 模块划分

| 模块 | 主要职责 | 数据库权限 | 独立 IPC |
| --- | --- | --- | --- |
| `fg-device` | GB/T 28181 SIP、ONVIF、RTSP 设备发现/配置、事件和控制信令 | 无 | `<IPC_DIR>/factoryguard-device.sock` |
| `fg-media` | RTSP 媒体接入、libav*、录像、HLS、MP4 证据、缩略图和文件校验 | 无 | `<IPC_DIR>/factoryguard-media.sock` |
| `fg-data` | 唯一 SQLite 模块，管理 `factoryguard.db`、`agent_scheduler.db`、迁移、事务、备份和查询 | 唯一数据库所有者 | `<IPC_DIR>/factoryguard-data.sock` |
| `fg-ops` | CPU、内存、磁盘、网络、数据库健康、媒体健康、模块健康与阈值判断 | 无，快照交 Python 编排 | `<IPC_DIR>/factoryguard-ops.sock` |

IPC 目录 `<IPC_DIR>` 按顺序解析：`$FG_IPC_DIR`；未设置时 `$XDG_RUNTIME_DIR/factoryguard`；若 `XDG_RUNTIME_DIR` 也未设置则为 `/tmp/factoryguard-$UID`。

首版不再设置独立 Agent 存储模块。Agent 调度数据库仍然存在且保持独立文件，但由 `fg-data` 独占管理，避免出现第二个数据库模块。

每个模块的公开头文件和实现完全独立。C++ 模块之间通过 Python 编排数据流。`fg-device` 返回加密的媒体流票据，Python 只转发票据，`fg-media` 解密并建立媒体会话，Python 不接触设备凭据。

## 6. Python 业务层与 Agent

### 6.1 Python 业务层

- launcher 只启动 Python 业务层，不注册开机自启。
- Python 业务层以常驻进程运行；崩溃后人工重启，不做自动拉起。
- Linux 使用独立会话和进程组回收 Agent 和 C++ 子进程；Python 异常退出时不留下孤儿进程、重复实例或端口占用。
- 启动时加载配置、日志和模块清单。
- 按需启动、停止和独立重启 C++ 模块。
- 读取每个模块的 `doctor`，把规范化健康快照交给 `fg-ops`。
- 提供 Web API、WebSocket、HLS 页面入口和 MP4 下载入口。
- 承载全部应用层网络：LLM HTTP、Webhook 入站验签、Webhook 通知、SMTP 和短信。
- 通过异步 HTTP 客户端和队列控制并发、超时、重试和熔断，避免网络调度阻塞页面和 Agent。
- 不访问 SQLite、录像文件、证据文件或 FFmpeg 资源。
- 所有业务数据读写均转为 `fg-data` 的高层 IPC 命令。
- LLM API Key 由 `fg-data` 加密保存，Python 仅在单次请求期间临时取用并立即释放，不落盘、不写日志。
- 首版不提供模块热更新；替换二进制必须停机、替换并重启模块。

### 6.2 Python Agent 首版范围

首版只实现以下能力：

- 定时巡检当前安全态势。
- 汇总未关闭险情、超时险情和高危险情。
- 汇总离线频道、录像缺失和证据失败。
- 汇总服务器、数据库、媒体和模块健康对安全业务的影响。
- 针对明确阈值生成简单风险发现。
- 对当前态势生成带引用和时间范围的文字摘要。
- 接受用户就问询，但限制为受控事实查询和单轮或少量轮次工具调用。
- 给出文字处置建议，不提供可执行的业务写工具。

首版不实现：

- 多智能体、复杂自主规划和长期记忆。
- 自动创建、修改、关闭险情。
- 自动控制设备或修改录像策略。
- 自动确认运维告警或执行处置。
- 可被模型调用的任何业务写工具。
- 班次长文、复杂日报和知识库大规模检索。

Agent 自身任务、置顶、优先级和运行状态允许写入，但只能通过 `agent.task_upsert` 进入 `fg-data`，并经过 JSON Schema、状态机、场所范围、字段白名单和幂等校验。

### 6.3 LLM API

服务器侧支持：

- OpenAI Responses API；
- OpenAI Chat Completions 兼容 API。

root 或被授予 `agent.provider.manage` 的账号配置 `provider_mode`、`base_url`、`model`、`api_key_ref`、超时、输出上限、TLS、代理和额外请求头。`fg-data` 负责加密保存配置和密钥；Python Agent 使用 `httpx` 直接发起 Responses/Chat Completions 请求，密钥通过 IPC 临时取用，不写回 Python 配置、不进入日志或前端。

## 7. 媒体与录像

### 7.1 FFmpeg 直接链接系统 libav

当前 Ubuntu 26.04.1 验证环境使用系统 FFmpeg 8.0.1，`fg-media` 直接链接：

- `libavformat`
- `libavcodec`
- `libavutil`
- `libswscale`
- `libswresample`

> 说明：五个模块均通过 `pkg-config` 声明为构建依赖；当前二进制因 `--as-needed` 且尚未直接引用 `libswscale` 符号，`ldd` 可能不显示 `libswscale.so`。审核应区分“开发包解析成功”和“当前 DT_NEEDED 实际包含”。

依赖通过 Ubuntu `libav*-dev` 包和 `pkg-config` 解析，不下载预编译 FFmpeg 包，不维护私有头文件/库目录。`fg-media/CMakeLists.txt` 使用：

```cmake
find_package(PkgConfig REQUIRED)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
  libavformat libavcodec libavutil libswscale libswresample)
find_package(OpenSSL REQUIRED)
target_link_libraries(fg-media PRIVATE PkgConfig::FFMPEG OpenSSL::Crypto)
```

FFmpeg CLI 只允许用于外部模拟推流、测试素材生成和人工排障，不是产品媒体主路径。许可证策略为：项目自有源码优先 MIT；第三方组件按各自许可证处理，`fg-media` 分发时按最终链接的 Ubuntu libav 包复核并附带许可证、版本、来源、构建配置和适用时的对应源码获取方式；本条不构成法务确认。

### 7.2 录制与证据

- 每个频道独立配置连续、计划、事件、滚动缓存和手动模式。
- 默认 60 秒录像分段，实际值可配置。
- 事件证据默认前置 15 秒、后置 30 秒，可配置。
- 证据输出为浏览器可下载 MP4。
- 使用 SHA-256、时长、编码、文件大小和覆盖比例校验。
- 普通录像和证据使用独立目录、独立配额和独立保留策略。

### 7.3 HLS 预览

- 实时预览使用 HLS。
- 目标端到端延迟不超过 15 秒。
- 建议 2 秒切片，播放列表保留 4～6 个分片。
- `fg-media` 生成播放列表和分片，通过独立媒体会话和 IPC 二进制帧提供给 Python。
- Python 只转发 HTTP 字节，不解析、不转封装、不落盘。
- 浏览器不接触 RTSP 地址、设备凭据或本地路径。
- 事件发生后提供 MP4 证据片段下载。

### 7.4 协议支持与模拟测试

| 协议 | 实现 | 首版验收 |
| --- | --- | --- |
| GB/T 28181 | 注册、心跳、目录、告警、媒体点播和控制信令 | 外部 Python SIP、事件和视频流模拟器 |
| ONVIF | 发现、能力、媒体配置、流地址、事件订阅和控制 | 外部 Python ONVIF、PullPoint 和视频流模拟器 |
| RTSP | 探测、拉流、重连和媒体接入 | 外部 Python RTSP 模拟源 |
| 通用事件 | HTTP/Webhook 或内部事件接入 | 外部 Python 事件注入脚本 |

模拟器独立于 C++ 模块和 Python 业务服务。真实摄像头兼容性作为后续补充测试，不阻塞首版功能验收。

## 8. 权限、数据与运维

### 8.1 唯一 root 与逐用户授权

- 系统只有一个应用 root 管理员，首次部署创建，不能新增第二个。应用 root 是应用账号，不等同于 Linux 系统 root。
- root 不可删除、不可停用、不可被其他账号降权。
- 只有 root 可以创建账号、重置密码、授予/撤销权限和修改场所范围。
- root 隐式拥有全部应用权限，并可调整应用部署级设置。
- 非 root 账号默认没有任何业务权限。
- root 直接为具体账号勾选功能权限点和场所范围，不选择角色或模板。
- “一般管理员”只是展示标签：非 root 账号获得管理类权限后可显示为该标签，不产生隐式权限。
- 非 root 账号不能给其他账号授权，不能创建权限点，不能修改权限目录。
- 权限变更递增 `authz_version`，使缓存失效；所有授权和撤销写审计。

### 8.2 数据

- 业务数据库：`factoryguard.db`。
- Agent 调度数据库：`agent_scheduler.db`，独立文件但由 `fg-data` 管理。
- 录像和证据文件：由 `fg-media` 独占写入。
- Python 不直接访问任何数据库和媒体文件。
- 所有 SQLite 操作只由 `fg-data` 完成，其他 C++ 模块不得链接或打开 SQLite。
- 保留期、磁盘配额和 LLM 参数由 root 或被授权账号配置。
- 3.0 不提供 SQLite 加密配置、密钥管理或 RAID 管理页面；数据库文件放在本地受控目录，部署层安全由运维独立负责。

### 8.3 运维监控

- `fg-ops` 每 5 秒采集 CPU、内存、磁盘、网络和自身可观测指标。
- SQLite 健康来自 `fg-data` 的 `doctor`，媒体健康来自 `fg-media` 的 `doctor`；Python 轮询后交给 `fg-ops`，`fg-ops` 不直接查询数据库。
- `fg-ops` 在内存中维护当前快照并执行阈值去抖，不直接打开数据库。
- Python 编排 `fg-data` 持久化运维指标、聚合和告警状态。
- 值班端是否可见服务器状态由 root 勾选 `ops.server.view`。
- `ops.server.view`、`ops.server.detail`、`ops.media.view`、`ops.alert.view` 和 `ops.alert.ack` 彼此独立。
- `ops.server.view` 不参与媒体预览、回放、证据或 Agent 授权。

## 9. 接口与 IPC

- 每个 C++ 模块拥有独立本机 IPC 端点。
- IPC 不占用网络端口。
- 控制消息使用 4 字节长度前缀加 UTF-8 JSON，首版采用 JSON-RPC 2.0 风格。
- 媒体和 HLS 使用独立二进制分帧与会话 ID，不把大文件塞入 JSON。
- 每个模块协议独立版本化，消息带 `request_id`、`idempotency_key`、`authz_version` 和 `schema_version`。
- Python 业务层维护各模块客户端，不允许模块之间互相调用。
- 模块启动后执行版本、能力和健康握手。
- 模块停止前执行 drain，停止接收新任务并完成或回滚当前事务。
- 模块崩溃只影响自身，由 Python 业务层独立重启。
- Python 异常退出时通过 Linux 进程组 清理全部子进程；下次由人工重新启动完整进程树。
- 首版不提供热更新；替换二进制必须停止模块、替换文件并重新启动。

## 10. 技术栈与构建

| 层 | 方案 |
| --- | --- |
| Python 环境 | `/home/fgdev/workspace/FactoryGuard/.venv` |
| Python | 3.14.4（当前 Linux 验证环境） |
| C++ 标准 | C++20 |
| 编译器 | Ubuntu 原生 GCC/G++ 15.2.0（`build-essential`） |
| CMake | 4.2.3 |
| Ninja | 1.13.2 |
| Qt | Ubuntu 系统 Qt 6.10.2 Core/Network，通过 `find_package(Qt6)` |
| 数据库 | SQLite 3.54.1 amalgamation，仅编译进 `fg-data` |
| FFmpeg | Ubuntu 系统 libav 8.0.1，通过 `pkg-config` 直接链接 |
| 前端 | Vue 3 + TypeScript + Vite |
| Python Gateway | FastAPI、Uvicorn、Pydantic、httpx、websockets |
| Agent | 独立 Python 模块 + Python httpx + OpenAI Responses/Chat Completions 兼容 API |
| 部署 | PyInstaller Linux 单目录测试包；正式安装和服务化方案尚未开始 |

### 10.1 Python 依赖检查基线（2026-11-30）

当前 Linux 工作区使用 `/home/fgdev/workspace/FactoryGuard/.venv`，解释器版本为 Python 3.14.4。运行时和开发依赖由 `python/requirements.txt` 声明，Linux 解析结果记录在 `python/requirements.lock`。

重新创建和安装：

```bash
cd /home/fgdev/workspace/FactoryGuard
python3 -m venv .venv
.venv/bin/python -m pip install -r python/requirements.txt
```

边界：

1. Python 依赖中不引入 SQLite、SQLAlchemy 或 Alembic；数据库迁移由 `fg-data` 管理。
2. LLM、Webhook、SMTP 和短信网络适配由 Python 实现；密钥加密和持久化由 `fg-data` 负责。
3. 发布验证必须使用干净 Linux 虚拟环境重新安装锁定依赖，复用当前 `.venv` 只用于开发验证。
4. Python 包不包含 Windows 专用运行时依赖。
## 11. 团队分工与接口对齐

团队按“三小一大”组织：

- 队长：Python 大头，负责接口冻结、全部应用层网络、业务编排、Agent 和整体集成。
- C++ 成员 A：数据和运维小头。
- C++ 成员 B：设备和媒体小头。
- 前端成员：Web 控制台和端到端联调。

### 11.1 模块责任矩阵

| 角色 | 主要交付 | 备份/协作 |
| --- | --- | --- |
| 队长 | Python Gateway、REST/WebSocket、LLM/Webhook/通知、业务编排、Agent、接口契约、总集成 | 协调 `fg-data` 审计接口和 C++ 模块验收 |
| C++ 成员 A | `fg-data`、`fg-ops`、SQLite 迁移、权限校验、审计、运维指标 | 与队长对齐所有数据命令 |
| C++ 成员 B | `fg-device`、`fg-media`、外部协议模拟器、libav/HLS、MP4 证据 | 与前端对齐媒体会话接口 |
| 前端成员 | Vue 页面、HLS 播放器、权限勾选页、运维页、Agent 页、E2E | 与队长对齐 OpenAPI 和 WebSocket 事件 |

“模块独立”不等于“每个人只能负责一个模块”。一个人可以负责多个模块，但每个模块仍然独立编译、独立运行、独立重启。

### 11.2 接口对齐顺序

1. 先冻结统一消息头、错误码、`doctor` 字段和版本握手。
2. 再冻结 `fg-data` 命令和数据库 schema，Python 与前端只依赖稳定命令。
3. 再冻结 `fg-device` 与 `fg-media` 的流描述、媒体会话和事件结构。
4. 最后冻结 `fg-ops`、Python 网络适配器和 Agent Tool API。
5. 每个接口变更必须更新契约测试和 `schema_version`，禁止口头变更。

### 11.3 协作约束

- Python 业务层定义业务流程和接口目标，C++ 在自己的模块内实现 IPC 适配，不共享接口代码。
- 前端只调用 Python API，不直接访问 C++ 模块、SQLite、设备地址或媒体文件。
- 第 3 天前必须完成所有 IPC 契约草案，否则后续并行开发会互相阻塞。
- 使用 AI 辅助生成代码时，生成结果必须通过接口契约、单元测试和独立编译验证。

## 12. 开发阶段

### 阶段一：2026-11-25 至 2026-11-30

- 冻结 4 个 C++ 模块边界、IPC 消息头和 `doctor` 规范。
- 建立 Python Linux 常驻进程骨架和模块管理器。
- 建立 `fg-device`、`fg-media`、`fg-data`、`fg-ops` 独立 CMake 骨架。
- 完成 SQLite schema、唯一 root、逐用户权限和模块健康握手。
- 完成 RTSP 模拟接入和 HLS 最小链路。

### 阶段二：2026-12-01 至 2026-12-07

- 完成 GB/T 28181、ONVIF、RTSP 外部模拟器和协议适配。
- 完成录像、滚动缓存、HLS 预览和 MP4 证据切片。
- 完成事件标准化、规则、险情、证据和审计。
- 完成 `fg-data` 独占数据库、迁移、备份和事务测试。
- 完成模块独立重启和故障隔离。

### 阶段三：2026-12-08 至 2026-12-12

- 完成 Agent 独立进程、定时巡检和只读 Tool API。
- 完成当前态势摘要、简单风险发现和文字建议。
- 完成 LLM Provider 配置、连通性测试和规则降级。
- 完成 root 逐用户授权页面、运维页面和全部前端页面。
- 完成模块独立编译测试、接口契约测试、集成测试和故障注入。

### 阶段四：2026-12-13 至 2026-12-15

- 修复阻断问题。
- 完成 launcher、Python、Agent、4 个 C++ 模块和模拟源连续 2 小时演示。
- 完成文档、测试报告、答辩材料和演示视频。
- 安装包只做基础验证；完整打包后续处理。

## 13. 测试与验收

- 每个 C++ 子项目独立 CMake 配置、编译和 CTest。
- 模块独立启动、停止和重启；首版不热更新。
- 模块崩溃不影响其他模块和 Python 业务层。
- 只有 `fg-data` 打开 SQLite，其他模块和 Python 均无数据库连接。
- GB/T 28181、ONVIF、RTSP 外部模拟覆盖视频、事件和控制信令。
- HLS 延迟不超过 15 秒。
- 默认规则下事件后 60 秒内生成 MP4 证据；更长后置窗口相应顺延。
- SQLite 迁移、事务、备份、恢复和完整性测试。
- 唯一 root、逐用户授权、一般管理员不可授权和越权测试。
- `ops.server.view` 与 `media.preview.view` 独立测试。
- Agent 只读 Tool API、任务字段校验、超时和降级测试。
- Agent 无法通过任何工具修改业务数据、设备或模块生命周期。
- 未配置 LLM 时，规则巡检仍可生成报告。
- Linux 正式安装包和服务化方案在后续阶段验证；本阶段不宣称已完成。

### 13.1 两小时稳定性测试

固定执行以下场景：

1. launcher 启动 Python 业务层、Agent 和全部 C++ 模块。
2. 4 个外部模拟频道同时运行。
3. 至少 1 路连续录像、1 路 HLS 预览、1 次事件触发 MP4 切片。
4. 每 30 秒读取一次 Python 与各模块 `doctor`。
5. 每 5 分钟执行一次 Agent 当前态势巡检。
6. 连续运行 2 小时，记录内存、句柄、磁盘、CPU、IPC 错误和重连次数。
7. 结束后检查数据库完整性、录像连续性、证据可播放性和审计完整性。

通过条件：无进程崩溃、无数据库损坏、无不可恢复 IPC 断链，允许的短时断流可自动恢复，Agent 失败不阻断主流程。

## 14. 风险

| 风险 | 影响 | 应对 |
| --- | --- | --- |
| 4 个模块 IPC 联调 | 接口漂移、进度阻塞 | 第 3 天冻结契约，独立契约测试，版本握手 |
| 仅用模拟器验收协议 | 真实设备兼容性不足 | 明确首版验收边界，保留真实设备兼容矩阵 |
| `fg-media` 同时承担接入、录像、HLS 和切片 | 单模块复杂度高 | 优先 RTSP/HLS/证据主链路，能力开关隔离，外部模拟源 |
| 三小一大团队容量 | 任务并行不足 | 模块责任人明确，Agent 和前端功能裁剪，优先主闭环 |
| Ubuntu 系统 libav 的许可证和分发组合 | 发行合规风险 | 记录 Ubuntu 包版本、来源和 pkg-config 链接方式；发布前复核最终分发组合、许可证和 GPL 对应源码获取方式 |
| 系统 libav 与编译工具链不匹配 | 链接或运行失败 | 统一使用 Ubuntu 系统 GCC、libav 与 pkg-config，第一天完成最小链接冒烟 |
| HLS 延迟 | 预览体验不达标 | 2 秒切片、有限播放列表、端到端测量 |
| `fg-ops` 与 `fg-data` 编排过多 | 指标写入延迟 | 5 秒批量快照，当前状态内存返回，历史批量写库 |
| Agent 产生错误建议 | 业务风险 | 只读工具、引用、数据时间、置信度、纯文字建议 |
| 密码或 LLM 密钥泄露 | 安全风险 | 密码由 fg-data 校验；LLM 密钥由 fg-data 加密保存、Python 仅临时取用且日志脱敏 |

## 15. 交付物

- Python 业务服务源码和 launcher。
- 独立 Python Agent 源码。
- 4 个 C++ 模块源码、独立 CMake 工程、公开头文件和 CTest。
- 每个模块的 IPC 协议、版本说明和 `doctor` 契约。
- `factoryguard.db` 与 `agent_scheduler.db` schema、迁移和备份工具。
- Ubuntu 系统 libav 版本、来源、`pkg-config` 链接方式和许可证说明。
- Python 协议模拟器：GB/T 28181、ONVIF、RTSP、事件和控制信令。
- Vue 前端和 HLS 播放器。
- 用户手册、部署手册、许可证清单、测试报告和答辩材料。
- 当前阶段可复现的 PyInstaller Linux 单目录测试包；正式安装方案另行设计。

## 16. 已确定的开发决策

1. 首版 Ubuntu Linux only。
2. 不存在单一后端核心进程。
3. 只保留一个 C++ 数据库模块 `fg-data`，`factoryguard.db` 与 `agent_scheduler.db` 都由它管理。
4. 每个 C++ 模块完全独立，独立进程、独立 IPC、独立 CMake、独立公开接口，不共享编译接口库。
5. 每个模块提供规范化 `doctor`；Python 读取，不共享代码。
6. launcher 只启动 Python 业务层，不设置开机自启；Python 崩溃后人工重启。
7. Python 业务层负责启停和独立重启 C++ 模块；首版不热更新。
8. Agent 是独立 Python 模块，由业务层控制；对监控数据只读，仅允许受校验写入自身任务、置顶和运行状态。
9. `fg-media` 直接链接 Ubuntu 系统 libav*，通过 `pkg-config` 解析；FFmpeg CLI 只用于测试和排障。
10. 项目自有源码优先 MIT；第三方组件按各自许可证处理。Ubuntu 默认 FFmpeg/libav 包包含 GPL 组件，最终发行组合必须在发布前复核许可证、版本、来源和 GPL 对应源码获取方式。
11. 实时预览 HLS，延迟不超过 15 秒；事件证据提供 MP4 下载。
12. GB/T 28181、ONVIF、RTSP 完整接口实现，首版通过外部 Python 模拟测试。
13. 系统只有一个应用 root；非 root 账号逐用户逐条授权，无角色和模板。
14. 一般管理员是展示标签，不产生隐式权限，也不能给其他账号授权。
15. 保留期、配额和 LLM 参数可配置；数据库加密和软件 RAID 不在 3.0 范围。
16. 当前阶段使用 PyInstaller Linux 单目录测试包；正式 Linux 安装包和服务化方案留待后续。
17. Agent 的 LLM API 支持 OpenAI Responses 或 Chat Completions 兼容接口；Python 发起 HTTP，密钥由 `fg-data` 加密保存并在请求时临时取用。

## 17. 团队待确认事项与建议

以下事项不再阻塞文档冻结，团队按建议默认值执行；如无明确反对，不另行发明新方案。

| 事项 | 建议默认值 | 理由 |
| --- | --- | --- |
| 一般管理员能否授权 | 不能，只有 root 能授权 | 保持唯一授权源，避免权限链失控 |
| Agent 首版是否需要业务动作执行链 | 不需要，只输出文字建议 | 符合 Agent 只读边界，减少未完成业务对象 |
| 真实摄像头验证 | 不作为首版硬验收 | 模拟器已完成全部功能验收，真实设备风险单列 |
| `fg-ops` 指标持久化 | Python 批量编排到 `fg-data` | 保持唯一数据库模块，5 秒批量可接受 |
| LLM Provider 配置归属 | `fg-data` 保存加密配置，Python 负责 HTTP 调用 | 满足网络由 Python 承载，本地密钥持久化由 C++ 负责 |
| HLS 参数 | 2 秒切片、4～6 个分片，实测不超过 15 秒 | 平衡延迟和播放稳定性 |
| 安装方案 | 尚未开始 | 先用 Linux 单目录测试包验证主链，正式安装方案后续评审 |
| 发布环境 | 干净 Linux Python 3.12+ 虚拟环境重新安装锁定依赖 | 当前 `.venv` 只作为开发验证环境 |
| Agent 调度触发 | Python 读取到期计划并启动 Agent | `fg-data` 只存计划，不负责拉起进程 |
| Outbox 执行 | Python 领取到期任务，网络通知由 Python 直接发送，媒体任务派发给 `fg-media` | 禁止 C++ 模块之间直接调用 |
| Agent Tool 身份 | 各目标模块签发短期、单模块上下文令牌，LLM 不能指定用户或场所 | 避免跨模块共享签名密钥，防止提示词篡改授权身份 |
| 数据范围 | 首版按用户设置一套场所范围 | 不使用粗粒度站点角色；按权限点分别设范围留到后续 |

## 18. 下一步启动事项

1. 冻结 4 个模块 IPC 规范和 `doctor` 字段。
2. 用 Ubuntu `libav*-dev` 和 `pkg-config` 完成 `fg-media` 最小链接冒烟测试，并记录系统包版本。
3. 建立 `fg-device`、`fg-media`、`fg-data`、`fg-ops` 独立 CMake 工程。
4. 建立 launcher、Python 常驻进程和模块启停接口。
5. 完成 RTSP 模拟接入和 HLS 第一闭环。
6. 完成 GB/T 28181、ONVIF 外部 Python 模拟器。
7. 完成唯一 root、逐用户权限、险情和审计主业务闭环。
8. 完成 Agent 任务校验、只读 Tool API 和态势摘要。
9. 完成逐用户授权页面、运维页面和 HLS 交付。
10. 完成两小时稳定性测试；安装包留到后期。
