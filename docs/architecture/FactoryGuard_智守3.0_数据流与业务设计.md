# FactoryGuard 智守 3.0 数据流与业务设计

> 文档版本：V2.5
> 修订日期：2026-11-28
> 修订说明：全部应用层网络改由 Python 承载；C++ 收敛为 4 个模块；数据库加密和软件 RAID 完全移出 3.0 应用范围。
> 编制日期：2026-11-26
> 产品基线：FactoryGuard 智守 3.0
> 参考基线：3.0 开发目标与实施计划、2.0 SSDD/SDD/DBDD/DRD/SRS、2.0 源码与全周期文档
> 文档状态：开发设计基线
> 图形格式：Mermaid，直接嵌入 Markdown

## 1. 文档目的

本文在 3.0 目标文档和 2.0 实际实现之间建立可落地的设计基线，重点回答四个问题：

1. 设备、频道、录像、事件、险情、证据和问询之间的数据如何流转。
2. 哪些数据由哪个域负责写入，事务边界和幂等边界在哪里。
3. 险情处置、自动切片、回放下载和 Agent 问询如何形成完整业务闭环。
4. 2.0 的业务能力如何完整升级到 3.0，并让 Agent 在无人手动发起问询时持续理解安全态势。
5. 后续 SQLite schema、IPC 命令、前端页面和测试用例应围绕哪些稳定对象展开。

本文不是页面原型说明，也不是最终接口字段字典。它先固定业务对象、状态、主流程、数据责任和关键约束，再作为数据库、接口和代码实现的共同上游。Agent 不是附加聊天窗口，而是 3.0 业务升级的主线之一。

## 2. 设计依据与对 2.0 的继承

### 2.1 直接继承的 2.0 经验

| 2.0 设计 | 3.0 处理方式 |
| --- | --- |
| 场所、区域、物理设备、逻辑摄像头、码流分层 | 保留并收敛为“场所 → 区域 → 设备 → 频道 → 码流” |
| `event` 使用 `dedup_key` 唯一约束和 `correlation_key` 跨源关联 | 扩展为 `raw_event` 与 `standard_event` 双层模型 |
| 设备事件与可处置险情分离 | 保留，事件是事实，险情是责任事务 |
| 险情保存场所、区域、摄像头名称快照 | 保留，设备改名不得改写历史 |
| 状态变化写 `audit_log` | 保留并扩展为命令、动作、审计同事务 |
| 通知使用 outbox、重试和租约 | 保留，并扩展到切片任务、WebSocket 事件等内部消息 |
| 无大模型时本地规则可回答 | 保留，作为 3.0 Agent 问询降级路径 |
| 视频文件不写入数据库 | 继续强制执行，证据仅保存对象键和校验信息 |
| 不进行视觉模型推理 | 继续不纳入 3.0 核心范围 |

### 2.2 2.0 中不直接沿用的部分

- 单机 PySide6 桌面入口不沿用，3.0 以服务器 Web 控制台为主入口。
- SQLite 本身继续使用，但不再由 Python 直接访问；3.0 由唯一 C++ 数据库模块 `fg-data` 负责全部数据库读写。
- JSON 明文保存设备密码不沿用，3.0 将设备凭据限制在 C++ 模块层 的受控配置或加密存储中。
- 单用户、本机角色模拟不沿用，3.0 采用唯一应用 root 管理员、非 root 账号、逐用户权限和场所数据范围；不设置角色模板。
- 2.0 的 `open / acknowledged / resolved / false_alarm` 四态不足以表达指派、复核、关闭和重开，3.0 扩展为完整险情状态机。
- 2.0 的 `recording_index` 仅是接口预留，3.0 必须实现可查询、可校验、可清理的频道录像时间索引。

### 2.3 必须保持的设计不变量

- **频道是录像、事件、证据和时间索引的统一粒度**。设备可以承载多个频道，但业务不以“摄像头画面”这一模糊概念建索引。
- **C++ 模块层由多个完全独立模块组成**。每个模块独立进程、独立本机 IPC、独立 CMake 工程和独立公开接口，不存在单一后端核心进程。
- **SQLite 由 `fg-data` 模块独占管理**。Python Gateway 不打开数据库文件、不持有数据库连接、不执行 SQL、不读取录像或证据文件。
- **Python Gateway 只负责浏览器侧页面、HTTP/WebSocket、认证会话和高层业务调度**。业务决策可以留在 Python，但所有业务数据读取和持久化必须通过 IPC 命令完成；Python 仅可读取自身发布包内的前端静态资源，不能访问数据目录。
- **Python 与 C++ 只通过本机 IPC 通信**。Linux 使用 Unix Domain Socket，Ubuntu 使用受权限保护的 Unix Domain Socket。
- **媒体字节由 C++ 通过 IPC 流提供**。Python 只做浏览器侧 HTTP/WebSocket 转发，不解析、不转封装、不切片、不读取媒体文件。
- **SQLite 不保存视频、缩略图或大文件二进制**，只保存路径、大小、编码、校验值、状态和时间范围。
- **大模型不直接访问数据库、文件系统或设备凭据**。授权事实由 C++ 模块层 查询后经 IPC 提供给 Python，再由 Python 构造受控问询。
- **任何写操作必须经过服务端权限校验**，前端隐藏按钮不构成权限控制。
- **任何重复投递都应返回幂等结果**，不得因网络重试或 IPC 重试生成重复事件、重复险情或重复证据。

### 2.4 2.0 → 3.0 完整业务升级矩阵

3.0 不是把 2.0 的桌面功能搬到浏览器，而是在业务闭环、数据责任、运维能力和安全态势理解上整体升级。

| 业务域 | 2.0 基线 | 3.0 升级目标 | 升级性质 |
| --- | --- | --- | --- |
| 产品形态 | PySide6 单机桌面 | Python Gateway + Web 控制台 + C++ 模块层 | 形态升级 |
| 用户与权限 | 单用户/本机角色模拟 | 唯一应用 root 逐用户逐条授权、细粒度权限点、场所范围 | 安全升级 |
| 设备接入 | 桌面进程内适配器 | C++ 模块层 独占协议、媒体和 FFmpeg libav* | 架构升级 |
| 实时视频 | FFmpeg libav* 预览、最多四路 | 实时预览、频道状态、短期流会话 | 媒体升级 |
| 录像 | `recording_index` 预留 | 录像策略、分段索引、时间轴、回放、保留清理 | NVR 能力升级 |
| 事件 | `event` 表与原生事件去重 | 原始事件/标准事件双层模型、规则、跨源关联 | 数据升级 |
| 险情 | 四态险情与手工处置 | 受理、指派、处置、复核、关闭、重开、SLA、班次 | 流程升级 |
| 证据 | 事件媒体 URI 为主 | 自动切片、缩略图、SHA-256、证据状态和访问审计 | 证据升级 |
| 问询 | 本地规则 + 可选单轮 LLM | Python Agent + C++ 只读 Tool API + OpenAI Responses/Chat Completions 兼容 API | 智能升级 |
| 运维 | 基本健康检查 | CPU/内存/磁盘/网络/SQLite/FFmpeg/频道监控和告警 | 运维升级 |
| 数据库 | Python 直接访问 SQLite | 唯一 C++ 模块 `fg-data` 负责 SQLite、事务、迁移、备份和 IO | 数据责任升级 |
| 通知 | 设备事件 outbox 为主 | 险情、SLA、态势报告、运维告警统一 outbox | 业务升级 |

**升级原则：**

- 2.0 的业务对象和领域语义保留，但存储、权限和运行边界重做。
- 3.0 不设置角色模板或身份预设，所有非 root 账号权限由唯一应用 root 直接逐条勾选。
- 2.0 的本地规则问询保留为 Agent 降级路径，不再作为唯一智能入口。
- 3.0 Agent 由 Python 实现窄范围编排、LLM 网络调用和工具调用循环，C++ 只提供只读数据工具；Agent 自动读取授权事实并生成态势判断，不需要用户先输入问题。
- 3.0 不把“无人操作”误解为“无人负责”：Agent 只输出态势、风险和建议，不提供业务写工具。

本矩阵覆盖 2.0 的拓扑、设备、预览、事件、险情、问询、通知、存储和权限主线；3.0 在此基础上新增完整录像、证据、自定义权限、运维监控和 Agent 自动态势能力。

## 3. 设计范围与边界

### 3.1 本设计覆盖

- 设备、频道、码流和录像策略管理。
- HLS 实时预览、录像分段、时间轴回放、MP4 下载和保留清理。
- GB/T 28181、ONVIF、RTSP 和通用事件的完整业务接口；首版由外部 Python 模拟脚本覆盖视频、事件和控制信令。
- 事件规则、事件去重、险情生成、合并、指派、处置、复核和关闭。
- 险情前后片段自动切片、缩略图、校验、证据存储和状态回传。
- 唯一应用 root、非 root 账号、逐用户逐条权限、场所数据范围、班次交接和审计。
- 运维监控、服务器状态、健康趋势、告警确认和指标导出。
- Agent 定时巡检、当前态势摘要、简单风险发现、证据引用和文字建议。
- Agent 受控问询、白名单只读工具、引用、拒答和规则降级。
- Agent 自身任务、置顶、优先级和运行状态的严格校验写入。
- `fg-data` 唯一 SQLite 模块、C++ 任务调度、证据目录、录像存储之间的数据责任划分。

### 3.2 本设计不覆盖

- 人脸识别、行为识别、目标检测和原始视频语义理解。
- GB/T 28181 上下级平台级联。
- SQLite 加密/SQLCipher、软件 RAID、双机热备、跨地域容灾和集群调度。
- 多租户 SaaS 计费和公网直接暴露摄像头端口。
- 具体前端页面像素级交互稿。
- FFmpeg 命令行工具的二次封装；首版由 C++ 直接链接 libav*。
- 无人确认即自动关闭险情、自动处罚或执行高风险设备控制。
- 基于原始视频内容的全自动视觉理解和目标检测。

### 3.3 首版容量与运行假设

以下作为设计基线，最终以现场联调和测试报告为准：

- 测试至少覆盖 4 个模拟频道并连续运行 2 小时；实际频道数量、磁盘容量和录像配额可配置。
- 首版仅支持 Ubuntu 26.04.1 LTS x64，所有进程位于同一台服务器。
- 浏览器只访问 Python 业务服务的 HTTPS/WSS。Python 与 C++ 的 IPC 不使用网络端口；`fg-device` 和 `fg-media` 可按协议要求开放受控的设备控制或媒体接收端口，这些端口不承载业务 API。
- Python 业务服务与每个 C++ 模块使用独立本机 IPC 通信。
- SQLite 数据库文件必须放在本地磁盘，不放在 SMB/NFS 共享目录，并且只由 `fg-data` 打开；录像和证据可以放本地盘或 NAS，但只由 `fg-media` 访问。
- 连续录像与证据片段分开目录、分开配额、分开清理策略。
- 关键业务时间统一保存为 UTC 时间戳，展示时使用现场时区。

### 3.4 开发环境、C++ 模块与构建基线

#### 环境基线

| 项目 | 当前值 | 说明 |
| --- | --- | --- |
| Python 环境 | `C:\Users\13871\miniconda3\envs\factoryguard` | Python 3.13.16，保留该环境路径 |
| Python 包管理 | Miniconda + pip | 3.0 Gateway 依赖单独锁定；不沿用 PySide6/ONNX 运行时 |
| C++ 编译器 | `C:\Qt\Tools\mingw1310_64\bin\g++.exe` | GCC 13.1.0，x86_64-posix-seh |
| CMake | `C:\Qt\Tools\CMake_64\bin\cmake.exe` | CMake 3.30.5 |
| Ninja | `C:\Qt\Tools\Ninja\ninja.exe` | Ninja 1.12.1 |
| Qt | `C:\Qt\6.8.3\mingw_64` | 可选 Qt Core/Network，不作为业务架构依赖 |
| FFmpeg 开发包 | `vendor/downloads/ffmpeg-n9.0-latest-win64-gpl-shared-9.0.zip` | 固定 GPL shared 9.0，SHA256 `9761E7E5099D3E33503D2075C9EDA8DC6A7C297C6044E6F61D59952381C1BC49`，解压到 `cpp/fg-media/ffmpeg/` |
| FFmpeg 目标库 | `libavformat/libavcodec/libavutil/libswscale/libswresample` | C++ 直接链接，不使用 CLI 子进程 |
| 目标平台 | Ubuntu 26.04.1 LTS x64 | 首版不做 Linux 兼容 |

当前 `factoryguard` 环境缺少 `fastapi`、`uvicorn`、`pydantic`、`httpx`、`websockets`、`pywin32`、`aiosmtplib`、`ruff` 和 `mypy`；这些需要按 3.0 的 `requirements` 单独安装和锁定。

#### C++ 独立模块

首版不存在单一后端核心进程。C++ 由以下完全独立模块组成：

| 模块 | 职责 | 数据库权限 | 独立本机 IPC |
| --- | --- | --- | --- |
| `fg-device` | GB/T 28181、ONVIF、RTSP 设备发现/配置、事件和控制信令 | 无 | `${FG_IPC_DIR:-$XDG_RUNTIME_DIR/factoryguard}/factoryguard-device.sock` |
| `fg-media` | RTSP 媒体接入、libav*、录像、HLS、MP4 证据、缩略图和文件校验 | 无 | `${FG_IPC_DIR:-$XDG_RUNTIME_DIR/factoryguard}/factoryguard-media.sock` |
| `fg-data` | 唯一 SQLite 模块，管理 `factoryguard.db`、`agent_scheduler.db`、迁移、事务、备份和查询 | 唯一所有者 | `${FG_IPC_DIR:-$XDG_RUNTIME_DIR/factoryguard}/factoryguard-data.sock` |
| `fg-ops` | 主机指标、模块健康、SQLite 健康摘要、媒体健康和阈值判断 | 无；SQLite/媒体健康来自对应模块 `doctor`，由 Python 汇总输入 | `${FG_IPC_DIR:-$XDG_RUNTIME_DIR/factoryguard}/factoryguard-ops.sock` |

跨模块流程由 Python 业务层编排。例如 `fg-device` 生成加密的 `media_stream_ticket`，Python 只转发票据，`fg-media` 解密后建立媒体会话；两个模块不直接调用。Python、浏览器和 Agent 不接触 RTSP 地址、设备账号或密码。

首版不设置独立 Agent 存储模块。`agent_scheduler.db` 仍然是独立数据库文件，但由唯一数据库模块 `fg-data` 管理。其他 C++ 模块不得链接或打开 SQLite。

每个模块必须提供统一规范格式的 `doctor` 诊断接口，字段至少包括模块名、版本、PID、状态、启动时间、依赖状态、最近错误和检查项。

每个模块必须：

- 拥有独立进程、独立 `CMakeLists.txt`、独立 `include/`、独立 `tests/`；
- 可单独执行 `cmake -S cpp/<module> -B build/<module> -G Ninja`；
- 不直接包含其他模块源码；
- 不链接其他模块内部 target；
- 公开头文件和接口库独立发布；
- 可独立启动、停止和重启；首版不提供热更新；
- 进程崩溃不影响其他模块。

每个模块的公开头文件和接口实现完全独立，不共享编译接口库；只共享规范文档和 doctor 字段约定。

#### CMake 组件目录

```text
cpp/
├── fg-device/
├── fg-media/
│   ├── ffmpeg/          # 解压 ffmpeg-n9.0-latest-win64-gpl-shared-9.0.zip
│   ├── include/
│   ├── src/
│   └── CMakeLists.txt
├── fg-data/
├── fg-ops/
└── CMakeLists.txt       # 可选统一编排，不是独立编译前置
```

不提供共享编译接口库。各模块只共享文字规范：Unix Domain Socket 命名、长度前缀、错误码、版本握手、`doctor` 字段和审计字段。

FFmpeg 压缩包解压后要求 `cpp/fg-media/ffmpeg/include`、`lib`、`bin`、`LICENSE` 直接存在。`fg-media` 使用 `FFMPEG_ROOT` 和 imported targets 链接 libav 库并复制运行 DLL。

许可证策略：项目自有源码优先使用 MIT；直接链接 GPL shared libav 的 `fg-media` 分发二进制按 GPL/version3 合规处理。安装包必须附带 FFmpeg 许可证、来源和必要说明。

#### Python 进程与 Agent 边界

- launcher 只启动 Python 业务层。
- Python 业务层是由 launcher 手动启动的 Linux 常驻进程。
- Python 业务层按需启停 C++ 模块，读取 doctor、维护版本和健康握手；首版不做热更新。
- Linux 使用独立会话和进程组回收 Agent 和 C++ 子进程；Python 异常退出时统一终止子进程，避免端口和 Unix Domain Socket 残留。
- Python 业务层负责页面、会话、高层编排、IPC 调度和全部应用层网络：LLM、Webhook、SMTP/短信、浏览器 HTTP/WebSocket 和 HLS 代理。
- Python 不打开 SQLite 文件，不读取媒体文件、不链接 FFmpeg、不直接接摄像头协议；LLM API Key 等持久化密钥仍由 `fg-data` 加密保存，Python 仅在单次网络请求期间临时取用。
- 分工原则：Python 承载低带宽但调度复杂的应用层网络；C++ 承载重但边界清晰的设备面、媒体、文件和数据库 IO。
- Python Agent 是独立 Python 进程，由业务层启动、停止和调度。
- Agent 地位低于业务层、高于 C++ 模块的逻辑调用层，但不具备 C++ 模块生命周期管理权。
- Agent 只能调用 C++ 模块的只读 Tool API；自身任务、置顶、优先级和运行状态通过 `agent.task_upsert` 交给 `fg-data` 校验写入。
- Agent 不调用业务写工具，不生成可执行动作单，只输出文字处置建议。
- `agent_scheduler.db` 是独立数据库文件，由 `fg-data` 管理，不与 `factoryguard.db` 混表。

### 3.5 网络责任分工

| 网络/IO 类型 | 负责方 | 边界 |
| --- | --- | --- |
| 浏览器 HTTPS、WSS、HLS 代理 | Python | 应用层网络、会话、权限和限流 |
| LLM HTTP、Webhook、SMTP、短信 | Python | 全部应用层出站和入站网络 |
| GB/T 28181、ONVIF、RTSP/RTP 摄像头网络 | `fg-device` / `fg-media` | 设备面 IO，Python 不接触摄像头 |
| Python 与 C++ IPC | Unix Domain Socket | 不占用网络端口 |
| SQLite、录像、证据、主机指标 | C++ | 重但边界清晰的本地 IO |

Python 擅长处理低带宽但调度复杂的网络流程；C++ 处理数据量大、生命周期确定、适合本地资源管理的 IO。

## 4. 总体业务设计

### 4.1 业务价值链

3.0 的价值链不是“看视频”，而是：

```text
设备接入
  → 持续录像与滚动缓存
  → 多源事件标准化
  → 规则命中与险情生成
  → 自动切片形成证据
  → 任务指派与现场处置
  → 复核关闭与审计归档
  → 基于授权事实和证据的Agent 问询
```

媒体域负责回答“有没有录像、能否回放、证据是否可信”；事务域负责回答“发生了什么、谁负责、是否闭环、依据是什么”。两者只通过频道、时间范围和引用标识连接。

### 4.2 账号类型与参与者

| 账号类型/参与者 | 主要目标 | 权限方式 |
| --- | --- | --- |
| 应用 root 管理员 | 唯一部署级管理、维护和授权主体 | 系统初始化创建，隐式拥有全部应用权限；只有 root 能授权 |
| 一般管理员 | 被 root 授予部分管理能力的非 root 账号 | 只是展示标签，按 `user_permission` 实际勾选结果工作 |
| 普通用户 | 按实际职责使用系统 | 默认无业务权限，由 root 逐用户逐条勾选权限点和场所范围 |
| C++ 模块层 | 独占设备面、媒体、文件、FFmpeg libav* 和主机指标 IO；`fg-data` 独占 SQLite | 受控本地进程，使用 IPC ACL、单实例锁和数据库事务 |
| Python Gateway | 浏览器页面、REST/WebSocket、高层业务调度 | 本机 IPC 客户端、会话、CSRF 和权限流程 |
| Agent 服务 | 自动巡检、态势摘要、简单风险发现 | 只读 Tool API、报告生成和文字建议 |
| 外部集成 | 提供事件或接收通知 | Python 负责全部 Webhook、SMTP、短信和 LLM 网络编排 |

“一般管理员”和“普通用户”都不是数据库角色，不绑定“值班员”“运营管理员”等身份预设。系统持久化的事实只有 `is_root` 和具体权限授予；root 看到的是某个用户的模块树和权限点复选框，而不是角色下拉框。

所有权限都必须与**用户数据范围**叠加判断。例如用户勾选了“查看回放”，但数据范围只有东门场所，就只能查看东门频道。

### 4.3 业务用例图

```mermaid
flowchart LR
  subgraph ACTORS["参与者"]
    ROOT["应用 root 管理员（唯一）"]
    GA["一般管理员<br/>派生展示标签"]
    NU["普通用户"]
    CPP["C++ 模块层"]
    EXT["外部集成"]
  end

  subgraph SYSTEM["FactoryGuard 智守 3.0"]
    UC01["设备与频道管理"]
    UC02["实时预览"]
    UC03["录像策略与回放"]
    UC04["事件接入与规则"]
    UC05["险情指派与处置"]
    UC06["证据查看与下载"]
    UC07["Agent 自动巡检与问询"]
    UC08["用户与逐用户授权"]
    UC09["班次交接"]
    UC10["审计与报告"]
    UC11["运维监控"]
  end

  ROOT --> UC01
  ROOT --> UC05
  ROOT --> UC08
  ROOT --> UC10
  ROOT --> UC11
  ROOT -->|"逐用户逐条授权"| GA
  ROOT -->|"逐用户逐条授权"| NU
  GA -->|"按实际授权"| UC01
  GA -->|"按实际授权"| UC02
  GA -->|"按实际授权"| UC03
  GA -->|"按实际授权"| UC04
  GA -->|"按实际授权"| UC05
  GA -->|"按实际授权"| UC06
  GA -->|"按实际授权"| UC07
  GA -->|"按实际授权"| UC10
  GA -->|"按实际授权"| UC11
  NU -->|"按实际授权"| UC01
  NU -->|"按实际授权"| UC02
  NU -->|"按实际授权"| UC03
  NU -->|"按实际授权"| UC04
  NU -->|"按实际授权"| UC05
  NU -->|"按实际授权"| UC06
  NU -->|"按实际授权"| UC07
  NU -->|"按实际授权"| UC09
  NU -->|"按实际授权"| UC10
  NU -->|"按实际授权"| UC11
  CPP --> UC01
  CPP --> UC04
  CPP --> UC11
  EXT --> UC04
```

权限说明：

- 新建非 root 账号默认没有上述业务权限。
- root 在用户详情页按“媒体、险情、证据、Agent、运维、审计、系统”等模块逐条勾选。
- 一般管理员只是已有管理权限的展示分类，不能给其他账号授权。
- `ops.server.view`、`media.preview.view`、`agent.view` 等权限彼此独立，不能互相替代。
- 视觉预览必须同时具备 `media.preview.view` 和频道所在场所范围；`ops.server.view` 不参与媒体授权。

### 4.4 业务域划分

```mermaid
flowchart TB
  subgraph PY["Python Gateway 控制面"]
    P1["页面与静态资源"]
    P2["REST / WebSocket"]
    P3["认证、会话与权限流程"]
    P4["险情业务编排"]
    P5["问询意图与回答组织"]
    P6["前端事件推送"]
    P7["运维监控页面"]
    P8["Agent 编排与工具调用"]
    P9["主动巡检与态势报告"]
  end

  subgraph IPC["本机 IPC"]
    I1["每模块独立本机 IPC"]
    I2["Python 模块管理器"]
    I3["JSON 命令与事件"]
    I4["媒体字节流"]
  end

  subgraph CPPMODS["C++ 模块层 数据与 IO 面"]
    C1["SQLite 唯一写者"]
    C2["设备协议适配"]
    C3["录像与时间索引"]
    C4["libav* 媒体管线"]
    C5["切片、转封装、缩略图"]
    C6["文件与配额管理"]
    C7["本地配置与密钥存储"]
    C8["系统指标采集与健康检查"]
    C9["监控告警与阈值规则"]
  end

  P4 --> I3
  P5 --> I3
  P6 --> I3
  P7 --> I3
  P8 --> I3
  P9 --> I3
  P2 --> I4
  I1 --> C1
  I2 --> C1
  I3 --> C1
  I3 --> C2
  I3 --> C3
  I3 --> C4
  I3 --> C7
  I3 --> C8
  I3 --> C9
  I4 --> C3
  I4 --> C5
  C1 --> C6
  C3 --> C6
  C5 --> C6
  C8 --> C6
  C8 --> C9
```
### 4.5 核心业务对象

| 对象 | 说明 | 关键关系 |
| --- | --- | --- |
| Site 场所 | 权限、统计和保留策略的顶层边界 | 1 个场所包含多个区域 |
| Area 区域 | 场所内可嵌套的区域树 | 区域包含设备，可保存几何信息 |
| Device 设备 | 摄像头、NVR 或编码器的物理接入对象 | 1 个设备包含多个频道 |
| Channel 频道 | 录像、事件、回放和证据的最小业务单元 | 属于 1 个设备，可有多路码流 |
| Stream 码流 | 主码流、子码流等媒体地址 | 属于 1 个频道 |
| RecordingPolicy 录像策略 | 频道录像模式、保留期和配额 | 1 个频道可有多版本的策略 |
| RecordingSegment 录像分段 | 已完成并可检索的录像文件索引 | 属于 1 个频道，可被证据引用 |
| RawEvent 原始事件 | 协议适配器收到的原始事件事实 | 关联设备和频道，保留原始载荷 |
| StandardEvent 标准事件 | 归一化、映射和去重后的事件 | 可关联多个险情 |
| EventRule 事件规则 | 事件类型、范围、等级、切片窗口等规则 | 将标准事件映射为险情 |
| Incident 险情 | 需要人负责和闭环的业务事务 | 至少关联 1 个标准事件 |
| IncidentAction 险情动作 | 受理、指派、处置、复核、关闭等不可变记录 | 构成险情时间线 |
| EvidenceClip 证据片段 | 险情可播放、可校验、可授权的媒体证据 | 由录像分段或设备补录生成 |
| Shift / Handover 班次与交接 | 值班责任边界和未闭环事项移交 | 险情可归属班次 |
| AssistantMessage 问询消息 | 问题、回答、引用和工具结果 | 引用险情、证据或运维指标 |
| AuditLog 审计日志 | 登录、播放、下载、问询和写操作记录 | 只追加，不随业务删除 |
| OpsMetric 运维指标 | CPU、内存、磁盘、网络、SQLite、FFmpeg、频道健康 | `fg-ops` 采集，Python 编排 `fg-data` 持久化并按权限展示 |
| OpsAlert 运维告警 | 阈值告警、确认、恢复和升级记录 | 关联告警规则和操作者 |
| Permission 权限点 | 系统定义的功能权限目录，按模块分组 | 只有应用 root 可直接分配给具体用户 |
| UserPermission 用户权限 | 某个非 root 账号被勾选的具体权限点 | 关联用户、权限点、root 授权人和授权时间 |
| DataScope 数据范围 | 用户可访问的场所，以及场所范围内的区域、频道和自身任务 | 与权限叠加判断 |
| AgentSchedule Agent 巡检计划 | 定时和异常事件触发的当前态势巡检 | 关联场所、触发器和报告类型 |
| AgentRun Agent 运行实例 | 一次巡检/问询/报告任务的执行记录 | 记录触发者、工具调用、状态和耗时 |
| AgentFinding Agent 风险发现 | 自动识别出的异常、趋势和风险点 | 关联险情、设备、证据和置信度 |
| AgentReport Agent 态势报告 | 当前态势和简单风险摘要 | 带引用、可见范围和发布时间 |

### 4.6 核心业务规则

| 编号 | 规则 |
| --- | --- |
| BR-001 | 频道是录像、事件、证据和时间索引的唯一业务粒度。 |
| BR-002 | 视频、缩略图和证据文件只由 `fg-media` 写入录像盘或证据目录，`fg-data` 只在数据库保存元数据。 |
| BR-003 | 设备原始时间、服务器接收时间、时钟偏差和校准后事件时间必须同时可追溯。 |
| BR-004 | 标准事件必须使用稳定 `dedup_key`；重复投递不得重复生成险情。 |
| BR-005 | 同频道、同事件类型且落在合并窗口内的事件，可合并到同一险情并扩展证据窗口。 |
| BR-006 | 每条险情至少关联 1 个标准事件；人工险情也要生成一条 `manual` 标准事件。 |
| BR-007 | 险情状态由 Python 做业务判断，`fg-data` 在一个 SQLite 事务内完成状态、动作和审计写入。 |
| BR-008 | 关闭险情必须填写处置结果；高危和紧急险情必须由非处置人复核。 |
| BR-009 | 证据生成失败不得阻断险情受理和处置，险情可带 `PENDING` 或 `FAILED` 证据继续流转。 |
| BR-010 | 回放、下载、截图、删除和证据访问必须经过 Python 授权，并由 C++ 通过 IPC 流提供媒体字节。 |
| BR-011 | Agent 不提供业务写操作；处置建议只作为报告文字输出，不能转化为可执行的自动动作。 |
| BR-012 | 大模型不接收设备密码、原始视频帧、完整数据库表或未授权场所数据。 |
| BR-013 | 场所、区域、设备删除采用停用或软删除，历史险情依靠名称快照保持可读。 |
| BR-014 | Python Gateway 不直接访问 SQLite、媒体文件、FFmpeg 或设备协议；所有数据与 IO 请求通过 IPC 调用 C++ 模块层。 |
| BR-015 | Python 与 C++ 的通信只使用本机 Unix Domain Socket；只有 `fg-device` 和 `fg-media` 可按协议要求开放设备控制或媒体接收端口，且必须做网卡绑定、端口范围、防火墙和审计。 |
| BR-016 | 外部 Webhook、邮件、短信和 LLM 请求全部由 Python 网络层执行；C++ 只负责设备面、媒体、文件和数据库 IO。 |
| BR-017 | 系统不设角色模板、身份预设或默认业务权限；非 root 账号默认无权限，由唯一应用 root 逐项授权。 |
| BR-018 | 只有唯一应用 root 可以给非 root 账号授予或撤销权限点和数据范围；一般管理员不能授权，任何非 root 账号不能自行提权。 |
| BR-019 | 权限点目录由代码和系统维护，权限申请只能从已有目录中选择，不能动态创建无代码校验的权限键。 |
| BR-020 | 权限变更必须递增用户 `authz_version`，使相关会话缓存失效；授权和撤销必须写审计。 |
| BR-021 | 服务器状态、视频预览、Agent、证据和审计是独立权限域，“一般管理员”标签不能隐式放行任何能力。 |
| BR-022 | Agent 必须能按计划读取授权事实、生成当前态势摘要和简单风险发现，不需要用户先提问。 |
| BR-023 | Agent 只通过 C++ IPC 只读工具读取数据，不直接访问 SQLite、文件、FFmpeg 或设备。 |
| BR-024 | Agent 的报告和建议必须带数据时间、来源、险情/证据引用和置信度；无依据时明确拒答。 |
| BR-025 | Agent 全程只读分析并输出文字建议；它没有险情、证据、设备、权限或模块生命周期的写工具。 |
| BR-026 | 自动巡检任务必须可停用、可限定场所、可配置频率，并记录每次运行和失败原因。 |
| BR-027 | 系统只允许一个应用 root；root 不可删除、不可停用、不可被降权，非 root 账号不能获得授权能力。 |
| BR-028 | 所有 SQLite 访问只由 `fg-data` 完成；其他 C++ 模块和 Python 不得打开、链接或持有数据库连接。 |
| BR-030 | `ops.server.view` 只控制服务器状态可见性，不能授权 HLS 预览、回放、证据或 Agent。 |

### 4.7 标识与时间规范

- 业务主键建议使用 UUIDv7 或 ULID，便于分布式生成和按时间近似排序。
- 险情另设可读编号，例如 `INC-20261126-000001`，用于现场沟通和导出。
- 数据库时间字段在 SQLite 中以 UTC ISO 8601 文本保存，前端按现场时区展示。
- 事件必须保存：设备原始时间 `source_occurred_at`、服务器接收时间 `received_at`、时钟偏差 `clock_offset_ms`、校准后时间 `effective_event_time`。
- 切片窗口以 `effective_event_time` 计算，录像分段以 PTS 和实际起止时间建立时间索引。
- 所有写命令都带 `Idempotency-Key`，由 `fg-data` 在 SQLite 中保存幂等结果摘要。

## 5. 总体数据架构

### 5.1 数据域与存储责任

| 数据域 | 主要内容 | 业务决策 | 持久化与 IO | 说明 |
| --- | --- | --- | --- | --- |
| 身份与权限 | 用户、唯一 root 标记、用户权限点、会话、场所范围 | Python 业务流程；C++ 数据校验 | `fg-data` / `factoryguard.db` | root 逐用户逐条授权，不使用角色模板 |
| 拓扑与设备 | 场所、区域、设备、频道、码流、录像策略 | Python 高层命令 | `fg-data` / `factoryguard.db` | 设备协议与状态由 `fg-device` 维护 |
| 录像索引 | 分段起止、对象键、状态、大小、校验、PTS | C++ 执行 | `fg-data` 记录元数据；`fg-media` 写文件 | 文件本体不进入数据库 |
| 原始事件 | 协议原始载荷、接收时间、校验和、处理状态 | `fg-device` 接入；`fg-data` 记录 | `fg-data` / `factoryguard.db` | 载荷以 JSON 文本保存 |
| 标准事件 | 归一化类型、实体、时间、去重键 | C++ 标准化；Python 规则 | `fg-data` / `factoryguard.db` | Python 仅通过 IPC 读取 |
| 险情事务 | 险情、动作、指派、复核、SLA、班次交接 | Python 业务调度 | `fg-data` / `factoryguard.db` | C++ 执行原子命令 |
| 证据元数据 | 对象键、缩略图、编码、大小、SHA-256、状态 | `fg-media` 执行；`fg-data` 记录 | `fg-data` / `factoryguard.db` | 数据库不存二进制 |
| 证据对象 | MP4、缩略图、补录文件 | `fg-media` 执行 | `fg-media` / 本地证据目录 | 独立保留策略和访问控制 |
| 连续录像 | 连续、计划、事件、滚动缓存分段 | `fg-media` 执行 | `fg-media` / 录像盘或 NAS | 普通录像可自动清理 |
| Agent 调度 | 巡检计划、任务、运行、工具调用、报告和引用 | Python Agent 编排；C++ 校验写入 | `fg-data` / `agent_scheduler.db` | 独立数据库文件，不与业务主库混表 |
| 运维当前状态 | CPU、内存、磁盘、网络、模块和媒体健康快照 | `fg-ops` 采集与阈值判断 | `fg-ops` 进程内存 | Python 编排持久化 |
| 运维历史 | 指标样本、聚合、告警规则和告警状态 | Python 编排 | `fg-data` / `factoryguard.db` | C++ 批量写入和查询 |
| 审计 | 登录、播放、下载、权限、配置、告警和 Agent 运行 | C++ 记录 | `fg-data` / `factoryguard.db` 追加表 | 关键审计长期保留 |
| LLM Provider | 模式、地址、模型、超时和密钥引用 | root 或授权账号配置；Python 网络调用 | `fg-data` / AES-256-GCM / Linux AES-256-GCM 加密配置 | 密钥仅由 Python 单次请求临时取用，不持久化、不记录 |
| 权限配置 | 权限点目录、用户权限、数据范围、授权审计 | 只有 root 操作；`fg-data` 持久化 | `fg-data` / `factoryguard.db` | 权限点由系统目录定义 |
| 前端页面 | Vue 静态资源、REST/WebSocket | Python Gateway | Python 进程内存/静态目录 | 不接触业务数据库 |

**唯一数据库写入原则：**

1. `factoryguard.db` 和 `agent_scheduler.db` 只允许 `fg-data` 打开和写入。
2. `fg-device`、`fg-media` 和 `fg-ops` 不链接 SQLite，不持有数据库连接。
3. Python 只能提交高层 IPC 命令，不执行 SQL，也不能直接读取数据库文件。
4. 运维指标由 `fg-ops` 产生快照，Python 编排 `fg-data` 批量持久化，避免第二个数据库模块。

### 5.2 系统上下文与数据边界

```mermaid
flowchart LR
  L["Ubuntu Launcher"]
  U["浏览器用户<br/>root / 一般管理员 / 普通用户"]
  PY["Python 业务服务<br/>页面 / REST / WebSocket / 应用网络 / 编排"]
  AG["Python Agent<br/>独立进程 / LLM / 只读分析"]
  DEV["fg-device<br/>GB28181 / ONVIF / RTSP 控制"]
  MED["fg-media<br/>libav* / 录像 / HLS / MP4"]
  DATA["fg-data<br/>唯一 SQLite 模块"]
  OPS["fg-ops<br/>指标 / 告警判断 / 健康"]
  DB[("factoryguard.db")]
  AGS[("agent_scheduler.db")]
  FILES[("录像盘 / 证据目录")]
  SECRET[("AES-256-GCM / Linux AES-256-GCM 加密配置")]
  CAM["模拟摄像头 / 模拟 NVR / 编码器"]
  EXT["外部服务<br/>Webhook / SMTP / LLM"]

  L --> PY
  U <-->|"HTTPS / WSS"| PY
  PY --> AG
  PY <-->|"独立本机 IPC"| DEV
  PY <-->|"独立本机 IPC"| MED
  PY <-->|"独立本机 IPC"| DATA
  PY <-->|"独立本机 IPC"| OPS
  AG <-->|"只读 Tool API"| DEV
  AG <-->|"只读 Tool API"| MED
  AG <-->|"只读 Tool API"| DATA
  AG <-->|"只读 Tool API"| OPS
  DEV <-->|"SIP / ONVIF 控制"| CAM
  MED <-->|"RTSP / RTP 媒体"| CAM
  MED --> FILES
  DATA --> DB
  DATA --> AGS
  DATA --> SECRET
  PY <-->|"HTTPS / Webhook / SMTP"| EXT
  AG <-->|"HTTPS LLM"| EXT
```

边界说明：

- 首版 Ubuntu Linux only，每个 C++ 模块使用独立本机 IPC；没有单一后端核心进程。
- Python 业务层是全部应用层网络的唯一承载者、唯一浏览器入口、模块管理者和跨模块编排者。
- Python Agent 是业务层下的独立进程；通过 Python 网络客户端调用 LLM，只读 C++ 信息，不控制 C++ 模块。
- `fg-data` 是唯一 SQLite 模块，其他 C++ 模块和 Python 均不访问数据库。
- LLM、Webhook 和通知密钥由 `fg-data` 加密保存；Python 只在具体请求期间临时取用。
- 浏览器不接触 SQLite、FFmpeg、录像路径或设备凭据。
- C++ 模块之间不直接调用；跨模块流程由 Python 业务层编排。
- 入站 HTTP Webhook 由 Python 接收和验签。除 `fg-device` 和 `fg-media` 的设备面协议端口外，C++ 模块不开放业务 HTTP 端口。

### 5.3 总体数据流

```mermaid
flowchart LR
  subgraph PY["Python 业务服务"]
    PAGE["页面 / REST / WebSocket"]
    FLOW["业务编排 / 网络调度"]
    AG["Python Agent"]
  end

  subgraph IPC["独立本机 IPC"]
    PDEV["device pipe"]
    PMED["media pipe"]
    PDATA["data pipe"]
    POPS["ops pipe"]
  end

  subgraph MODS["独立 C++ 模块"]
    DEV["fg-device"]
    MED["fg-media<br/>libav* / HLS / MP4"]
    DATA["fg-data<br/>唯一 SQLite 模块"]
    OPS["fg-ops<br/>当前快照"]
  end

  DB[("factoryguard.db")]
  ADB[("agent_scheduler.db")]
  FILES[("录像盘 / 证据目录")]
  SECRET[("AES-256-GCM / Linux AES-256-GCM 加密配置")]
  EXT["外部服务 / LLM"]

  PAGE --> FLOW
  FLOW <--> PDEV
  FLOW <--> PMED
  FLOW <--> PDATA
  FLOW <--> POPS
  AG <-->|"只读工具"| PDEV
  AG <-->|"只读工具"| PMED
  AG <-->|"只读工具"| PDATA
  AG <-->|"只读工具"| POPS
  PDEV <--> DEV
  PMED <--> MED
  PDATA <--> DATA
  POPS <--> OPS
  MED --> FILES
  DATA --> DB
  DATA --> ADB
  DATA --> SECRET
  FLOW <-->|"Webhook / SMTP / 短信"| EXT
  AG <-->|"HTTPS LLM"| EXT
  FLOW -->|"doctor 快照"| OPS
```

说明：

- Python 负责全部应用层网络的并发、超时、重试、退避和熔断。
- Agent 不绕过 Python 业务层获得模块生命周期权限，只调用白名单只读工具。
- `fg-ops` 的当前状态由 Python 读取其他模块 `doctor` 后汇总输入，C++ 模块之间不互连。
- 历史运维指标和告警由 `fg-data` 持久化，前端通过 Python 查询。

### 5.4 数据生命周期

录像保留期、证据保留期、磁盘配额和告警阈值由用户配置。下表仅是测试建议值，不是产品固定策略：

| 数据 | 建议保留 | 清理方式 | 备注 |
| --- | --- | --- | --- |
| 场所、区域、设备、频道、码流 | 长期 | 停用或软删除 | 历史险情保留名称快照 |
| 普通连续录像 | 7～30 天可配置 | 按频道配额和时间清理 | 证据片段不参与普通清理 |
| 滚动缓存 | 5～30 分钟可配置 | 覆盖式写入 | 用于事件前置片段 |
| 证据片段 | 90～365 天或随险情 | 独立保留策略 | 删除需审计 |
| 原始事件 | 30 天建议 | 批量清理 | 排障后价值下降 |
| 标准事件 | 180 天建议 | 批量清理 | 险情引用的事件不删除 |
| 险情、动作、复核 | 长期 | 不自动删除 | 课程交付默认长期保留 |
| 审计日志 | 长期或按合规要求 | 归档后清理 | 回放、下载、问询均记录 |
| 通知出站记录 | 180 天建议 | 成功记录批量清理 | 失败记录先排障 |
| 问询会话 | 90 天建议 | 按会话清理 | 引用摘要可继续保留 |
| 运维原始指标 | 24 小时～7 天可配置 | 批量清理或滚动窗口 | C++ 采集，默认 5 秒粒度 |
| 运维分钟聚合 | 30 天建议 | 批量清理 | 用于趋势图 |
| 运维告警 | 90～365 天建议 | 批量清理 | 告警确认和恢复记录需审计 |
| 权限变更记录 | 长期 | 不自动删除 | 用户权限和数据范围变更可追溯 |
| Agent 运行与工具调用 | 30 天建议 | 批量清理 | 位于 `agent_scheduler.db`，用于复盘自动巡检和工具调用 |
| Agent 报告与风险发现 | 365 天或随班次策略 | 归档后清理 | 高风险报告长期保留 |
| 内部任务 | 秒级到数天 | 完成即删或归档 | `fg-data` 存 Outbox，Python 领取并派发，目标 C++ 模块执行 |
| 证据对象 | 与证据元数据一致 | 元数据先行标记 | C++ 删除失败可重试 |
| SQLite 备份 | 按运维策略 | 保留最近 N 份 | 使用在线备份，不直接复制写入中的文件 |

### 5.5 运维监控数据流

`fg-ops` 负责采集和阈值判断，`fg-data` 负责唯一数据库持久化，Python Gateway 只做权限查询、编排和页面推送：

- Python 每 5 秒读取各模块 `doctor`，并把规范化健康快照送入 `fg-ops`。
- `fg-ops` 采集主机 CPU、内存、磁盘、网络和自身可观测指标。
- 当前值保存在 `fg-ops` 内存环形缓冲区；历史样本由 Python 编排 `fg-data` 批量写入。
- 原始 5 秒指标默认保留 24 小时～7 天，分钟聚合保留 30 天。
- 告警规则由 root 或被授予 `ops.alert.manage` 的账号配置，`fg-data` 持久化；Python 启动时和规则变更后把启用的规则推送给 `fg-ops`。
- `fg-ops` 执行阈值判断和去抖，告警变化由 Python 编排 `fg-data` 持久化。
- `fg-ops` 重启后由 Python 从 `fg-data` 重新加载规则和未恢复告警状态。
- 非 root 账号是否能看到服务器状态、明细指标和告警，由 root 勾选的权限点决定。
- 没有权限的用户请求运维 API 时返回 403，并写安全审计。

```mermaid
sequenceDiagram
  autonumber
  participant HOST as 服务器主机/进程
  participant MOD as 独立 C++ 模块
  participant OPS as fg-ops
  participant DATA as fg-data
  participant DB as SQLite
  participant PY as Python Gateway
  participant B as 浏览器值班端

  loop 每 5 秒
    PY->>MOD: doctor 健康检查
    MOD-->>PY: 模块状态与检查项
    PY->>OPS: ops.ingest_health(模块快照)
    OPS->>HOST: 采集 CPU / 内存 / 磁盘 / 网络
    OPS->>OPS: 更新内存快照与阈值判断
    OPS-->>PY: 当前指标与告警变化
    PY->>DATA: ops.ingest_batch(指标/告警)
    DATA->>DB: 批量写样本、聚合与告警状态
  end

  B->>PY: GET /api/ops/status
  PY->>DATA: authz.check(user_id, authz_version)
  DATA-->>PY: 权限与场所范围
  alt 有 ops.server.view
    PY->>OPS: ops.status(授权范围快照)
    OPS-->>PY: 当前状态与告警摘要
    PY-->>B: 按权限裁剪后的服务器状态
  else 无权限
    PY->>DATA: audit.append(权限拒绝)
    PY-->>B: 403
  end

  B->>PY: GET /api/ops/metrics?range=1h
  PY->>DATA: authz.check + ops.metrics.query
  DATA->>DB: 查询聚合指标
  DB-->>DATA: 时间序列
  DATA-->>PY: 按权限裁剪后的数据
  PY-->>B: 趋势图数据

  B->>PY: POST /api/ops/alerts/{id}/ack
  PY->>DATA: authz.check + ops.alert.ack
  DATA->>DB: 更新告警并写审计
  DATA-->>PY: 确认结果
  PY-->>B: 刷新告警状态
```

权限裁剪建议：

| 权限点 | 可见内容 |
| --- | --- |
| `ops.server.view` | 服务器总体健康、告警摘要、自己授权场所的频道在线状态 |
| `ops.server.detail` | CPU、内存、磁盘、网络、SQLite、进程和 FFmpeg 明细 |
| `ops.media.view` | 录像写入、频道码率、断流、切片和存储配额 |
| `ops.alert.view` | 告警列表和恢复历史 |
| `ops.alert.ack` | 确认/关闭自己有权处理的告警 |
| `ops.alert.manage` | 创建、修改、停用告警规则 |
| `ops.export` | 导出运维报告和指标数据 |

`ops.server.view` 只用于服务器状态页。HLS 预览、回放、证据下载和 Agent 分别使用 `media.preview.view`、`media.playback.view`、`evidence.view` 和 `agent.view`。

## 6. 事件接入与标准化数据流

### 6.1 标准事件模型

所有协议适配器不得直接写险情表，必须先转换成标准事件：

| 字段 | 类型 | 必填 | 说明 |
| --- | --- | --- | --- |
| `event_id` | UUID/ULID | 是 | 平台生成的事件唯一标识 |
| `source_type` | enum | 是 | `gb28181 / onvif / http / mqtt / manual` |
| `source_id` | string | 是 | 适配器、集成或人工来源标识 |
| `source_event_id` | string | 否 | 设备或外部系统原始事件编号 |
| `device_id` | UUID | 条件 | 设备映射成功后填写 |
| `channel_id` | UUID | 是 | 事件所属频道，无法映射时进入待修复队列 |
| `event_type` | enum | 是 | `intrusion / line_crossing / motion / offline / tamper / fire / manual` |
| `severity` | enum | 是 | `info / notice / warning / critical` |
| `raw_code` | string | 是 | 厂商或协议原始事件码 |
| `source_occurred_at` | timestamptz | 是 | 设备或外部系统给出的时间 |
| `received_at` | timestamptz | 是 | 服务器接收时间 |
| `clock_offset_ms` | integer | 否 | 设备时间与服务器时间的校准偏差 |
| `effective_event_time` | timestamptz | 是 | 用于规则、切片和排序的校准时间 |
| `payload` | JSON text | 否 | 标准化后的扩展字段，由 C++ 以 JSON 文本保存 |
| `dedup_key` | string | 是 | 稳定幂等键，建议由来源、频道、事件码、时间窗组成 |
| `correlation_key` | string | 否 | 跨协议关联键，用于合并同一现实事件 |
| `schema_version` | string | 是 | 标准事件模型版本 |
| `processing_status` | enum | 是 | `RECEIVED / NORMALIZED / MATCHED / IGNORED / FAILED / DEAD_LETTER` |

标准事件示例：

```json
{
  "eventId": "01JNV7Y8K4A2C9R5T6M3P1Q0ZX",
  "sourceType": "gb28181",
  "sourceId": "gb-gateway-01",
  "sourceEventId": "34020000001320000001-20261126T102030Z-07",
  "deviceId": "dev-001",
  "channelId": "ch-001",
  "eventType": "intrusion",
  "severity": "warning",
  "rawCode": "VendorAlarm-07",
  "sourceOccurredAt": "2026-11-26T10:20:30Z",
  "receivedAt": "2026-11-26T10:20:31.120Z",
  "clockOffsetMs": -420,
  "effectiveEventTime": "2026-11-26T10:20:29.580Z",
  "payload": {
    "areaHint": "东门",
    "objectCount": 1,
    "vendorText": "区域入侵"
  },
  "dedupKey": "gb28181:ch-001:intrusion:20261126102030",
  "correlationKey": "semantic:ch-001:intrusion:east-gate",
  "schemaVersion": "1.0",
  "processingStatus": "NORMALIZED"
}
```

### 6.2 事件接入图

```mermaid
flowchart LR
  subgraph SRC["事件来源"]
    GB["GB/T 28181 告警"]
    ON["ONVIF PullPoint"]
    MQ["MQTT Topic"]
    HT["HTTP Webhook"]
    HM["人工上报"]
  end

  subgraph PYIN["Python Gateway 入口"]
    WEBHOOK["Webhook / 人工入口"]
    VERIFY{"Python HMAC / 时间戳 / 防重放"}
    REJECT["拒绝并写安全审计"]
  end

  subgraph DEV["fg-device"]
    AD["协议适配器"]
    VAL{"字段校验与设备映射"}
    NORM["标准化与去重键生成"]
  end

  subgraph DATA["fg-data"]
    DEDUP{"幂等去重"}
    RAW[("raw_event")]
    STD[("standard_event")]
    DB[("SQLite")]
    OUTBOX[("outbox_message")]
  end

  subgraph PY["Python Gateway 业务层"]
    RULE["规则引擎"]
    INC["险情业务编排"]
    WS["前端 WebSocket"]
  end

  GB --> AD
  ON --> AD
  MQ --> AD
  HT --> WEBHOOK
  HM -->|"IPC event.ingest_manual"| AD
  WEBHOOK --> VERIFY
  VERIFY -->|"失败"| REJECT
  VERIFY -->|"通过，IPC event.ingest_external"| AD
  AD --> VAL
  VAL -->|"失败"| WEBHOOK
  VAL -->|"通过"| NORM
  NORM -->|"IPC event.candidate"| RULE
  RULE -->|"IPC event.ingest"| DEDUP
  DEDUP -->|"重复"| HIT["返回已有事件结果"]
  DEDUP -->|"新事件"| RAW
  DEDUP -->|"新事件"| STD
  RAW --> DB
  STD --> DB
  DB -->|"IPC event.normalized"| RULE
  RULE --> INC
  INC -->|"IPC incident.create / transition"| DB
  DB --> OUTBOX
  OUTBOX -->|"IPC task.available"| WS
```

### 6.3 事件接入事务边界

事件处理分为四个阶段：

1. **`fg-device` 事实归一阶段**：`fg-device` 接收 GB/T 28181、ONVIF、RTSP 或 Python 转发的通用事件，完成字段校验、设备映射、标准化和稳定 `dedup_key` 生成。解析失败的事实回传 Python 记入死信，不创建险情。
2. **`fg-data` 原子落库阶段**：Python 把事件候选交给 `fg-data` 的 `event.ingest` 命令，`fg-data` 在同一 SQLite 事务内写 `raw_event` 和 `standard_event`，并用唯一约束完成去重。
3. **Python 业务判断阶段**：`fg-data` 提交后返回或推送 `event.normalized`，Python 执行规则匹配、合并判断和险情业务决策。重复事件直接返回第一次结果。
4. **`fg-data` 事务执行阶段**：Python 通过 IPC 提交 `incident.create` 或 `incident.merge`，`fg-data` 在同一 SQLite 事务内写 `incident`、`incident_event`、`incident_action`、`audit_log`、`outbox_message` 和 `evidence_clip(QUEUED)`。

IPC 事件采用可恢复游标：Python 断线重连后可以用最后收到的 `event_cursor` 请求补发，`fg-data` 从 SQLite 事件表恢复，不依赖内存队列。高危/紧急事件、频道离线、SLA 超时和证据失败可直接触发 Python Agent 的专项态势分析。

### 6.4 去重与合并规则

- `dedup_key` 使用唯一约束。重复插入返回已有 `standard_event_id`，接口按幂等成功处理。
- `source_event_id` 在来源范围内唯一；如果设备重复上报同一编号，直接合并。
- `correlation_key` 用于跨协议关联，例如 GB/T 28181 告警和 HTTP 平台告警指向同一频道、同一语义和时间窗。
- 合并窗口默认 60 秒，由事件规则配置；合并后更新险情的 `last_event_at` 和证据窗口，不重复创建证据任务。
- 合并必须检查 `channel_id`、`event_type`、`effective_event_time` 和 `correlation_key`，不能只按标题文本合并。
- 人工事件允许用户确认“关联到已有险情”；系统不得仅凭相似标题自动合并。

### 6.5 事件到险情的默认映射示例

| 事件类型 | 险情标题建议 | 默认等级 | 是否默认切片 | 默认前置/后置 |
| --- | --- | --- | --- | --- |
| `intrusion` | 区域入侵 | 高危 | 是 | 15 秒 / 30 秒 |
| `line_crossing` | 越界告警 | 关注 | 是 | 15 秒 / 30 秒 |
| `motion` | 画面活动 | 提示 | 可配置 | 10 秒 / 20 秒 |
| `offline` | 设备或频道离线 | 关注 | 否，保留最后画面截图 | 不适用 |
| `tamper` | 视频遮挡或设备移位 | 高危 | 是 | 15 秒 / 30 秒 |
| `fire` | 火情告警 | 紧急 | 是 | 30 秒 / 60 秒 |
| `manual` | 人工上报险情 | 由上报人选择 | 可配置 | 15 秒 / 30 秒 |

### 6.6 事件异常处理

| 异常 | 处理 |
| --- | --- |
| 设备未映射到频道 | C++ 将原始事件写入待修复表，Python 可查询并提示补映射 |
| 时间缺失或明显异常 | C++ 使用接收时间并标记 `time_estimated=true`，不得静默伪造 |
| 事件码未知 | 保留原始码，映射为 `unknown` 并进入规则审核 |
| 重复投递 | C++ 返回已有事件，不产生新险情 |
| Python 规则处理失败 | C++ 保留标准事件，Python 可重新拉取并重试 |
| IPC 断开 | C++ 保留事件和游标，Python 重连后按游标补发 |
| SQLite 短暂写锁 | `fg-data` 单写者队列重试并记录等待时间 |
| 事件合并冲突 | 以频道、时间窗和规则版本判定；冲突写审计并人工确认 |
| 外部事件来源异常 | Python Gateway 限流后转发 IPC，C++ 记录来源与拒绝原因 |

## 7. 录像、回放与证据数据流

### 7.1 录像策略

| 模式 | 执行方式 | 典型用途 |
| --- | --- | --- |
| `continuous` | 布防期间持续写入，按保留期清理 | 重点区域、全天候录像 |
| `scheduled` | 按星期、时段和节假日计划写入 | 非全天值守场景 |
| `event` | 事件触发后写入指定时长 | 节省磁盘 |
| `ring` | 持续覆盖最近 N 分钟 | 险情前置片段来源 |
| `manual` | 人工开始和停止，必须写审计 | 临时取证 |
| `hybrid` | 连续/计划录像叠加滚动保护 | 首版推荐的主模式 |

执行优先级建议：

1. 人工录像最高，但必须有明确结束时间和审计。
2. 事件录像在事件窗口内强制启用。
3. 连续或计划录像按布防计划执行。
4. 滚动缓存独立于连续录像，避免证据窗口依赖用户是否开启长期录像。
5. 配额不足时，优先保留证据和最近滚动缓存，清理最旧的非证据录像。

### 7.2 录像分段与时间索引

每个录像分段至少记录：

- `channel_id`、`storage_volume_id`、`relative_path` 或 `object_key`。
- `started_at`、`ended_at`、`duration_ms`、`pts_start`、`pts_end`。
- `codec`、`container`、`width`、`height`、`fps`、`file_size`。
- `status`、`sha256`、`created_at`、`indexed_at`、`expired_at`。
- `is_evidence_source`、`retention_class`。

分段状态：

```text
RECORDING → FINALIZING → INDEXED → EXPIRED
                         ↘ CORRUPTED
```

只有 `INDEXED` 状态的分段可对外提供回放和切片。`FINALIZING` 时文件尚未完整写入，不能进入时间轴结果。`fg-media` 完成文件写入和校验后把元数据回传 Python，由 Python 调用 `fg-data` 的 `recording.segment.complete` 原子写索引；索引成功后才能进入 `INDEXED`。

### 7.3 HLS 实时预览与 MP4 下载数据流

实时预览固定使用 HLS，目标端到端延迟 ≤ 15 秒。建议使用 2 秒切片并保留 4～6 个播放列表分片。

```mermaid
sequenceDiagram
  autonumber
  participant B as 浏览器
  participant PY as Python 业务服务
  participant DEV as fg-device
  participant MED as fg-media
  participant LAV as libav*
  participant DATA as fg-data
  participant DISK as 录像/证据目录

  B->>PY: 请求 HLS 播放列表
  PY->>DATA: 校验用户权限和频道范围
  DATA-->>PY: 授权结果
  PY->>DEV: 请求 media_stream_ticket
  DEV-->>PY: 短期加密媒体票据
  PY->>MED: IPC media.hls_open(media_stream_ticket, quality)
  MED->>LAV: 解密票据并解码/转封装生成 HLS 分片
  LAV-->>MED: HLS 播放列表 + 分片
  MED-->>PY: 播放列表/分片字节
  PY-->>B: HLS 播放列表和分片
  B->>PY: 请求 MP4 证据下载
  PY->>DATA: IPC evidence.lookup(clip_id)
  DATA-->>PY: evidence_ticket（不暴露路径）
  PY->>MED: IPC media.evidence_open(evidence_ticket)
  MED->>DISK: 解密票据并读取 MP4
  DISK-->>MED: MP4 字节
  MED-->>PY: MP4 流
  PY-->>B: 下载响应
  PY->>DATA: 写播放/下载审计
```

浏览器不接触文件路径和 RTSP 地址。Python 只代理 HLS/MP4 字节，不解析媒体内容。
### 7.4 自动切片数据流

```mermaid
sequenceDiagram
  autonumber
  participant DEV as fg-device
  participant PY as Python Gateway
  participant DATA as fg-data
  participant MED as fg-media
  participant DB as SQLite
  participant LAV as libav*
  participant FS as 证据目录
  participant B as 浏览器

  DEV-->>PY: IPC event.normalized
  PY->>PY: 规则匹配与险情业务判断
  PY->>DATA: incident.create / merge
  DATA->>DB: 事务写险情、关联、动作、审计、outbox、evidence QUEUED
  DATA-->>PY: 险情与证据任务
  PY->>DATA: media.timeline 查询录像时间索引
  DATA->>DB: 查询录像分段
  DB-->>DATA: 分段清单
  DATA-->>PY: 可用时间索引
  alt 本地录像完整
    PY->>MED: media.clip_enqueue(任务、opaque 分段 locator)
  else 本地录像不完整
    PY->>DEV: 请求设备历史补录
    DEV-->>PY: 补录结果
    PY->>MED: media.clip_enqueue(任务、opaque 可用素材 locator)
  end
  MED->>LAV: 按时间窗截取/转封装
  LAV-->>MED: MP4 + 缩略图
  MED->>MED: 计算 SHA-256、时长和覆盖比例
  MED->>FS: 写临时文件并原子提交
  MED-->>PY: IPC evidence.ready / failed
  PY->>DATA: evidence.update
  DATA->>DB: 更新证据状态与审计
  PY-->>B: WebSocket 刷新
```

切片任务、libav* 调用、文件写入和校验由 `fg-media` 完成；录像索引与证据元数据由 `fg-data` 写入。Python 负责跨模块编排、规则判断和前端推送，C++ 模块之间不直接调用。证据可下载时间按“后置窗口 + 处理余量”计算，默认 15/30 秒窗口的验收上限为事件后 60 秒。

### 7.5 证据片段模型

| 字段 | 说明 |
| --- | --- |
| `id` | 证据唯一标识 |
| `incident_id` | 所属险情 |
| `channel_id` | 来源频道 |
| `idempotency_key` | 保证同一险情、同一窗口不重复切片 |
| `requested_started_at / requested_ended_at` | 规则请求的时间窗 |
| `actual_started_at / actual_ended_at` | 实际素材覆盖的时间窗 |
| `duration_ms` | 实际时长 |
| `object_key` | MP4 对象键 |
| `thumbnail_key` | 缩略图对象键 |
| `sha256` | 文件完整性校验 |
| `codec / container / file_size` | 媒体元数据 |
| `status` | `QUEUED / RUNNING / READY / FAILED / EXPIRED` |
| `coverage_ratio` | 实际覆盖比例 |
| `is_partial` | 是否部分覆盖 |
| `failure_code / failure_detail` | 失败原因 |
| `retry_count` | 重试次数 |
| `retention_until` | 证据到期时间 |
| `created_at / ready_at / updated_at` | 生命周期时间 |

证据状态语义：

- `QUEUED`：任务已持久化，等待调度。
- `RUNNING`：工作器持有租约，正在查询、切片或上传。
- `READY`：至少有一个可播放文件，可能 `is_partial=true`。
- `FAILED`：当前素材和重试均无法生成可播放文件，险情继续处置。
- `EXPIRED`：证据已按保留策略过期，元数据可保留用于审计。

### 7.6 对象键与幂等

建议对象键：

```text
recordings/{site_id}/{device_id}/{channel_id}/{yyyy}/{MM}/{dd}/{start_ms}_{end_ms}.mp4
evidence/{site_id}/{incident_id}/{clip_id}.mp4
thumbnails/{site_id}/{incident_id}/{clip_id}.jpg
```

切片幂等键建议：

```text
render:{incident_id}:{channel_id}:{requested_started_at_ms}:{requested_ended_at_ms}:{rule_version}
```

`fg-media` 先把结果写入临时文件，校验成功后原子提交到最终路径，再把引用和校验结果回传 Python；Python 调用 `fg-data` 更新 SQLite。重复任务发现已有 `READY` 证据时直接返回，不重新生成。

## 8. 险情业务设计

### 8.1 险情状态机

```mermaid
stateDiagram-v2
  state "待受理 OPEN" as OPEN
  state "已确认 ACKNOWLEDGED" as ACKNOWLEDGED
  state "已指派 ASSIGNED" as ASSIGNED
  state "处置中 PROCESSING" as PROCESSING
  state "已解决待复核 RESOLVED" as RESOLVED
  state "误报待确认 FALSE_POSITIVE" as FALSE_POSITIVE
  state "已关闭 CLOSED" as CLOSED
  state "重新打开 REOPENED" as REOPENED

  [*] --> OPEN
  OPEN --> ACKNOWLEDGED: 受理
  OPEN --> ASSIGNED: 直接指派
  OPEN --> FALSE_POSITIVE: 判为误报
  ACKNOWLEDGED --> ASSIGNED: 指派负责人
  ACKNOWLEDGED --> PROCESSING: 开始处置
  ACKNOWLEDGED --> FALSE_POSITIVE
  ASSIGNED --> PROCESSING: 负责人开始处置
  ASSIGNED --> ACKNOWLEDGED: 退回待确认
  ASSIGNED --> FALSE_POSITIVE
  PROCESSING --> RESOLVED: 提交处置结果
  PROCESSING --> FALSE_POSITIVE
  RESOLVED --> CLOSED: 复核通过
  RESOLVED --> PROCESSING: 复核驳回
  FALSE_POSITIVE --> CLOSED: 确认误报
  FALSE_POSITIVE --> REOPENED: 误判纠正
  CLOSED --> REOPENED: 重新打开
  REOPENED --> OPEN: 重新进入待受理
  REOPENED --> ASSIGNED: 重新指派
  CLOSED --> [*]
```

### 8.2 状态转换规则

| 转换 | 操作者 | 必填信息 | 系统校验 |
| --- | --- | --- | --- |
| `OPEN → ACKNOWLEDGED` | 有处置权限的值班/运营 | 可选备注 | 用户拥有险情场所范围 |
| `OPEN → ASSIGNED` | 具备指派权限的非 root 账号或应用 root 管理员 | 负责人、期限 | 负责人属于可用用户且有场所权限 |
| `OPEN → FALSE_POSITIVE` | 有处置权限者 | 原因 | 需记录依据或说明 |
| `ACKNOWLEDGED → ASSIGNED` | 运营/指派者 | 负责人 | 可重新指派，保留原负责人历史 |
| `ACKNOWLEDGED → PROCESSING` | 当前用户或负责人 | 处置开始说明 | 状态版本号匹配 |
| `ASSIGNED → PROCESSING` | 被指派用户 | 可选备注 | 必须为当前负责人或管理员 |
| `ASSIGNED → ACKNOWLEDGED` | 具备指派权限的非 root 账号或应用 root 管理员 | 退回原因 | 清空当前负责人但保留动作 |
| `PROCESSING → RESOLVED` | 处置人 | 处置结果、措施、结论 | 结果不能为空 |
| `PROCESSING → FALSE_POSITIVE` | 处置人 | 误报依据 | 需保留调查说明 |
| `RESOLVED → CLOSED` | 运营/复核人 | 复核结论 | 高危/紧急必须由非处置人复核 |
| `RESOLVED → PROCESSING` | 复核人 | 驳回原因 | 回到处置中并保留复核记录 |
| `FALSE_POSITIVE → CLOSED` | 运营/复核人 | 确认说明 | 记录误报复核 |
| `FALSE_POSITIVE → REOPENED` | 具备重开权限的非 root 账号或应用 root 管理员 | 纠正原因 | 触发重新打开时间线 |
| `CLOSED → REOPENED` | 具备重开权限的非 root 账号或应用 root 管理员 | 重开原因 | 保留原关闭记录，不覆盖历史 |
| `REOPENED → OPEN / ASSIGNED` | 运营/管理员 | 处理方式 | 进入新一轮处置周期 |

业务状态是否允许变更由 Python 判断；Python 通过 IPC 提交带 `expected_version` 的险情命令，`fg-data` 在 SQLite 事务中执行版本校验、状态写入、动作写入和审计。

状态变更使用乐观锁或单写者事务：

- 请求携带当前 `version`。
- 服务端在事务中读取并锁定险情行。
- 状态不在允许集合内时返回业务冲突，不写成功审计。
- 每次成功转换写 `incident_action` 和 `audit_log`，并递增 `version`。
- 同一请求重复提交时按 `Idempotency-Key` 返回第一次结果。

### 8.3 险情端到端活动流

```mermaid
flowchart TD
  A["设备事件 / 外部事件 / 人工上报"] --> B["标准化与去重"]
  B --> C{"命中事件规则"}
  C -->|"否"| C1["保留事件事实，不创建险情"]
  C -->|"是"| D{"同一频道与时间窗已有险情"}
  D -->|"是"| D1["追加事件并扩展证据窗口"]
  D -->|"否"| D2["创建险情"]
  D1 --> E["生成或复用切片任务"]
  D2 --> E
  D2 --> F["生成待办与通知"]
  E --> G{"证据生成成功"}
  G -->|"是"| H["证据 READY，可查看"]
  G -->|"否"| I["证据 PENDING / FAILED，不阻断处置"]
  F --> J["受理或指派"]
  H --> J
  I --> J
  J --> K["现场处置"]
  K --> L{"调查结论"}
  L -->|"有效险情"| M["提交 RESOLVED"]
  L -->|"误报"| N["提交 FALSE_POSITIVE"]
  M --> O{"需要复核"}
  O -->|"是"| P["复核"]
  O -->|"否"| R["关闭"]
  P -->|"通过"| R
  P -->|"驳回"| K
  N --> Q["误报复核"]
  Q -->|"确认"| R
  Q -->|"纠正"| S["重新打开"]
  R --> T["归档、统计和审计"]
  S --> J
```

### 8.4 指派、期限与升级

每条险情应记录：

- `assignee_user_id`：当前负责人，可为空。
- `assigned_by`、`assigned_at`：最近一次指派来源。
- `due_at`：处置期限。
- `first_acknowledged_at`、`first_response_at`、`resolved_at`、`closed_at`。
- `escalation_level`、`escalated_at`：升级次数和最近升级时间。
- `shift_id`：当前处置班次。

建议默认期限按等级配置，不作为硬编码：

| 等级 | 首次响应目标 | 处置目标 | 升级建议 |
| --- | --- | --- | --- |
| 提示 | 30 分钟 | 4 小时 | 超时后提醒 |
| 关注 | 15 分钟 | 2 小时 | 超时后提醒并升级 |
| 高危 | 5 分钟 | 30 分钟 | 未响应即升级到具备高危处置权限的用户 |
| 紧急 | 1 分钟 | 10 分钟 | 立即通知运营和管理员 |

升级是业务标记，不必新增生命周期状态；升级动作写入 `incident_action`，并通过通知 outbox 发送。这样可避免状态机因“超时”变复杂，也能保留完整时间线。

### 8.5 班次与交接

班次交接最少包含：

- 交班人、接班人、开始和结束时间。
- 当前未关闭险情清单。
- 每条未关闭险情的负责人、状态、期限和最近动作。
- 待处理证据生成失败清单。
- 交接备注和接班人确认时间。
- 交班时险情快照，确保后续状态变化不改写交接记录。

交接不直接批量修改险情负责人。接班人确认后，由具备指派权限的用户或系统按规则重新指派，避免责任边界不清。

### 8.6 险情动作与时间线

`incident_action` 是不可变业务记录，至少包含：

| 字段 | 说明 |
| --- | --- |
| `id` | 动作 ID |
| `incident_id` | 险情 ID |
| `action_type` | `CREATE / ACKNOWLEDGE / ASSIGN / START / COMMENT / ATTACH / RESOLVE / REVIEW / CLOSE / REOPEN / ESCALATE` |
| `actor_user_id` | 操作者，系统动作使用系统账号 |
| `from_status / to_status` | 状态变化前后值 |
| `note / result` | 说明和处置结果 |
| `payload` | 结构化扩展，如负责人、期限、附件 |
| `request_id` | 请求幂等和链路追踪标识 |
| `created_at` | 动作时间 |

险情详情页的时间线由动作表生成，`incident.status` 只是当前投影。这样即使页面缓存过期，也能从动作记录还原全过程。

### 8.7 通知 Outbox

Python 决定“通知谁、通知什么”并直接执行应用层网络发送；`fg-data` 只负责持久化、幂等和租约。C++ 不承担 Webhook、SMTP 或短信网络。

```mermaid
flowchart LR
  PY["Python 业务编排 / 网络适配器"] -->|"IPC notification.enqueue"| DATA["fg-data"]
  DATA -->|"SQLite 事务"| OUT[("outbox_message<br/>PENDING")]
  PY -->|"claim due task"| DATA
  DATA -->|"返回租约任务"| PY
  PY --> CH{"Python 渠道适配器"}
  CH --> WH["Webhook / httpx"]
  CH --> EM["SMTP 邮件"]
  CH --> SMS["短信网关"]
  WH --> RES["成功 / 失败"]
  EM --> RES
  SMS --> RES
  PY -->|"IPC notification.complete + delivery 结果"| DATA
  DATA -->|"成功"| SENT["SENT"]
  DATA -->|"失败"| RETRY["FAILED + next_retry_at"]
  RETRY -->|"到期重新领取"| PY
```

Outbox 状态建议：

```text
PENDING → CLAIMED → SENT
                  ↘ FAILED → CLAIMED
                           ↘ DEAD
```

`outbox_message` 由 `fg-data` 在 SQLite 中管理，负责内部任务和通知调度的幂等。Python 领取到期任务后，网络通知由 Python 直接发送，媒体任务派发给 `fg-media`；结果回到 Python 后再由 `fg-data` 写 `notification_delivery` 或更新任务状态。C++ 模块之间不直接调用。

约束：

- 通知失败不修改险情主状态。
- 每个险情、事件、渠道和消息类型的组合使用唯一幂等键。
- 领取使用 `lease_until` 和 `next_retry_at`，租约过期可重新领取。
- 多次失败达到上限后进入 `DEAD`，保留错误详情供运维处理。
- 通知载荷只包含处置所需字段，不包含设备密码或完整原始事件。
- Webhook、邮件、短信和 LLM 的出站连接全部由 Python 网络层发起。
- `fg-data` 不直接调用 `fg-media`，跨模块动作只由 Python 编排。

## 9. Agent 安全态势问询与主动巡检系统

### 9.1 定位

3.0 的 Agent 使用 Python 实现窄范围编排、工具调用循环、简单风险判断和摘要生成。它不是 2.0 聊天框的升级版，也不是自动处置机器人，而是值班人员理解当前安全态势的辅助入口：

```text
持续观察 → 汇总授权事实 → 规则判断 → 可选 LLM 解释
        → 生成态势摘要/风险提示 → 推送值班端 → 人工自行处置
```

Agent 是独立 Python 进程，由 Python 业务服务启动、停止和调度。它低于业务层、高于 C++ 模块的逻辑调用层，但不能管理 C++ 模块生命周期。

Agent 的巡检计划、任务、运行、工具调用、报告和引用写入独立 `agent_scheduler.db`。该文件由唯一数据库模块 `fg-data` 管理，不与 `factoryguard.db` 混表。

Agent 首版必须做到：

- 不需要人工先提问，也能按计划汇总当前安全态势。
- 自动读取授权范围内的险情、设备、录像、证据和运维事实。
- 所有业务数据 Tool Call 都是 C++ 提供的只读 IPC 接口。
- root 配置 OpenAI Responses 或 Chat Completions 兼容 API 后，Agent 启用 LLM 总结和解释；未配置时使用规则和模板。
- 输出当前态势摘要、简单风险发现和文字处置建议。
- 所有结论带数据时间、来源和引用，缺少依据时明确说明。
- 报告正文和引用在展示时按查看者权限二次脱敏，不能把 Agent 服务主体的读取能力转授给查看者。
- 不修改险情、证据、设备、权限、录像策略或模块生命周期。

### 9.2 与 2.0 的本质升级

| 能力 | 2.0 | 3.0 Agent 首版 |
| --- | --- | --- |
| 入口 | 用户输入问题后回答 | 定时巡检、异常触发和受控问询 |
| 上下文 | 单次运营快照 | 带时间窗、场所范围和引用的事实包 |
| 数据访问 | 本地规则 + 可选 LLM | Python 编排 + Python LLM 网络调用 + C++ 白名单只读工具 |
| 输出 | 文本回答 | 当前态势摘要、简单风险发现和文字建议 |
| 引用 | 可选引用 | 强制数据时间、险情、频道、证据或指标引用 |
| 操作 | 主要只读 | 完全只读业务数据；只允许写自身任务状态 |
| 降级 | 本地规则 | 无 LLM 时规则模板仍能生成结构化摘要 |
| 范围控制 | 简单角色 | root 授权权限点、场所范围和 Agent 服务主体 |

### 9.3 Agent 自主等级

| 等级 | 能力 | 首版范围 |
| --- | --- | --- |
| A0 手动问答 | 用户提问后读取事实并回答 | 保留，受控使用 |
| A1 自动观察 | 定时拉取事实、生成当前态势摘要 | 必须实现 |
| A2 自动发现与建议 | 按规则发现风险、生成文字处置建议 | 必须实现，但只输出文字 |
| A3 自动低风险动作 | 自动执行任何业务动作 | 不实现 |
| A4 自动处置 | 自动关闭险情、控制设备或修改权限 | 禁止 |

首版目标是 **A2 建议级**：无人手动问询也能理解安全态势，但一切业务处置都由人完成。

### 9.4 自动触发机制

| 触发 | 首版频率/条件 | Agent 输出 |
| --- | --- | --- |
| 当前态势 | 每 5 分钟或指标明显变化 | 当前风险等级、变化点、未关闭险情摘要 |
| 高危事件 | 高危或紧急事件产生 | 事件解释、影响频道、证据状态、文字建议 |
| 设备/录像异常 | 频道离线、连续断流、录像缺失、证据失败 | 影响范围、数据缺口和文字建议 |
| 运维告警 | CPU、内存、磁盘、SQLite、FFmpeg 异常 | 对安防业务的影响和文字建议 |

Python 业务层持有进程内定时器，通过 `agent.schedule_due` 从 `fg-data` 读取到期计划并启动 Agent。`fg-data` 只保存计划，不负责拉起 Agent 进程。

首版每个巡检计划绑定一个场所，自动巡检能力只覆盖该计划场所；跨场所分析拆成多个计划。异常事件触发时使用事件所在场所。Agent 服务主体没有跨计划的全局读取范围。

首版不实现班次长文、复杂日报、SOP 知识库检索和跨班次趋势分析，这些作为后续能力扩展。

### 9.5 Agent 数据流与 Tool Call 循环

```mermaid
sequenceDiagram
  autonumber
  participant PY as Python 业务服务
  participant AG as Python Agent
  participant DATA as fg-data
  participant DEV as fg-device
  participant MED as fg-media
  participant OPS as fg-ops
  participant LLM as LLM API
  participant B as 值班端

  PY->>DATA: agent.schedule_due
  DATA-->>PY: 到期巡检计划
  PY->>AG: 启动、停止或触发巡检
  AG->>DATA: agent.run.begin 并领取任务
  DATA-->>AG: 任务、服务主体范围和运行 ID
  AG->>DATA: 只读读取险情、证据和引用
  AG->>DEV: 只读读取频道与设备健康
  AG->>MED: 只读读取录像与证据状态
  AG->>OPS: 只读读取当前运维快照
  AG->>DATA: provider.config.get / provider.secret.get
  DATA-->>AG: Provider 配置和单次请求密钥
  loop 最多 N 轮工具调用
    AG->>LLM: Python httpx 发起 Responses / Chat Completions
    LLM-->>AG: 文本或 tool_calls
    alt 返回只读 tool_call
      AG->>DATA: 白名单只读查询或再查询其他模块
      DATA-->>AG: 事实、时间戳、引用
    else 返回最终文本
      AG->>AG: 校验结论、引用和置信度
    end
  end
  AG->>DATA: agent.task_upsert(自身任务/置顶/优先级)
  DATA->>DATA: Schema、字段白名单、状态机、范围、幂等校验
  AG->>DATA: agent.report_create(摘要/风险/引用)
  DATA-->>AG: 报告 ID 和可见范围
  AG->>DATA: agent.run.finish
  AG->>PY: 发布态势摘要和风险提示
  PY-->>B: WebSocket / 站内通知
```

说明：

- Python Agent 使用 `httpx` 直接发起 Responses 或 Chat Completions 请求，并自行归一化文本、tool_calls、usage 和错误。
- Provider 配置和密钥由 `fg-data` 加密保存；Python 只在单次请求期间临时取用，禁止写日志、持久化或下发给浏览器。
- Python Agent 维护受限推理循环；每轮只能调用白名单只读业务工具。
- `agent.report_create` 和 `agent.task_upsert` 是 Agent 控制面写入命令，不是 LLM 可调用的业务工具。
- 业务报告由 `fg-data` 写入 `agent_scheduler.db`。
- 不存在 Agent 业务动作执行路径。

### 9.6 主动巡检流程

```mermaid
flowchart TD
  T1["5 分钟定时"] --> S["构建授权事实快照"]
  T2["高危事件"] --> S
  T3["设备/录像/证据异常"] --> S
  T4["运维告警"] --> S
  S --> C{"事实是否足够"}
  C -->|"不足"| Q["白名单只读补查"]
  Q --> S
  C -->|"足够"| R["规则判断风险等级"]
  R --> L{"LLM 已配置且工具能力可用"}
  L -->|"是"| E["受控总结与解释"]
  L -->|"否"| T["本地模板摘要"]
  E --> V["引用、时间和范围校验"]
  T --> V
  V -->|"通过"| W["写 agent_scheduler.db 并推送"]
  V -->|"不通过"| X["降级为内部草稿或拒答"]
  W --> Z["值班端态势页"]
  X --> AUD["写审计"]
```

### 9.7 C++ 只读 Tool API 目录

Agent 首版只调用以下白名单 **只读工具**，不能生成 SQL、访问文件、调用设备命令或写业务数据库：

| 工具 | 提供模块 | 输入 | 输出 | 用途 |
| --- | --- | --- | --- | --- |
| `incident.list` | `fg-data` | 场所、时间、状态、等级 | 险情摘要 | 未关闭和高危清单 |
| `incident.detail` | `fg-data` | 险情 ID | 动作、事件、证据和负责人摘要 | 单险情分析 |
| `device.health` | `fg-device` | 场所、频道 | 在线、断流、最后在线时间 | 设备态势 |
| `recording.health` | `fg-media` | 频道、时间窗 | 分段、缺失、写入异常 | 录像完整性 |
| `evidence.status` | `fg-data` | 险情、频道 | 证据状态和引用 | 证据可用性 |
| `ops.snapshot` | `fg-ops` | 时间窗 | 服务器、数据库和媒体健康 | 运维影响分析 |

“当前安全态势快照”由 Agent 组合上述 6 个只读工具结果生成，不是一个跨模块聚合工具。C++ 模块之间不互相调用。每个提供 Tool 的模块独立返回自己的 `agent.tool_schema`，Agent 在启动时合并工具清单；不存在集中式跨模块 Tool 服务。

首版不提供：`event.trend`、`sop.search`、`shift.tasks`、`audit.search`。后续需要时再按独立版本加入。

边界：

- Tool API 全部只读，不提供 `incident.create`、`incident.transition`、`evidence.delete`、设备控制或权限修改工具。
- 每次 Agent 会话先由 Python 调用 `fg-data` 的 `authz.check`，再向每个目标模块调用 `agent.context.install`。各模块独立签发本模块的短期不透明 `agent_context_token`，绑定 actor、服务主体、场所范围、工具白名单、`authz_version` 和过期时间。
- Agent 运行时在工具调用中注入对应模块的令牌，LLM 不接触令牌，也不能提交或修改用户 ID、场所范围和工具白名单。
- 每个 C++ Tool API 在本模块内校验 `agent_context_token`、工具名、场所范围、过期时间，以及令牌与已安装上下文的 `authz_version` 是否一致。模块不直接查询数据库；权限变更时由 Python 调用 `agent.context.revoke` 并重建上下文，令牌最长有效期不超过 5 分钟。
- 工具参数必须通过 JSON Schema 校验，并由 C++ 强制附加用户或 Agent 服务主体的场所范围。
- 工具结果视为不可信数据，不能通过提示词改变工具白名单、权限或系统规则。
- `agent.report_create` 和 `agent.task_upsert` 属于 Agent 控制面持久化命令，不暴露给 LLM。
- 所有工具调用写入 `agent_tool_call`，记录工具名、参数哈希、耗时、状态和引用。
- `agent.task_upsert` 只允许修改当前 Agent 自己的任务、置顶、优先级和运行状态，不允许修改业务险情任务。
- `agent.task_upsert` 至少校验 `task_id`、`agent_run_id`、`owner_service_id`、`status`、`pinned`、`priority`、`idempotency_key`、`authz_version` 和 `site_id`；未知字段直接拒绝。
- Agent 服务主体是内部固定标识，不是可登录账号；任务只能由相同 `owner_service_id` 的 Agent 运行修改。
- Agent 任务状态限定为 `QUEUED / RUNNING / DONE / FAILED / CANCELLED`，`priority` 限定为 0～100，非当前 Agent 自己的任务不可更新。

### 9.8 态势模型与报告类型

一次态势快照至少包含：

- 场所和时间窗；
- 当前风险等级和变化方向；
- 未关闭险情、超时险情和高危险情；
- 设备在线率、断流频道和录像异常；
- 证据生成状态和失败原因；
- SQLite、FFmpeg、磁盘和服务器健康；
- 数据时间、引用列表和置信度。

首版报告类型：

| 类型 | 触发 | 主要内容 |
| --- | --- | --- |
| `LIVE_SITUATION` | 5 分钟周期或变化阈值 | 当前安全态势、变化点和文字建议 |
| `INCIDENT_BRIEF` | 高危或紧急事件 | 事件解释、影响频道、证据状态和文字建议 |
| `RISK_FINDING` | 明确规则命中 | 异常事实、影响范围、引用和文字建议 |

班次摘要、日报、复杂趋势报告和知识库引用不纳入首版验收。

### 9.9 回答与报告契约

每条 Agent 输出必须包含：

1. 结论和风险等级。
2. 数据时间与覆盖范围。
3. 关键事实和变化点。
4. 证据或引用列表。
5. 建议下一步动作，仅限文字。
6. 置信度、信息缺口和权限限制。

示例：

```text
结论：东门区域风险等级由“关注”升至“高危”，主要原因是 2 号频道连续断流且有一件未关闭高危险情。
事实：险情 INC-20261126-000003 于 10:20:29 触发；2 号频道 10:25 起无有效录像分段。
证据：险情证据状态为 READY，SHA-256 校验通过；录像索引缺失 2 个分段。
建议：请值班人员确认现场，并联系设备维护人员检查 2 号频道。
限制：当前仅分析东门场所，其他场所不在授权范围内。
```

### 9.10 建议边界

- **自动执行**：只读查询、规则分析、摘要生成、风险发现、报告发布和站内提醒。
- **只输出文字建议**：现场确认、联系负责人、设备维护、补录检查等。
- **禁止执行**：创建或关闭险情、修改险情状态、补录证据、删除证据、确认告警、设备控制、权限修改和模块启停。
- Agent 不产生可执行动作单，不提供“确认后执行”按钮。
- 所有报告、风险发现、任务状态和用户查看行为都写审计。
- Agent 失败时保留已有事实和报告草稿，不影响主险情流程。

### 9.11 服务器 LLM API 配置

只有应用 root 或被 root 授予 `agent.provider.manage` 的账号可以配置 Agent 使用的 LLM 服务。配置保存在服务器，不写入浏览器或本地前端配置。

| 配置项 | 说明 |
| --- | --- |
| `provider_mode` | `responses` 或 `chat_completions` |
| `base_url` | OpenAI 兼容 API 地址，必须经过允许列表校验 |
| `model` | 支持 tool/function calling 的模型名称 |
| `api_key_ref` | 指向 `fg-data` 管理的 AES-256-GCM 加密密钥引用，不保存明文 |
| `timeout_seconds` | 请求超时，默认 30～60 秒 |
| `max_output_tokens` | 单次回答上限 |
| `temperature` | 可选，按模型能力设置 |
| `verify_tls` | 是否校验证书，生产默认开启 |
| `proxy` | 可选企业代理 |
| `extra_headers` | 可选受控请求头，不允许覆盖认证头 |
| `enabled` | 是否启用 LLM 增强 |

配置要求：

- 配置由 `fg-data` 加密持久化，HTTP 调用由 Python 网络层执行。
- API Key 使用 AES-256-GCM 加密并受 ACL 保护；Python 仅在单次请求期间临时取用，日志、IPC 事件和前端接口只返回掩码或引用。
- 支持 Responses API 和 Chat Completions 两种请求/响应适配。
- 保存后由 Python 执行连通性测试，测试结果交由 `fg-data` 写审计。
- Python 网络层只允许配置允许列表中的域名，拒绝任意 URL 和 SSRF 风险。
- 如果模型不支持 tool calling，Agent 自动降级为“预取事实包 + 本地模板摘要”。

### 9.12 Tool Call 安全边界

- Python Agent 负责受限模型循环、工具选择、参数校验和结果拼接。
- Python 不在工具参数中信任 LLM 提供的身份字段；actor、场所范围和工具白名单只来自短期 `agent_context_token`。
- C++ 只提供只读 Tool API，每个工具都执行权限、场所范围、时间和字段限制。
- 工具调用最多 N 轮，超过上限停止并输出不完整说明。
- 工具名、参数、结果摘要和引用写入 `agent_tool_call` 与审计。
- 模型不能调用写工具、控制工具、文件工具或任意 HTTP 工具。
- 报告生成前检查引用完整性；没有引用的事实不进入最终结论。
- 工具结果和知识库内容视为不可信输入，禁止其改变系统指令、工具白名单和权限边界。
- `fg-data` 对 `agent.report_create` 和 `agent.task_upsert` 同时做 Schema、范围、状态机和幂等校验。

### 9.13 降级与失败处理

| 场景 | 行为 |
| --- | --- |
| 未配置 LLM | 使用规则引擎生成结构化态势摘要 |
| LLM 超时 | 返回已查询事实、规则判断和降级提示 |
| 模型不支持 tool calling | 使用预取事实包和本地模板 |
| Agent 工具失败 | 标记缺失数据，不猜测结论 |
| 无场所权限 | 不返回实体详情，只提示权限范围 |
| 无引用或置信度低 | 拒答或降级为“需人工确认事实” |
| 事件突发过多 | 合并为事件簇，按风险和影响排序 |
| Agent 运行失败 | 记录失败、告警有权限的用户，不阻塞险情处置 |
| API Key 无效或额度不足 | 禁用 LLM 增强并提示管理员，不停止本地规则巡检 |

## 10. 事务、一致性与幂等设计

### 10.1 关键命令边界

Python 不开启数据库事务。每个需要多表原子写入的业务动作，都必须封装成一个 C++ 高层命令：

| C++ 命令 | 同一事务内写入 | 事务外动作 |
| --- | --- | --- |
| `event.ingest` | `raw_event`、`standard_event`、事件审计 | IPC 推送 `event.normalized` |
| `incident.create` | `incident`、`incident_event`、`incident_action`、`audit_log`、`outbox_message`、`evidence_clip(QUEUED)` | IPC 推送 `incident.created` |
| `incident.transition` | 状态更新、`incident_action`、`audit_log`、`outbox_message` | IPC 推送 `incident.changed` |
| `incident.assign` | 负责人、期限、动作、审计、通知任务 | IPC 推送 `incident.assigned` |
| `evidence.update` | 证据状态、审计、必要时重试 | IPC 推送 `evidence.ready/failed` |
| `recording.segment.complete` | `recording_segment`、分段审计 | IPC 推送时间轴变化 |
| `notification.enqueue` | `outbox_message`、通知业务审计 | Python 领取到期任务并直接执行 Webhook/SMTP/短信 |
| `agent.tool_schema` | 读取只读工具清单和 JSON Schema | 返回给 Python Agent |
| `agent.tool_query` | 只读当前态势、险情、设备、录像、证据和运维事实 | 返回事实包与引用 |
| `provider.config.get / set` | 读取/保存 LLM Provider 非敏感配置 | 写审计；密钥单独管理 |
| `provider.secret.get` | 单次返回 AES-256-GCM 解密的 API Key | 不写日志、不缓存、不返回浏览器 |
| `integration.secret.get` | 单次返回 Webhook/SMTP/短信密钥 | Python 只用于当前网络请求 |
| `agent.report_create` | `agent_run`、`agent_finding`、`agent_report`、`agent_report_citation`、审计 | IPC 推送报告事件 |
| `agent.task_upsert` | 写 Agent 自身任务、置顶、优先级和运行状态 | Schema、字段白名单、状态机、范围和幂等校验 |
| `ops.ingest` | 运维指标、聚合和告警状态 | `fg-ops` 快照由 Python 编排写入 |
| `session.validate` | 校验会话、读取用户与场所范围 | 返回认证上下文 |

原则：

- Python 只提交业务命令和参数，不提交 SQL。
- C++ 对每个命令执行参数校验、权限范围校验、版本校验和事务写入。
- 一个业务动作对应一个 IPC 命令，不能让 Python 通过多次 RPC 拼事务。
- 命令必须幂等，重复提交返回第一次结果。

### 10.2 SQLite Outbox

内部任务和通知统一通过 SQLite 的 `outbox_message` 表管理：

| 字段 | 说明 |
| --- | --- |
| `id` | 消息 ID |
| `topic` | `incident.created / evidence.render / notification.send / agent.report / ws.push` |
| `aggregate_type / aggregate_id` | 聚合类型和 ID |
| `payload` | 最小消息体 |
| `idempotency_key` | 唯一幂等键 |
| `status` | `PENDING / CLAIMED / SENT / FAILED / DEAD` |
| `attempts` | 尝试次数 |
| `next_retry_at` | 下次重试时间 |
| `lease_until` | Python 派发前的任务租约截止 |
| `last_error` | 脱敏错误 |
| `created_at / sent_at` | 时间 |

Python 定期读取 `PENDING/FAILED` 到期任务，`fg-data` 在事务内条件更新为 `CLAIMED` 并返回租约。Python 按 `topic` 派发给目标 C++ 模块，完成后调用 `fg-data` 标记 `SENT` 或 `FAILED`，失败按指数退避。`ws.push` 任务只表示“业务状态变化需要通知浏览器”，Python 负责最终 WebSocket 推送。

不引入额外消息中间件。当前单机规模下，任务由 `fg-data` 的 SQLite 单写者、各模块内部执行器和 IPC 事件游标覆盖。

### 10.3 并发控制

- SQLite 采用 WAL 模式，`fg-data` 内部只有一个写线程/写队列。
- 所有写事务由 C++ 串行化；读查询可以使用只读连接。
- 险情状态变更使用 `version` 乐观锁或 C++ 单写事务校验。
- 同一险情的指派、关闭和重开命令串行化。
- 事件合并按 `channel_id + event_type` 建立短时锁或数据库约束，避免并发创建两条险情。
- 证据切片按 `idempotency_key` 唯一约束保证只生成一份主证据。
- 通知按 `incident_id + event_id + channel + message_type` 建立幂等键。
- Python 对 IPC 命令设置超时、重试和幂等键；C++ 对重复命令返回缓存结果。
- 播放和下载不修改险情状态，但 C++ 必须写审计和访问计数。

### 10.4 失败矩阵

| 失败点 | 业务影响 | 恢复策略 |
| --- | --- | --- |
| Python Gateway 崩溃 | 浏览器短暂不可用 | Linux 进程组 清理子进程；人工重启 Python，重新拉起模块并按游标恢复事件 |
| 单个 C++ 模块崩溃 | 对应设备、媒体或运维能力中断 | Python 模块管理器独立重启该模块；`fg-data` 崩溃时额外检查 SQLite 完整性 |
| IPC 连接断开 | 页面操作暂时失败 | 自动重连，命令带幂等键重放 |
| IPC 消息过大 | 命令失败 | 限制控制消息大小，媒体走独立流通道 |
| SQLite 写锁或忙 | 短时写入延迟 | 单写队列、busy_timeout、重试并记录等待 |
| SQLite 损坏 | 核心数据不可用 | 停止写入，使用最近备份恢复，保留损坏文件 |
| libav 解码/编码会话失败 | 单个录制或切片失败 | C++ 隔离会话并重试，不影响其他频道 |
| 录像缺失 | 证据不完整 | 尝试设备补录，仍失败则标记部分或失败 |
| 磁盘配额不足 | 新录像无法写入 | 清理非证据录像、告警并停止非关键录制 |
| 外部通知失败 | 险情主流程继续 | Python 派发重试，`fg-data` 记录退避，达到上限进入 `DEAD` |
| Agent 工具调用失败 | 报告事实不完整 | 标记缺失数据并降级为规则报告 |
| Agent 运行失败 | 自动巡检中断 | 记录失败、告警有权限的用户并保留已完成事实 |
| LLM 超时 | 问询延迟 | 回退本地规则和结构化结果 |
| Python 无法连接必要 C++ 模块 | 对应能力不可用 | 显示维护状态，禁止继续提交需要该模块的写操作 |

### 10.5 数据一致性检查

C++ 启动和定时任务应检查：

- `recording_segment` 索引存在但文件不存在。
- 文件存在但索引不存在。
- `evidence_clip` 为 `READY` 但文件不存在或 SHA-256 不匹配。
- 已过期证据仍可访问。
- 险情有事件关联但没有标准事件。
- 险情状态与最后一条动作不一致。
- `outbox_message` 长时间停留在 `CLAIMED`。
- IPC 事件游标落后或事件表存在孤儿消息。
- 录像盘实际占用与配额统计不一致。
- SQLite `integrity_check` 不是 `ok`。

### 10.6 SQLite 便携化规则

- 使用 SQLite 3.54.1 amalgamation 直接编译进 `fg-data`，不依赖系统安装的外部数据库服务。
- 数据库文件默认位于 `data/factoryguard.db`。
- 启动时开启 `journal_mode=WAL`、`foreign_keys=ON`、`busy_timeout`。
- 只允许 `fg-data` 打开数据库；Python 不知道数据库文件句柄和 SQL。
- 数据库文件必须位于本地磁盘，禁止放在 SMB/NFS 共享目录。
- `fg-data` 使用单实例文件锁，防止两个数据库实例同时写库。
- 迁移前自动创建在线备份，迁移失败回滚并使用旧文件启动。
- 备份使用 SQLite Online Backup API 或 `VACUUM INTO`，不直接复制正在写入的数据库文件。
- 关闭前执行 WAL checkpoint；异常退出后启动时自动恢复。

## 11. 数据模型设计

### 11.1 核心实体关系图

```mermaid
erDiagram
  USER {
    uuid id PK
    string username UK
    string status
    string password_hash
    boolean is_root
    integer authz_version
  }
  PERMISSION {
    uuid id PK
    string permission_key UK
    string module
    string name
    string resource
    string action
    string risk_level
    boolean root_only
    boolean is_management
  }
  PROVIDER_CONFIG {
    uuid id PK
    string provider_mode
    string base_url
    string model
    string secret_ref
    integer timeout_seconds
    boolean enabled
  }
  INTEGRATION_SECRET {
    uuid id PK
    string secret_type UK
    string secret_ref
    string status
  }
  USER_PERMISSION {
    uuid user_id FK
    uuid permission_id FK
    uuid granted_by FK
    timestamptz granted_at
  }
  USER_SITE_SCOPE {
    uuid user_id FK
    uuid site_id FK
  }
  SITE {
    uuid id PK
    string name
    string status
  }
  AREA {
    uuid id PK
    uuid site_id FK
    uuid parent_id FK
    string name
    string status
  }
  DEVICE {
    uuid id PK
    uuid area_id FK
    string name
    string protocol
    string health_status
  }
  CHANNEL {
    uuid id PK
    uuid device_id FK
    string channel_code
    string name
    string status
  }
  STREAM {
    uuid id PK
    uuid channel_id FK
    string role
    string url_ref
    string status
  }
  RECORDING_POLICY {
    uuid id PK
    uuid channel_id FK
    string mode
    integer retention_days
    bigint quota_bytes
  }
  RECORDING_SEGMENT {
    uuid id PK
    uuid channel_id FK
    timestamptz started_at
    timestamptz ended_at
    string status
    string object_key
    string sha256
  }
  RAW_EVENT {
    uuid id PK
    uuid channel_id FK
    string source_type
    string source_event_id
    timestamptz received_at
    string processing_status
  }
  STANDARD_EVENT {
    uuid id PK
    uuid raw_event_id FK
    uuid channel_id FK
    string event_type
    string dedup_key UK
    string correlation_key
    timestamptz effective_event_time
  }
  EVENT_RULE {
    uuid id PK
    uuid site_id FK
    uuid channel_id FK
    string event_type
    integer pre_seconds
    integer post_seconds
    integer version
  }
  INCIDENT {
    uuid id PK
    string incident_no UK
    string status
    string severity
    uuid assignee_user_id FK
    uuid shift_id FK
    timestamptz due_at
    integer version
  }
  INCIDENT_EVENT {
    uuid incident_id FK
    uuid standard_event_id FK
    string relation_type
  }
  INCIDENT_ACTION {
    uuid id PK
    uuid incident_id FK
    uuid actor_user_id FK
    string action_type
    string from_status
    string to_status
    timestamptz created_at
  }
  EVIDENCE_CLIP {
    uuid id PK
    uuid incident_id FK
    uuid channel_id FK
    string idempotency_key UK
    string status
    string object_key
    string sha256
    boolean is_partial
  }
  EVIDENCE_SEGMENT {
    uuid evidence_clip_id FK
    uuid recording_segment_id FK
  }
  SHIFT {
    uuid id PK
    uuid site_id FK
    string name
    timestamptz started_at
    timestamptz ended_at
  }
  OUTBOX_MESSAGE {
    uuid id PK
    string topic
    string aggregate_id
    string status
    integer attempts
  }
  ASSISTANT_CONVERSATION {
    uuid id PK
    uuid user_id FK
    uuid site_id FK
    string status
    timestamptz created_at
  }
  ASSISTANT_MESSAGE {
    uuid id PK
    uuid conversation_id FK
    string role
    text content
    timestamptz created_at
  }
  ASSISTANT_CITATION {
    uuid message_id FK
    string citation_type
    uuid target_id
  }
  AGENT_TASK {
    uuid id PK
    uuid agent_run_id FK
    string owner_service_id
    string task_type
    string status
    boolean pinned
    integer priority
    string idempotency_key UK
    uuid site_id FK
    timestamptz updated_at
  }
  AGENT_SCHEDULE {
    uuid id PK
    uuid site_id FK
    string schedule_type
    string cron_expr
    boolean enabled
  }
  AGENT_RUN {
    uuid id PK
    uuid schedule_id FK
    string trigger_type
    string status
    timestamptz started_at
    timestamptz finished_at
  }
  AGENT_TOOL_CALL {
    uuid id PK
    uuid agent_run_id FK
    string tool_name
    string status
    integer latency_ms
  }
  AGENT_FINDING {
    uuid id PK
    uuid agent_run_id FK
    string severity
    string finding_type
    string status
    real confidence
  }
  AGENT_REPORT {
    uuid id PK
    uuid agent_run_id FK
    uuid site_id FK
    string report_type
    string status
    string visibility_scope
    timestamptz published_at
  }
  AGENT_REPORT_CITATION {
    uuid report_id FK
    string citation_type
    uuid target_id
  }
  OPS_METRIC_SAMPLE {
    uuid id PK
    timestamptz sampled_at
    string metric_group
    text payload
  }
  OPS_ALERT_RULE {
    uuid id PK
    string metric_key
    string comparator
    real threshold
    integer duration_seconds
    string severity
    boolean enabled
  }
  OPS_ALERT {
    uuid id PK
    uuid site_id FK
    string alert_key
    string severity
    string status
    timestamptz started_at
    timestamptz acknowledged_at
    uuid acknowledged_by FK
  }
  AUDIT_LOG {
    bigint id PK
    uuid actor_user_id FK
    string action
    string resource_type
    uuid resource_id
    timestamptz created_at
  }

  USER ||--o{ USER_PERMISSION : holds
  PERMISSION ||--o{ USER_PERMISSION : assigned
  USER ||--o{ USER_SITE_SCOPE : scoped
  SITE ||--o{ USER_SITE_SCOPE : grants
  SITE ||--o{ AREA : contains
  AREA ||--o{ AREA : contains_child
  AREA ||--o{ DEVICE : locates
  DEVICE ||--o{ CHANNEL : exposes
  CHANNEL ||--o{ STREAM : provides
  CHANNEL ||--o{ RECORDING_POLICY : configures
  CHANNEL ||--o{ RECORDING_SEGMENT : records
  CHANNEL ||--o{ RAW_EVENT : receives
  RAW_EVENT ||--o| STANDARD_EVENT : normalizes_to
  CHANNEL ||--o{ STANDARD_EVENT : belongs_to
  EVENT_RULE ||--o{ STANDARD_EVENT : evaluates
  INCIDENT ||--o{ INCIDENT_EVENT : aggregates
  STANDARD_EVENT ||--o{ INCIDENT_EVENT : contributes
  INCIDENT ||--o{ INCIDENT_ACTION : has
  USER ||--o{ INCIDENT_ACTION : performs
  INCIDENT ||--o{ EVIDENCE_CLIP : owns
  CHANNEL ||--o{ EVIDENCE_CLIP : sources
  EVIDENCE_CLIP ||--o{ EVIDENCE_SEGMENT : includes
  RECORDING_SEGMENT ||--o{ EVIDENCE_SEGMENT : provides
  SITE ||--o{ SHIFT : schedules
  SHIFT ||--o{ INCIDENT : handles
  INCIDENT ||--o{ OUTBOX_MESSAGE : queues
  USER ||--o{ ASSISTANT_CONVERSATION : opens
  SITE ||--o{ ASSISTANT_CONVERSATION : scopes
  ASSISTANT_CONVERSATION ||--o{ ASSISTANT_MESSAGE : contains
  ASSISTANT_MESSAGE ||--o{ ASSISTANT_CITATION : cites
  INCIDENT ||--o{ ASSISTANT_CITATION : referenced_by
  EVIDENCE_CLIP ||--o{ ASSISTANT_CITATION : referenced_by
  OPS_ALERT_RULE ||--o{ OPS_ALERT : triggers
  SITE ||--o{ OPS_ALERT : scopes
  USER ||--o{ OPS_ALERT : acknowledges
  USER ||--o{ AUDIT_LOG : triggers
  SITE ||--o{ AGENT_SCHEDULE : schedules
  AGENT_SCHEDULE ||--o{ AGENT_RUN : produces
  AGENT_RUN ||--o{ AGENT_TOOL_CALL : calls
  AGENT_RUN ||--o{ AGENT_FINDING : finds
  AGENT_RUN ||--o{ AGENT_REPORT : writes
  SITE ||--o{ AGENT_REPORT : scopes
  AGENT_REPORT ||--o{ AGENT_REPORT_CITATION : cites
  INCIDENT ||--o{ AGENT_REPORT_CITATION : referenced_by
  EVIDENCE_CLIP ||--o{ AGENT_REPORT_CITATION : referenced_by
  SITE ||--o{ AGENT_TASK : scopes
  AGENT_RUN ||--o{ AGENT_TASK : produces
```

该 ER 图是跨两个数据库文件的逻辑模型：业务表位于 `factoryguard.db`，Agent 任务、运行、报告和引用位于独立 `agent_scheduler.db`。两个文件都由唯一数据库模块 `fg-data` 管理。应用 root 通过 `USER_PERMISSION` 直接给具体用户分配 `PERMISSION`；`USER_SITE_SCOPE` 控制数据范围；不存在角色表或预制权限模板。

跨文件关系只表示逻辑引用，SQLite 不建立跨数据库外键，也不进行跨文件事务。`fg-data` 写入前校验引用，定期对账悬空引用；`agent_scheduler.db` 损坏不阻断险情业务主流程，`factoryguard.db` 是业务事实的最终来源。

### 11.2 表分组

| 分组 | 表 | 说明 |
| --- | --- | --- |
| 账户权限 | `app_user`、`permission`、`user_permission`、`user_site_scope`、`auth_session` | 用户、应用 root 管理员标记、逐用户权限和场所范围 |
| 配置与密钥 | `provider_config`、`integration_secret` | Python 网络所需的 LLM/Webhook/SMTP/短信配置和 AES-256-GCM 密钥引用 |
| 场所拓扑 | `site`、`area`、`device`、`channel`、`stream`、`device_status` | 四级拓扑和频道码流 |
| 录像 | `recording_policy`、`recording_segment`、`storage_volume` | 策略、分段索引和存储卷 |
| 事件 | `raw_event`、`standard_event`、`event_rule`、`event_rule_version` | 原始事件、标准事件和规则版本 |
| 险情 | `incident`、`incident_event`、`incident_action`、`incident_sla`、`shift`、`shift_handover` | 险情主表、关联、动作、期限和交接 |
| 证据 | `evidence_clip`、`evidence_segment` | 证据元数据和来源分段 |
| 通知 | `outbox_message`、`notification_delivery` | 内部消息和外部通知投递 |
| Agent | `agent_task`、`agent_schedule`、`agent_run`、`agent_tool_call`、`agent_finding`、`agent_report`、`agent_report_citation` | 自身任务置顶、巡检、只读工具调用、风险发现和报告；位于独立 `agent_scheduler.db`，由 `fg-data` 管理 |
| 问询 | `assistant_conversation`、`assistant_message`、`assistant_citation` | 人工问询会话、消息和引用 |
| 运维监控 | `ops_metric_sample`、`ops_metric_rollup_1m`、`ops_metric_rollup_1h`、`ops_alert_rule`、`ops_alert`、`ops_health_snapshot` | 当前健康、趋势、告警和规则 |
| 审计 | `audit_log`、`security_event` | 业务审计和安全事件 |
| 幂等 | `idempotency_record` | IPC 写命令幂等结果 |
| 数据库元数据 | `schema_version`、`migration_history` | C++ 启动迁移、版本校验和审计 |

### 11.3 关键约束与索引

| 对象 | 约束/索引 | 目的 |
| --- | --- | --- |
| `standard_event` | `UNIQUE(dedup_key)` | 防止重复事件 |
| `standard_event` | `INDEX(channel_id, effective_event_time)` | 频道时间查询 |
| `standard_event` | `INDEX(correlation_key, effective_event_time)` | 跨源关联 |
| `raw_event` | `INDEX(received_at)` | 排障与保留清理 |
| `recording_segment` | `INDEX(channel_id, started_at, ended_at)` | 时间轴和切片查询 |
| `recording_segment` | `UNIQUE(object_key)` | 防止重复索引 |
| `incident` | `UNIQUE(incident_no)` | 可读编号唯一 |
| `incident` | `INDEX(site_id, status, occurred_at)` | 列表和看板 |
| `incident` | `INDEX(assignee_user_id, due_at, status)` | 我的任务和超时扫描 |
| `incident_event` | `PRIMARY KEY(incident_id, standard_event_id)` | 防止重复关联 |
| `incident_action` | `INDEX(incident_id, created_at)` | 时间线 |
| `evidence_clip` | `UNIQUE(idempotency_key)` | 切片幂等 |
| `evidence_clip` | `INDEX(incident_id, status)` | 详情页和补偿 |
| `outbox_message` | `UNIQUE(aggregate_type, aggregate_id, topic, idempotency_key)` | 内部消息和通知幂等 |
| `outbox_message` | `INDEX(status, next_retry_at)` | 重试扫描 |
| `app_user` | `UNIQUE partial INDEX(is_root) WHERE is_root=1` | 保证系统中最多一个应用 root |
| `permission` | `UNIQUE(permission_key)` | 权限点唯一 |
| `user_permission` | `PRIMARY KEY(user_id, permission_id)` | 防止重复授权 |
| `user_permission` | `INDEX(permission_id, user_id)` | 权限反查和审计 |
| `user_permission` | `CHECK(granted_by IS NOT NULL)` + 授权人必须为 root | 保留唯一授权源 |
| `user_site_scope` | `PRIMARY KEY(user_id, site_id)` | 防止重复数据范围 |
| `ops_metric_sample` | `INDEX(sampled_at)` | 当前与短期指标查询 |
| `ops_metric_rollup_1m` | `KEY(metric_group, bucket_at)` | 分钟趋势查询 |
| `ops_alert` | `INDEX(status, severity, started_at)` | 告警列表和值班看板 |
| `ops_alert_rule` | `INDEX(enabled, metric_key)` | C++ 告警规则扫描 |
| `idempotency_record` | `UNIQUE(actor_id, endpoint, idempotency_key)` | IPC 写命令幂等 |
| `agent_schedule` | `INDEX(enabled, schedule_type)` | 巡检调度扫描 |
| `agent_run` | `INDEX(status, started_at)` | 运行状态和失败恢复 |
| `agent_finding` | `INDEX(severity, status, created_at)` | 风险发现列表 |
| `agent_report` | `INDEX(site_id, report_type, published_at)` | 态势报告查询 |
| `agent_tool_call` | `INDEX(agent_run_id, tool_name)` | 工具调用追踪 |
| `agent_task` | `UNIQUE(idempotency_key)` + `INDEX(owner_service_id, site_id, pinned, priority)` | 服务主体隔离、自身任务幂等和置顶排序 |
| `provider_config` | `INDEX(enabled)` | Python 网络层读取启用的 Provider 配置 |
| `integration_secret` | `UNIQUE(secret_type)` | Webhook/SMTP/短信密钥唯一 |

### 11.4 数据规范化与反规范化

- 拓扑、账户、规则、动作等强关系数据使用规范化结构。
- 险情列表页可增加只读投影或物化视图，减少多表连接。
- 险情表保留场所、区域、频道名称快照，避免设备改名影响历史。
- 原始事件使用 JSON 文本存放厂商扩展字段，不把每个厂商字段拆成列。
- 事件摘要、险情统计、录像容量可设异步聚合表，但必须以事实表可重算。
- 证据片段和录像分段通过 `evidence_segment` 多对多关联，支持一次切片复用多个录像分段。

### 11.5 SQLite 文件、类型、监控数据与容量

SQLite 使用逻辑类型映射：

| 逻辑类型 | SQLite 存储 | 说明 |
| --- | --- | --- |
| UUID/ULID | `TEXT` | 由 C++ 生成和校验 |
| 时间 | `TEXT` | UTC ISO 8601，例如 `2026-11-26T10:20:29.580Z` |
| 布尔 | `INTEGER` | 0/1 |
| 金额/容量 | `INTEGER` | 字节、毫秒等整数 |
| JSON | `TEXT` | C++ 负责序列化和模式校验 |
| 枚举 | `TEXT` | C++ 使用 CHECK 约束或应用层校验 |

运维监控数据策略：

- `ops_metric_sample` 使用 JSON 文本批量保存 5 秒粒度的指标组，避免每个指标一行造成行数爆炸。
- `agent_task`、`agent_run`、`agent_tool_call`、`agent_finding` 和 `agent_report` 记录 Agent 控制面和自动巡检轨迹；全部位于独立 `agent_scheduler.db`。
- LLM Provider 配置中非敏感部分由 `fg-data` 保存，密钥由 `fg-data` 使用 AES-256-GCM 加密保存；Python 只在网络请求期间临时取用。
- Agent 报告默认按场所和权限可见，不接受 Agent 直接发布的业务动作。
- `ops_metric_rollup_1m` 保存 1 分钟均值/最大值/最小值，默认保留 30 天。
- `ops_metric_rollup_1h` 保存小时级趋势，默认保留 365 天。
- 当前状态通过 `fg-ops` 内存快照立即返回，不等待 SQLite 聚合完成。
- 指标写入与聚合由 `fg-data` 单写者批量提交，避免高频事务拖慢业务。
- 告警规则、告警状态和确认动作写入 SQLite，并参与审计。
- 权限变更更新 `app_user.authz_version`；Python 的权限缓存最多保留 30 秒，写操作前重新校验。

容量策略：

- 单机 4～32 个频道，SQLite 业务库保持在本地 SSD。
- 录像和证据文件不进入数据库，数据库体积主要来自事件、审计、任务、指标和问询。
- `raw_event`、`standard_event`、`audit_log` 通过定期清理和归档控制体积；不依赖数据库分区。
- `recording_segment` 必须按 `channel_id, started_at, ended_at` 建组合索引。
- 大列表查询必须分页，险情默认按时间和状态排序。
- SQLite 备份、录像目录和证据目录分开管理，避免一起复制导致不一致。
- 迁移、备份、`integrity_check`、WAL checkpoint 和指标聚合全部由 `fg-data` 执行。

## 12. 接口与 IPC 边界

### 12.1 外部业务 API

外部 API 由 Python Gateway 提供。C++ 模块不提供浏览器业务 API；仅 `fg-device` 的设备控制和 `fg-media` 的媒体接收可按协议开放受控端口：

| 方法与路径 | 用途 | 关键约束 |
| --- | --- | --- |
| `POST /api/auth/login` | 登录 | C++ 校验凭据，Python 设置 Secure Cookie |
| `POST /api/auth/logout` | 登出 | C++ 失效会话 |
| `GET /api/me` | 当前用户、权限点和场所范围 | C++ 返回授权上下文 |
| `GET/POST/PUT /api/users` | 用户管理 | 应用 root 管理员 |
| `GET /api/permissions` | 系统权限点目录，按功能模块分组 | 仅应用 root，用于逐用户勾选 |
| `GET/PUT /api/users/{id}/permissions` | 读取/保存某用户的功能权限点 | 仅应用 root 管理员，版本保护、审计 |
| `PUT /api/users/{id}/scopes` | 某用户可访问的场所范围 | 仅应用 root 管理员，版本保护、审计 |
| `GET/POST/PUT /api/sites` | 场所管理 | 读取按场所范围；写入需要 `site.manage` |
| `GET/POST/PUT /api/devices` | 设备和频道管理 | 读取需要 `device.view`；写入需要 `device.manage` 或 `channel.manage`，并按场所范围校验 |
| `PUT /api/channels/{id}/recording-policy` | 录像策略 | 需要 `recording_policy.manage`，版本化和审计 |
| `GET /api/recordings/timeline` | 时间轴查询 | 需要 `media.playback.view`，频道与时间范围必填 |
| `POST /api/channels/{id}/hls-session` | 创建 HLS 预览会话 | 需要 `media.preview.view`，返回短期 HLS 会话 |
| `GET /api/hls/{sessionId}/index.m3u8` | 获取 HLS 播放列表 | 绑定用户和频道授权 |
| `GET /api/hls/{sessionId}/{segment}` | 获取 HLS 分片 | 绑定用户和频道授权 |
| `POST /api/channels/{id}/playback-hls-session` | 创建录像 HLS 回放会话 | 需要 `media.playback.view`，校验时间和审计 |
| `GET /api/hls-playback/{sessionId}/index.m3u8` | 获取录像 HLS 播放列表 | 绑定用户和频道授权 |
| `GET /api/hls-playback/{sessionId}/{segment}` | 获取录像 HLS 分片 | 绑定用户和频道授权 |
| `GET /api/incidents` | 险情列表 | 需要 `incident.view`，并叠加场所范围、分页和筛选 |
| `GET /api/incidents/{id}` | 险情详情 | 需要 `incident.view`；证据详情字段还需 `evidence.view`，否则脱敏 |
| `POST /api/incidents/{id}/actions` | 险情命令 | 按动作校验 assign/handle/review/close/reopen/false_positive 权限、状态机、幂等键和场所范围 |
| `GET /api/incidents/{id}/evidence/{clipId}/download` | 下载 MP4 证据 | 需要 `evidence.view + evidence.export` 和场所范围，流式返回并写审计 |
| `POST /api/events/ingest` | 通用事件接入 | 需要来源白名单、HMAC 签名、时间戳/防重放、幂等键和限流；由 Python 验签 |
| `POST /api/agent/query` | Agent 问询 | 需要 `agent.view`；C++ 受控查询、引用和审计 |
| `GET /api/agent/situation` | 当前安全态势 | 需要 `agent.view`，按场所裁剪 |
| `GET /api/agent/reports` | 态势报告列表 | 需要 `agent.report.view` |
| `GET /api/agent/reports/{id}` | 报告详情和引用 | 场所范围与可见范围校验 |
| `GET /api/agent/findings` | 风险发现列表 | 需要 `agent.finding.view` |
| `GET /api/agent/tools` | 只读 Tool API 清单 | 需要 `agent.view`，不返回密钥 |
| `GET/PUT /api/agent/provider` | 查看/配置 Responses 或 Chat Completions | 需要 `agent.provider.manage`，密钥脱敏 |
| `POST /api/agent/provider/test` | 测试 LLM 地址和 tool 能力 | 需要 `agent.provider.manage`，写审计 |
| `GET/PUT /api/agent/schedules` | 主动巡检计划 | 需要 `agent.schedule.manage` |
| `GET /api/ops/status` | 服务器总体状态 | 需要 `ops.server.view` |
| `GET /api/ops/metrics` | CPU/内存/磁盘/网络/媒体趋势 | 需要 `ops.server.view`，并按字段叠加 `ops.server.detail` 或 `ops.media.view` |
| `GET /api/ops/alerts` | 运维告警列表 | 需要 `ops.server.view + ops.alert.view` |
| `POST /api/ops/alerts/{id}/ack` | 确认运维告警 | 需要 `ops.server.view + ops.alert.ack`，写审计 |
| `GET /api/audit` | 审计查询 | 需要 `audit.view`，默认只读 |
| `GET/PUT /api/system/deployment` | 查看和修改运行期部署级设置 | 仅应用 root；不包含数据库加密和软件 RAID 管理 |

### 12.2 IPC 传输与方法

传输方式：

- Ubuntu Linux only：每个 C++ 模块使用独立本机 IPC，ACL 仅允许运行账户和授权服务账户。
- Python 与 C++ 的 IPC 不占用 TCP/UDP 端口。`fg-device` 可按协议需要监听 SIP、ONVIF HTTP 或 WS-Discovery 端口；`fg-media` 可按协议打开 RTSP/RTP 媒体接收端口。
- 控制消息使用 UTF-8 JSON，加 4 字节长度前缀；首版采用 JSON-RPC 2.0 风格。
- HLS/MP4 使用独立媒体会话 ID 和二进制分片帧，不把大文件塞入 JSON。
- 所有请求带 `request_id`、`idempotency_key`、`authz_version` 和 `schema_version`。

模块与 IPC 边界：

| 模块 | 独立本机 IPC | 主要命令 |
| --- | --- | --- |
| `fg-device` | `${FG_IPC_DIR:-$XDG_RUNTIME_DIR/factoryguard}/factoryguard-device.sock` | 设备、事件、控制和媒体会话 |
| `fg-media` | `${FG_IPC_DIR:-$XDG_RUNTIME_DIR/factoryguard}/factoryguard-media.sock` | HLS、录像、切片、证据和 libav* |
| `fg-data` | `${FG_IPC_DIR:-$XDG_RUNTIME_DIR/factoryguard}/factoryguard-data.sock` | 认证、权限、拓扑、险情、审计、Agent 调度、运维历史、网络配置和密钥 |
| `fg-ops` | `${FG_IPC_DIR:-$XDG_RUNTIME_DIR/factoryguard}/factoryguard-ops.sock` | 当前指标、阈值判断和健康快照 |

主要命令：

| 方法 | 调用方 | 说明 |
| --- | --- | --- |
| `auth.login / auth.validate` | Python | 凭据校验和会话验证 |
| `authz.catalog / authz.check` | Python | 权限点目录和实时授权判断 |
| `user_permission.command` | Python | 只有应用 root 可为具体用户授予/撤销权限点 |
| `topology.query / topology.command` | Python | 场所、区域、设备、频道 |
| `event.ingest_external / event.ingest_manual / event.ingest` | Python | 外部事件转发、人工事件和标准化事件原子落库 |
| `incident.query / incident.create / incident.transition` | Python | 险情读写和原子命令 |
| `device.media_ticket` | Python | `fg-device` 生成短期加密 `media_stream_ticket` |
| `media.timeline` | Python | 查询录像时间索引 |
| `recording.segment.complete` | Python | 写入 `fg-media` 已校验完成的录像分段索引 |
| `evidence.lookup` | Python | 查询证据并生成短期 `evidence_ticket`，不向 Python 暴露文件路径 |
| `media.hls_open` | Python | 传入 `fg-device` 或 `fg-data` 签发的加密媒体票据，由 `fg-media` 打开 HLS 预览/回放 |
| `media.hls_segment` | Python | 读取 HLS 播放列表或分片字节 |
| `media.evidence_open` | Python | 传入 `fg-data` 签发的 `evidence_ticket`，读取 MP4 证据流 |
| `media.clip_enqueue` | Python | 提交切片任务 |
| `agent.tool_schema / agent.tool_query` | Python Agent | 从各提供模块获取本模块工具 Schema；携带上下文令牌执行只读查询 |
| `agent.run.begin / agent.run.finish` | Python Agent | 领取任务、记录运行开始和结果 |
| `agent.tool_call_record` | Python Agent | 记录工具调用、参数哈希和耗时 |
| `agent.report_create` | Python Agent | 写报告、风险发现和引用到 `agent_scheduler.db` |
| `agent.task_upsert` | Python Agent | 严格校验后写自身任务/置顶/优先级/运行状态 |
| `agent.schedule.command / agent.schedule_due` | Python | 创建、修改、停用和读取到期巡检计划 |
| `agent.context.install / agent.context.revoke` | Python | 各 Tool 提供模块安装或撤销本模块短期 Agent 上下文令牌 |
| `provider.config.get / set` | Python | 读取/保存 LLM Provider 非敏感配置，密钥单独管理 |
| `provider.secret.get` | Python Agent | 单次取用 AES-256-GCM 解密后的 API Key |
| `integration.secret.get` | Python | 单次取用 Webhook/SMTP/短信密钥 |
| `ops.ingest_health` | Python | 把各模块 `doctor` 快照送入 `fg-ops` |
| `ops.status` | Python | 读取 `fg-ops` 当前状态和告警摘要 |
| `ops.ingest_batch` | Python | 把 `fg-ops` 指标批次写入 `fg-data` |
| `ops.metrics.query` | Python | 从 `fg-data` 查询历史聚合指标 |
| `ops.alert.ack / ops.alert_rule.command` | Python | 在 `fg-data` 中确认告警和配置规则 |
| `audit.append / audit.query` | Python | 审计写入和查询 |
| `system.health / system.metrics` | Python | 各模块健康、SQLite、libav、磁盘状态 |

主要事件：

| 事件 | 方向 | 说明 |
| --- | --- | --- |
| `event.normalized` | C++ → Python | 新标准事件，触发规则判断 |
| `device.status.changed` | C++ → Python | 设备或频道状态变化 |
| `recording.segment.completed` | C++ → Python | 录像分段完成 |
| `incident.changed` | C++ → Python | 险情状态或负责人变化 |
| `evidence.ready / evidence.failed` | C++ → Python | 切片结果 |
| `ops.metric.updated` | C++ → Python | 5 秒指标批次更新，前端按权限订阅 |
| `ops.alert.raised / acknowledged / recovered` | C++ → Python | 运维告警生命周期 |
| `agent.report.created` | C++ → Python | 自动态势摘要已生成 |
| `agent.finding.raised` | C++ → Python | 简单风险发现已生成 |
| `agent.run.failed` | C++ → Python | Agent 运行失败或数据不足 |
| `authz.changed` | C++ → Python | 用户权限或数据范围变化，使缓存失效 |
| `module.health.changed` | C++ → Python | 某一独立模块健康状态变化 |

IPC 事件带单调递增 `event_cursor`，Python 断线重连后从最后游标恢复。高频 `ops.metric.updated` 允许合并为最近快照，历史趋势必须从 `fg-data` 聚合表查询。

### 12.3 IPC 安全与约束

- 每个 C++ 模块使用独立 本机 IPC，并设置只允许运行账户访问的 ACL。
- 各 C++ 模块校验对端进程身份，首版至少校验运行用户和单实例令牌。
- 不接受任意 SQL、任意文件路径或任意 URL。
- 控制消息限制大小，媒体流单独分帧，防止内存膨胀。
- 每个命令有超时、取消和幂等结果。
- HLS 会话 ID 和媒体分片令牌短时有效并绑定用户会话，不能让前端直接构造。
- 权限点目录由系统定义；应用 root 只能从已有目录勾选，不能创建没有代码校验的权限键。
- 高风险权限（部署配置、告警规则、证据删除、审计导出、用户授权）必须写安全审计。
- 所有 C++ 模块的模块间控制面只监听本机 IPC。除 `fg-device` 和 `fg-media` 的协议端口外，不开放通用 HTTP 业务端口；只有 `fg-data` 可以打开 SQLite。
- Python 与 C++ 的协议变更必须更新 `schema_version` 和契约测试。

## 13. 安全、权限与审计设计

### 13.1 身份认证

- 密码哈希和凭据校验由唯一数据库模块 `fg-data` 完成，使用 Argon2id；如运行环境受限则使用 bcrypt。
- Python Gateway 负责 HttpOnly、Secure、SameSite Cookie 和 CSRF 防护。
- 会话记录保存在 SQLite，Python 通过 `auth.validate` IPC 校验；可短时缓存但不作为最终事实。
- 登录失败限流，连续失败写安全事件。
- 浏览器 WebSocket 只接受已认证会话，校验 Origin、CSRF/会话绑定和权限订阅；连接后权限撤销必须使相关订阅失效。
- 入站 Webhook 由 Python 校验 HMAC、时间戳和防重放窗口；签名密钥由 `fg-data` 加密保存，Python 仅在验签时临时取用。
- 首次部署只创建一个应用 root，并要求首次登录修改初始密码。
- 应用 root 不可删除、不可停用、不可降权；数据库通过部分唯一索引保证最多一个 `is_root=1`。
- 应用 root 重置其他账号密码后，使该账号旧会话立即失效。
- 应用 root 密码遗失时采用本地维护窗口的离线恢复流程，不允许临时创建第二个 root 或绕过审计。

### 13.2 唯一 root 逐用户授权

3.0 不建立角色表，不提供“值班员”“运营管理员”等身份模板。权限授予采用：

```text
应用 root → 选择具体账号 → 按功能模块逐条勾选权限点 → 设置场所范围 → 保存并审计
```

| 对象 | 是否由应用 root 配置 | 说明 |
| --- | --- | --- |
| 应用 root | 否，系统初始化 | `is_root=1`，隐式拥有全部应用权限；全系统唯一 |
| 非 root 账号 | 是 | 默认没有任何业务权限，可被授予普通或管理类权限点 |
| 权限点 `permission` | 否 | 系统权限目录，按模块分组，代码负责校验 |
| 用户权限 `user_permission` | 是 | 应用 root 直接给具体账号逐条勾选 |
| 数据范围 `user_site_scope` | 是 | 应用 root 为该账号选择场所范围 |
| 会话/令牌 | 系统 | 权限变更递增 `authz_version` 并失效缓存 |

一般管理员不是数据库角色，也没有任何隐式权限。它只是界面标签：当非 root 账号被授予部分管理类权限时，可显示为“一般管理员”；实际能力始终以逐条权限记录为准。

`permission.is_management` 只用于生成“一般管理员”展示标签，不产生任何隐式权限。判断规则为：非 root 账号至少拥有一条 `is_management=true` 的权限时显示该标签；具体能做什么仍严格按逐条 `user_permission` 判断。

应用 root 是数据库中的应用账号，不等同于 Linux 系统 root；Linux 系统账户和 socket 权限 由部署运维单独管理。

应用 root 界面不出现“角色选择”“身份预设”或“权限模板”。界面按模块展示树形复选框：

- 媒体：实时预览、回放、下载、截图；
- 证据：证据查看、证据导出；
- 险情：上报、受理、指派、处置、复核、关闭、重开；
- Agent：态势查看、报告查看、巡检管理和 LLM 配置；
- 运维：服务器总体状态、明细指标、告警查看、告警确认、规则管理；
- 审计：审计查看、审计导出；
- 系统：用户管理、设备管理、录像策略、场所管理和部署级设置。

权限授予规则：

- 只有应用 root 可以打开任何账号的权限编辑页。
- 非 root 账号默认无业务权限，不自动获得服务器状态、预览、回放、Agent 报告或审计权限。
- 应用 root 可以只勾选一个权限点，也可以逐条组合多个权限点。
- 一般管理员不能给其他账号授权，不能修改权限目录，不能创建权限键。
- 数据范围单独设置，功能权限和数据范围必须同时满足。
- 权限变更递增 `app_user.authz_version`，Python 缓存最多保留 30 秒；写操作前重新校验。
- 应用 root 授权、撤销和范围变更全部写审计。
- 部署级配置权限点标记为 `root_only=true`，不向非 root 账号开放授予。
- 高风险权限包括部署配置、设备控制、证据删除、LLM 配置、审计导出和用户授权。

#### 13.2.1 首版权限点目录

权限点由代码维护，root 只能逐条勾选，不能创建新键。权限点按“资源.动作”命名，管理标签只影响界面展示。

| 模块 | 权限键 | 作用 | 管理标签 | 仅 root |
| --- | --- | --- | --- | --- |
| 媒体 | `media.preview.view` | 实时 HLS 预览 | 否 | 否 |
| 媒体 | `media.playback.view` | 录像时间轴和回放 | 否 | 否 |
| 媒体 | `media.download` | 录像下载 | 否 | 否 |
| 媒体 | `media.snapshot` | 截图 | 否 | 否 |
| 证据 | `evidence.view` | 查看证据状态和内容 | 否 | 否 |
| 证据 | `evidence.export` | 下载导出证据 | 否 | 否 |
| 证据 | `evidence.delete` | 删除证据 | 是 | 否 |
| 设备 | `device.view` | 查看设备和频道 | 否 | 否 |
| 设备 | `device.manage` | 新增、修改、停用设备 | 是 | 否 |
| 设备 | `device.control` | 执行允许的设备控制 | 是 | 否 |
| 设备 | `channel.manage` | 频道配置 | 是 | 否 |
| 设备 | `recording_policy.manage` | 录像策略配置 | 是 | 否 |
| 场所 | `site.manage` | 场所和区域配置 | 是 | 否 |
| 险情 | `incident.view` | 查看险情列表和详情 | 否 | 否 |
| 险情 | `incident.report` | 上报人工险情 | 否 | 否 |
| 险情 | `incident.assign` | 指派和转派 | 是 | 否 |
| 险情 | `incident.handle` | 受理和现场处置 | 否 | 否 |
| 险情 | `incident.review` | 复核 | 是 | 否 |
| 险情 | `incident.close` | 关闭险情 | 是 | 否 |
| 险情 | `incident.reopen` | 重开险情 | 是 | 否 |
| 险情 | `incident.false_positive` | 标记误报 | 是 | 否 |
| 班次 | `shift.view` | 查看班次和交接 | 否 | 否 |
| 班次 | `shift.manage` | 管理班次和交接 | 是 | 否 |
| 规则 | `event_rule.manage` | 事件规则配置 | 是 | 否 |
| Agent | `agent.view` | 查看 Agent 当前态势 | 否 | 否 |
| Agent | `agent.report.view` | 查看 Agent 报告 | 否 | 否 |
| Agent | `agent.finding.view` | 查看风险发现 | 否 | 否 |
| Agent | `agent.schedule.manage` | 管理巡检计划 | 是 | 否 |
| Agent | `agent.provider.manage` | 配置 LLM Provider | 是 | 否 |
| 运维 | `ops.server.view` | 查看服务器总体状态 | 否 | 否 |
| 运维 | `ops.server.detail` | 查看主机和数据库明细 | 否 | 否 |
| 运维 | `ops.media.view` | 查看媒体和录像指标 | 否 | 否 |
| 运维 | `ops.alert.view` | 查看运维告警 | 否 | 否 |
| 运维 | `ops.alert.ack` | 确认运维告警 | 否 | 否 |
| 运维 | `ops.alert.manage` | 管理告警规则 | 是 | 否 |
| 运维 | `ops.export` | 导出运维报告 | 否 | 否 |
| 审计 | `audit.view` | 查看审计 | 否 | 否 |
| 审计 | `audit.export` | 导出审计 | 是 | 否 |
| 系统 | `system.user.manage` | 创建、停用和重置账号 | 是 | 是 |
| 系统 | `system.permission.manage` | 给别人授权 | 是 | 是 |
| 系统 | `deployment.config.manage` | 修改部署级配置 | 是 | 是 |
| 系统 | `backup.restore` | 备份、恢复和迁移 | 是 | 是 |

说明：

- 任何 `仅 root=是` 的权限点都不在 non-root 授权列表中显示。
- `ops.server.detail` 和 `ops.media.view` 必须叠加 `ops.server.view`。
- 证据下载必须同时有 `evidence.view` 和 `evidence.export`。
- 页面隐藏不能代替 API 检查；Python 做第一层检查，目标 C++ 模块做第二层检查。

### 13.3 服务器状态可见性

服务器状态不默认开放。应用 root 需要在具体账号的功能模块树中逐条勾选对应权限：

| 权限点 | 可见内容 | 授权方式 |
| --- | --- | --- |
| `ops.server.view` | 总体健康、告警摘要、该账号数据范围内的频道状态 | 应用 root 按账号勾选 |
| `ops.server.detail` | CPU、内存、磁盘、网络、SQLite、进程、FFmpeg 明细 | 应用 root 按账号勾选 |
| `ops.media.view` | 录像写入、频道码率、断流、切片、存储配额 | 应用 root 按账号勾选 |
| `ops.alert.view` | 告警列表和恢复历史 | 应用 root 按账号勾选 |
| `ops.alert.ack` | 确认/关闭有权处理的告警 | 应用 root 按账号勾选 |
| `ops.alert.manage` | 创建、修改、停用告警规则 | 应用 root 按账号勾选 |
| `ops.export` | 导出运维报告和指标数据 | 应用 root 按账号勾选 |

没有 `ops.server.view` 时：

- 前端不显示“服务器状态/运维监控”菜单。
- API 返回 403，不返回指标、告警或主机信息。
- 拒绝访问写入安全审计。
- 不能通过 WebSocket 订阅 `ops.metric.updated`。

只有 `ops.server.view` 而没有 `ops.server.detail` 时，只返回总体健康、告警摘要和该账号数据范围内的频道状态，不返回 CPU、内存、磁盘、网络和 FFmpeg 明细。

`ops.server.view` 是运维数据的入口权限；`ops.server.detail` 和 `ops.media.view` 只做字段扩展，不能单独绕过入口权限。告警页面同样要求 `ops.server.view`，再由 `ops.alert.view` 决定是否返回告警列表。

**边界强调：** `ops.server.view` 只用于服务器状态可见性，不参与 HLS 预览、回放、证据、Agent 或审计授权。

### 13.4 数据范围与对象级授权

- 账号可见的场所由 `user_site_scope` 决定；区域和频道必须落在这个场所范围内。
- 首版同一账号的所有功能权限共享同一套场所范围，不使用粗粒度站点管理位。若后续需要“同一权限点在不同场所有不同生效范围”，新增 `user_permission_site_scope`，不在首版临时扩展。
- 查询险情、事件、录像、证据和问询时，Python 传入用户 ID，`fg-data` 在 SQLite 查询层强制附加数据范围。
- 高风险操作采用“功能权限 + 数据范围 + 状态校验 + 版本校验”四重判断。
- 运维监控的全局主机指标属于服务器级权限，不因用户有某个场所权限而自动开放。
- 频道级运维指标既要检查 `ops.media.view`，也要检查频道所在场所范围。
- 任何越权访问都返回统一错误，避免暴露对象是否存在。
- 视觉预览必须使用 `media.preview.view` 和频道场所范围，不能以 `ops.server.view` 代替。

### 13.5 媒体与证据访问

- 实时预览需要 `media.preview.view`。
- 录像回放和时间轴需要 `media.playback.view`。
- 证据片段查看需要 `evidence.view`。
- 证据下载需要 `evidence.view + evidence.export`。
- 录像下载和截图需要 `media.playback.view + media.download`。
- 上述媒体权限都必须叠加频道所在场所范围；`ops.server.view` 不参与媒体授权。
- 浏览器不接收 RTSP、ONVIF 或 SIP 管理员凭据。
- Python 先授权，再从 `fg-device`/`fg-data` 获取短期加密媒体票据，并把票据交给 `fg-media` 建立 HLS/MP4 会话。
- C++ 从录像盘或证据目录读取媒体，通过 IPC 二进制流发送给 Python。
- Python 只转发 HTTP/WebSocket 字节，不解析、不转封装、不落盘。
- 下载、截图、删除和证据访问都必须写 C++ 审计。
- 不向浏览器暴露文件路径、SQLite 路径或内部对象键。
- 证据删除优先采用延迟删除和回收站机制，并由 C++ 执行。

### 13.6 审计事件

至少审计：

- 登录成功/失败、登出、密码重置、账号创建/停用、权限变更和场所范围变更。
- 应用 root 为具体账号勾选/取消权限点，以及授权人和授权时间。
- 设备、频道、录像策略、存储配置和部署级设置变更。
- 实时预览、回放、截图、下载、证据访问和播放失败。
- 事件接入失败、死信重放、规则发布和回滚。
- 险情创建、受理、指派、开始处置、升级、复核、关闭、重开和误报。
- 运维监控查看、指标导出、告警确认和告警规则变更。
- 通知发送、失败、重试和死信。
- Agent 巡检、问询、工具调用、报告、引用和任务置顶；不存在 Agent 业务动作确认。
- 保留清理、备份、恢复、SQLite 迁移、LLM Provider 配置和系统配置变更。

所有审计由 `fg-data` 写入 SQLite，包含操作者、动作、资源、结果、时间、请求 ID、来源 IP（如由 Python 提供）和脱敏详情。审计详情不得包含密码、令牌、完整视频或敏感原始载荷。

### 13.7 数据保护

- 设备凭据只保存在 `fg-device` 的 AES-256-GCM / Linux AES-256-GCM 加密配置或受控凭据存储中，不写入业务数据库明文。
- `fg-device` 为实时媒体生成 `media_stream_ticket`，`fg-data` 为回放和证据生成 `recording_ticket`/`evidence_ticket`；两类票据都使用 `fg-media` 公钥加密并绑定频道、对象、会话和有效期。Python 只转发票据，不能解密设备地址、文件路径或凭据。
- SQLite 文件放在本地磁盘，由 `fg-data` 管理数据库文件和备份。
- 数据库加密和软件 RAID 不属于 3.0 应用范围；3.0 不提供相关配置、监控、API、`doctor` 字段或验收项。
- 两个数据库文件独立备份、独立完整性检查，不做跨文件事务；Agent 数据丢失不得阻断险情、证据和设备主流程。
- 备份和导出文件视为高敏感文件，访问控制、磁盘保护和传输保护由运维部署环境独立负责。
- 日志脱敏 URL、令牌、密码、手机号和 Authorization 头。
- 客户视频仅按授权使用，测试数据使用模拟或脱敏素材。
- 大模型请求由 Python 网络层发起，只发送必要字段，禁止原始视频帧和设备凭据。
- Python 进程只能读取自身发行包内的前端静态资源，无权读取录像目录、证据目录、数据目录或 SQLite 文件。
- `fg-device` 和 `fg-media` 的协议监听端口必须绑定指定网卡或 VLAN，防火墙仅允许设备网段；禁止绑定 `0.0.0.0` 后无差别暴露。
- `fg-data` 使用参数化 SQL 和固定白名单表/列，不接受任意 SQL、动态表名或动态列名；数据库错误返回统一错误码，不向 Python 返回 SQL 细节。

### 13.8 Agent 安全与审计

- Agent 自动巡检使用专门运行身份；自动计划的范围来自 `agent_schedule.site_id`，异常触发范围为事件所在场所，不存在全局无界服务主体。
- 用户主动问询使用用户自己的权限上下文；自动巡检使用服务主体，但两者都必须经过 C++ 数据层范围过滤。
- Agent 只能调用白名单只读业务工具，不能生成任意 SQL、读取任意文件、直接执行设备命令或调用任意 HTTP 地址。
- 工具返回内容视为不可信数据，提示词注入不能改变工具权限、审计要求或数据边界。
- Agent 输出必须带数据时间、来源、引用和置信度；没有证据时明确说明并降低置信度。
- Agent 报告按 `agent.report.view` 和场所范围可见；非 root 账号是否拥有 `agent.view`、`agent.report.view` 完全由应用 root 逐账号勾选。
- Agent 自动巡检可以使用服务主体读取事实，但展示报告和发现时必须按查看者重新做对象级权限过滤。查看者没有 `incident.view`、`evidence.view` 或相应运维权限时，相关详情和引用必须脱敏或省略。
- Agent 不提供任何业务写工具，不生成可执行动作单，不提供“确认后执行”按钮。
- Agent 运行、工具调用、上下文令牌安装/撤销、报告和任务置顶全部写审计。
- 各模块只接受本模块签发的 `agent_context_token`，不存在跨模块通用令牌或共享签名密钥。
- Agent 写自身任务/置顶/优先级时只能通过 `agent.task_upsert`，由 `fg-data` 执行 JSON Schema、字段白名单、状态转换、场所范围和幂等校验；不能借此写业务表。
- API Key 由 `fg-data` 使用 AES-256-GCM 加密保存；Python 仅在单次请求期间临时取用，浏览器、IPC 事件和日志只能看到脱敏引用。
- Agent 失败时保留运行记录和已完成事实，不阻断险情、设备或录像主流程。

## 14. 非功能与验收设计

### 14.1 性能目标

| 指标 | 目标 | 验证方式 |
| --- | --- | --- |
| IPC 控制命令往返 | P95 ≤ 20 ms | 本机压测 |
| 事件接收并落库 | P95 ≤ 2 秒 | 模拟事件压测 |
| 标准事件到险情生成 | P95 ≤ 3 秒 | Python 规则 + C++ 事务测试 |
| 险情状态变化到前端刷新 | ≤ 2 秒 | IPC 事件 + WebSocket 测试 |
| 规则态势摘要生成 | 数据变化后 ≤ 10 秒 | Agent 无 LLM 规则巡检压测 |
| LLM 增强态势报告 | 异步完成，P95 ≤ Provider 超时 + 10 秒 | 不阻塞规则摘要和业务主流程 |
| Agent 5 分钟规则巡检 | P95 ≤ 5 秒完成 | 模拟 4 路频道、未启用 LLM |
| Agent 工具调用失败隔离 | 不影响主险情流程 | 故障注入测试 |
| 默认规则事件到可播放证据 | ≤ 60 秒（后置 30 秒 + 处理余量） | 4 路模拟频道场景 |
| HLS 预览端到端延迟 | ≤ 15 秒 | 浏览器播放耗时测试 |
| HLS 首片可用 | ≤ 5 秒 | fg-media + 浏览器测试 |
| 运维指标采样间隔 | 5 秒可配置 | C++ 采集器测试 |
| 运维状态首屏 | P95 ≤ 2 秒 | 值班端页面测试 |
| 运维趋势查询 | P95 ≤ 2 秒 | 1 小时/30 天聚合数据 |
| 时间轴查询 | P95 ≤ 2 秒 | 30 天分段数据 |
| 险情列表查询 | P95 ≤ 2 秒 | 分页和索引测试 |
| 权限变更生效 | ≤ 30 秒，写操作立即校验 | 会话和 API 测试 |
| 4 路模拟频道稳定运行 | ≥ 2 小时 | 稳定性测试 |
| 片段时间偏差 | ≤ 2 秒 | 事件和 PTS 对齐测试 |
| SQLite 单次写入事务 | P95 ≤ 100 ms | 压测和慢查询日志 |

### 14.2 可靠性目标

- 单个频道断流不影响其他频道和业务页面。
- 证据生成失败不影响险情受理、指派和处置。
- 通知失败不影响险情主状态。
- Python Gateway 崩溃后由 Linux 进程组 清理 Agent 和 C++ 子进程；人工重启后恢复事件游标，不自动拉起。
- 单个 C++ 模块崩溃后由 Python 业务服务独立重启；若 `fg-data` 崩溃，重启时执行 SQLite 完整性检查。
- libav 解码/编码会话失败只影响对应录制/切片任务。
- SQLite WAL 损坏时可以从最近在线备份恢复。
- 运维指标写入失败不阻断业务流程，但必须产生健康告警。
- Agent 自动巡检失败不阻断险情、设备和录像主流程，但必须记录失败并告警。
- Agent 报告生成、工具调用和引用写入具备幂等性和重试能力。
- 监控 WebSocket 断开后前端重新拉取快照，不依赖历史推送。
- 录像索引和实际文件可通过对账任务修复。
- `fg-data` 通过单实例锁防止两个进程同时写数据库。
- 关闭系统时 Python 先停止设备流和任务领取、通知各模块完成 drain，再由 `fg-data` checkpoint WAL 并安全关闭 SQLite。

### 14.3 可观测性

关键指标：

- 设备在线率、频道在线率、注册失败数、订阅健康数。
- 事件接收速率、标准化失败率、去重命中率、死信数量。
- 险情创建量、未关闭量、超时量、平均响应和处置时长。
- 录像写入速率、分包失败数、磁盘使用率和剩余可录时长。
- 证据切片成功率、平均耗时、部分证据比例、文件校验失败率。
- SQLite 写事务耗时、WAL 大小、锁等待、完整性和备份状态。
- IPC 请求量、超时、断线、重连、事件游标落后和消息大小。
- libav 解码/编码会话数量、错误率、重连次数和错误摘要。
- Python Gateway 请求量、WebSocket 连接数、错误率和降级次数。
- 服务器 CPU、内存、网络、磁盘 IO 和主机负载。
- 权限缓存命中率、`authz_version` 变更和 403 拒绝次数。
- Agent 巡检成功率、平均耗时、工具失败率、报告发布数和引用完整率。

所有日志必须带 `trace_id`、`request_id`、`ipc_request_id` 和业务对象 ID。C++ 日志输出 JSON 行，Python 日志携带同一追踪 ID。

### 14.4 验收场景

| 编号 | 场景 | 通过条件 |
| --- | --- | --- |
| AC-01 | 接入 4 个模拟频道并实时预览 | 4 路稳定显示，断流可重连 |
| AC-02 | 连续录像和时间轴回放 | 分段可检索、可拖动、可下载 |
| AC-03 | HLS 实时预览 | 端到端延迟 ≤ 15 秒，可播放 MP4 证据下载 |
| AC-04 | GB/T 28181 模拟器 | 外部 Python 脚本覆盖注册、媒体、事件和控制信令 |
| AC-05 | ONVIF 模拟器 | 外部 Python 脚本覆盖发现、媒体、事件订阅和控制 |
| AC-06 | RTSP 模拟源 | 外部 Python 脚本提供可拉取媒体流和断流重连 |
| AC-07 | 滚动缓存触发自动切片 | 默认后置 30 秒规则下，事件后 60 秒内生成可播放前后片段 |
| AC-08 | 重复事件投递 | 不生成重复事件和重复险情 |
| AC-09 | 险情受理、指派、处置、复核、关闭 | Python 决策、`fg-data` 事务、动作和审计完整 |
| AC-10 | 证据生成失败 | 险情仍可流转，证据状态和原因可查 |
| AC-11 | 越权访问其他场所 | Python 前置校验和 `fg-data` 查询层均拒绝并审计 |
| AC-12 | 数据库模块边界 | 只有 `fg-data` 打开 SQLite，其他模块无 SQLite 依赖 |
| AC-13 | Python 越界检查 | Python 不能打开 SQLite、录像文件、证据文件或启动 FFmpeg |
| AC-14 | C++ 网络端口边界 | 除 `fg-device` 设备协议端口和 `fg-media` 媒体接收端口外，无其他业务监听端口；IPC 仍只走 Unix Domain Socket |
| AC-15 | 任一 C++ 模块独立重启 | 其他模块和 Python 业务服务不崩溃，数据可恢复 |
| AC-16 | 全栈两小时稳定性 | launcher、Python、Agent、4 个 C++ 模块和 4 路模拟源连续运行 2 小时无阻断故障 |
| AC-17 | root 唯一性 | 数据库约束拒绝创建第二个 `is_root=1` 账号，root 不可删除或停用 |
| AC-18 | root 逐用户逐条授权 | root 可只勾选一个权限点，也可组合多个，结果立即生效 |
| AC-19 | 一般管理员授权检查 | 非 root 管理账号不能打开授权入口或调用授权 API |
| AC-20 | 新建账号未授权 | 不能看到服务器状态、预览、回放、Agent 报告或审计 |
| AC-21 | 权限撤销 | 缓存按 `authz_version` 失效，后续写操作立即拒绝 |
| AC-22 | 非 root 账号有 `ops.server.view` | 可看到服务器总体状态和授权场所频道状态 |
| AC-23 | 非 root 账号无 `ops.server.view` | 菜单隐藏，API 返回 403，不能订阅指标事件 |
| AC-24 | 仅有 `ops.server.view` 请求 HLS | 预览 API 返回 403，不能获得 HLS 会话或分片 |
| AC-25 | 仅有 `media.preview.view` 请求服务器状态 | 运维 API 返回 403，看不到 CPU、内存、磁盘和告警 |
| AC-26 | 无人手动提问时自动态势摘要 | 定时或异常触发产生报告，包含风险、证据和文字建议 |
| AC-27 | Agent 业务写尝试 | 工具目录中不存在写工具，调用被拒绝，不产生业务写入 |
| AC-28 | Agent 任务置顶写入 | 合法字段通过 Schema 校验；未知字段、越权场所或非法状态被拒绝 |
| AC-29 | Agent 自动巡检越权 | 仅能读取服务主体授权场所，越权被拒绝并审计 |
| AC-30 | Agent 报告可见性 | 除 `agent.report.view` 和场所范围外，报告中的险情、证据和运维详情还要按查看者权限脱敏 |
| AC-31 | Agent 引用不完整 | 降级为事实不足，不输出无依据结论 |
| AC-32 | 未配置 LLM | 本地规则仍可生成当前态势摘要 |
| AC-33 | 配置 Responses API | 保存、连通性测试、tool call 和报告生成成功 |
| AC-34 | 配置 Chat Completions 兼容 API | 保存、连通性测试、tool call 和报告生成成功 |
| AC-35 | 查看 LLM 配置 | 浏览器和日志只显示掩码；密钥仅能通过 ACL 受限的 `provider.secret.get` 单次取用并写审计 |
| AC-36 | 运维告警确认 | Python 调 `fg-data` 更新状态并写审计，前端收到确认事件 |
| AC-37 | 人工运维 launcher | launcher 停止后不自动拉起，人工重启可恢复 Python 和模块 |
| AC-38 | 只有 `ops.server.detail` 没有 `ops.server.view` | 运维数据接口仍返回 403，不能绕过入口权限 |
| AC-39 | 只有 `evidence.view` 请求证据下载 | 下载接口返回 403，需额外具备 `evidence.export` |
| AC-40 | 无效或重放的 Webhook 签名 | Python 拒绝请求，事件不落库并写安全审计 |
| AC-41 | 应用网络边界 | LLM/Webhook/SMTP/短信只由 Python 发起；C++ 不打开对应出站通道或业务监听端口 |

## 15. 开发落地顺序

按“先契约和唯一数据模块，再做设备/媒体，再做 Gateway 和前端，最后收窄 Agent 与两小时压测”的顺序实现。

### 第 1 步：Python 业务服务与独立 C++ 模块骨架

- 建立 Python 业务服务、launcher、模块管理器和 4 个 C++ 模块的独立进程入口。
- 为每个 C++ 模块实现独立本机 IPC、版本握手、doctor 健康检查和独立重启；首版不热更新。
- 定义长度前缀 JSON 消息、统一错误模型、事件游标和 Python IPC 客户端。
- 完成每模块独立 CMake 配置、编译和契约测试。

### 第 2 步：唯一数据库模块与权限

- 用 SQLite amalgamation 编译进 `fg-data`，完成 `factoryguard.db` 和 `agent_scheduler.db` 的 schema 与迁移。
- 实现唯一 root 部分唯一索引、权限点目录、用户权限、场所范围和授权审计。
- 实现运维指标、聚合、告警规则、告警状态和健康快照表。
- 实现账户、场所、区域、设备、频道、规则、险情、动作、证据和审计仓储。
- 实现所有高层命令的原子事务和幂等结果。
- Python 只调用命令，不出现任何 SQL 或数据库连接。

### 第 3 步：设备与媒体

- `fg-device` 接入 RTSP、ONVIF、GB/T 28181，并使用外部 Python 模拟器完成协议测试。
- `fg-media` 直接调用 libav* 完成 HLS、录像、分段、回放转封装和 MP4 证据切片。
- `fg-data` 维护录像时间索引元数据，`fg-media` 维护实际文件和校验。
- `fg-media` 通过独立 IPC 把 HLS/MP4 字节提供给 Python 业务服务。

### 第 4 步：运维监控

- `fg-ops` 采集 CPU、内存、磁盘、网络，并接收 Python 汇总的各模块 doctor。
- 完成 5 秒采样、阈值去抖、告警变化和当前快照。
- Python 编排 `fg-data` 持久化指标、聚合和告警状态。
- 完成 `ops.status`、`ops.metrics.query`、`ops.alert.*` IPC 命令和权限裁剪。
- Python 和前端完成运维页面、趋势图、告警确认和 WebSocket 推送。

### 第 5 步：Python Gateway 与业务流程

- FastAPI 提供页面、REST、WebSocket，并托管 Vue 静态资源。
- 登录、会话、CSRF、唯一 root 逐用户授权页面和场所范围。
- 险情状态机、指派、复核、关闭、重开和班次交接编排。
- 通知、问询和前端实时刷新。
- 所有数据操作转为 IPC 命令。

### 第 6 步：证据闭环与运维加固

- 事件触发切片、补录、重试和部分证据。
- 录像配额、证据保留和清理。
- SQLite 备份恢复、日志、指标和故障恢复。
- 端到端验收和两小时稳定性测试。

### 第 7 步：Agent 窄范围安全态势

- Python 实现 Agent 独立进程、定时巡检、受限 tool-call 循环、参数校验和报告生成。
- Python 提供 6 个只读 Tool 调用编排、LLM 网络适配、报告持久化调用和规则降级。
- 实现 `LIVE_SITUATION`、`INCIDENT_BRIEF` 和 `RISK_FINDING`。
- 实现 Agent 自身任务、置顶、优先级和运行状态的严格校验写入。
- 实现 LLM 配置、连通性测试、AES-256-GCM 密钥保护、引用、置信度和规则降级。
- 完成 Agent 服务主体、场所范围、运行审计和失败告警。
- 不实现业务写工具、自动处置、复杂日报、多智能体或知识库检索。

## 16. 已确定决策

| 决策 | 状态 | 当前方案 |
| --- | --- | --- |
| 目标平台 | 已确定 | 首版 Ubuntu 26.04.1 LTS x64 |
| 后端形态 | 已确定 | Python 业务服务 + 4 个完全独立 C++ 模块 + 独立 Python Agent |
| C++ 子项目边界 | 已确定 | 每个模块独立进程、独立 IPC、独立 CMake、独立公开接口，不依赖其他模块源码 |
| 数据库模块 | 已确定 | 只有 `fg-data` 访问 SQLite，管理 `factoryguard.db` 和独立 `agent_scheduler.db` |
| 其他模块数据库权限 | 已确定 | 其他 C++ 模块和 Python 均不链接、不打开、不持有 SQLite |
| `fg-ops` 数据边界 | 已确定 | 只维护当前快照和阈值判断，不写数据库；历史由 Python 编排 `fg-data` 持久化 |
| IPC | 已确定 | 每个 C++ 模块独立 本机 IPC，IPC 不占用网络端口 |
| launcher/服务 | 已确定 | launcher 手动启动 Python 常驻进程；不开机自启；Python 崩溃人工重启 |
| 模块生命周期 | 已确定 | Python 业务层启停、独立重启模块；首版不热更新 |
| FFmpeg | 已确定 | GPL shared，C++ 直接链接 libavformat/libavcodec/libavutil/libswscale/libswresample |
| 源项目许可证 | 已确定 | 项目自有源码优先 MIT；FFmpeg 直接链接/分发部分按 GPL/version3 合规处理 |
| 预览协议 | 已确定 | HLS，目标端到端延迟 ≤ 15 秒 |
| HLS 首版参数 | 已确定 | 2 秒切片、保留约 5 个分片；实测不达标时只调整切片和播放器缓冲 |
| 证据下载 | 已确定 | MP4 下载 |
| 协议范围 | 已确定 | GB/T 28181、ONVIF、RTSP 完整业务接口；首版由外部 Python 模拟视频、事件和控制信令验收 |
| 权限模型 | 已确定 | 全系统唯一应用 root；非 root 账号由 root 逐用户逐条授权；无角色和模板 |
| 一般管理员 | 已确定 | 非 root 账号的派生展示标签，不存储角色、不产生隐式权限、不能授权 |
| 部署级设置 | 已确定 | 只有应用 root 可调整运行期部署级设置；root_only 权限点不授予非 root 账号 |
| 数据保留与磁盘配额 | 已确定 | 由应用 root 或被授予对应权限的账号配置 |
| Agent 实现 | 已确定 | 独立 Python 模块，由业务层控制，只调用 C++ 只读 Tool API |
| Agent 调度库 | 已确定 | 独立 `agent_scheduler.db`，由 `fg-data` 管理，不与业务主库混表 |
| Agent 首版范围 | 已确定 | 当前态势摘要、简单风险发现、文字建议和受限问询 |
| Agent 任务写入 | 已确定 | 只允许写自身任务/置顶/优先级/运行状态，必须通过 Schema、字段白名单、状态机、范围和幂等校验 |
| Agent 写操作 | 已确定 | 不存在业务写工具、动作单或确认后执行路径 |
| LLM 配置 | 已确定 | 服务器配置 OpenAI Responses 或 Chat Completions 兼容 API；Python 发起 HTTP，密钥由 `fg-data` 使用 AES-256-GCM 保存 |
| Python 环境 | 已检查 | Python 3.13.16；缺少 FastAPI/Uvicorn/Pydantic/httpx/websockets/pywin32/aiosmtplib/ruff/mypy；PyInstaller 6.22.3 已安装 |
| 打包 | 已确定 | 后期 PyInstaller 单目录 + NSIS 安装包 |
| 前端部署 | 已确定 | 首版由 FastAPI 托管 Vue 静态资源，不增加反向代理 |
| 公共接口包 | 已确定 | 不共享编译接口库；每个模块独立维护接口，只共享规范文档和 `doctor` 字段约定 |
| 团队分工 | 已确定 | 队长 Python 大头；C++ A 负责数据/运维；C++ B 负责设备/媒体；前端成员负责 Web 和 E2E |

## 17. 结论

3.0 的最终架构确定为：

```text
Ubuntu Launcher
  → Python 业务服务（由 launcher 手动启动的常驻进程）
      ├── Python Agent（独立进程，只读业务数据）
      ├── fg-device
      ├── fg-media
      ├── fg-data（唯一 SQLite 模块）
      ├── fg-ops
```

- 没有单一后端核心进程。
- 每个 C++ 模块独立 CMake、独立公开接口、独立进程、独立本机 IPC 和独立重启。
- Python 业务服务负责浏览器入口、模块生命周期和跨模块编排，不直接访问 IO、文件或数据库。
- `fg-data` 是唯一 SQLite 模块，管理 `factoryguard.db` 和独立 `agent_scheduler.db`。
- `fg-ops` 只采集和判断当前状态，历史数据由 Python 编排 `fg-data` 写入。
- Agent 独立运行，只通过 C++ 只读 Tool API 获取事实，输出态势、风险和建议。
- Agent 仅允许写自身任务状态，不存在业务动作执行路径。
- 系统只有一个应用 root；其他账号按逐条权限工作，不存在角色模板。
- `fg-media` 直接链接 FFmpeg libav*，生成 HLS 预览和 MP4 证据。
- 首版仅支持 Ubuntu Linux；launcher 手动启动，不开机自启；Python 崩溃由人工重启。
- 首版不提供模块热更新；最终后期采用 PyInstaller 单目录和 NSIS 安装包。
- 全栈功能覆盖以 4 路模拟源连续运行 2 小时为最低稳定性验收。

这样既能保证每个 C++ 模块可独立开发、测试、替换和重启，又能通过唯一数据库模块和 Python 编排维持统一权限、审计、事务和 Agent 安全边界。

## 附录 A. 图件索引

| 图号 | 图名 | Mermaid 类型 | 所在章节 |
| --- | --- | --- | --- |
| D3-01 | 业务用例图 | `flowchart` | 4.3 |
| D3-02 | 业务域划分图 | `flowchart` | 4.4 |
| D3-03 | 系统上下文与 IPC 数据边界 | `flowchart` | 5.2 |
| D3-04 | Python 业务服务与独立 C++ 模块总体数据流 | `flowchart` | 5.3 |
| D3-05 | 事件接入与标准化流程 | `flowchart` | 6.2 |
| D3-06 | 实时预览与回放数据流 | `sequenceDiagram` | 7.3 |
| D3-07 | 自动切片数据流 | `sequenceDiagram` | 7.4 |
| D3-08 | 险情状态机 | `stateDiagram-v2` | 8.1 |
| D3-09 | 险情端到端活动流 | `flowchart` | 8.3 |
| D3-10 | 通知 Outbox 流程 | `flowchart` | 8.7 |
| D3-11 | Agent 态势与问询数据流 | `sequenceDiagram` | 9.5 |
| D3-12 | 核心实体关系图 | `erDiagram` | 11.1 |
| D3-13 | 运维监控数据流 | `sequenceDiagram` | 5.5 |
| D3-14 | Agent 主动巡检流程 | `flowchart` | 9.6 |

## 附录 B. Mermaid 使用说明

- 本文所有图均为 Mermaid 源码，可直接在 GitHub、GitLab、VS Code Markdown Preview、Typora、Obsidian 或支持 Mermaid 的文档平台渲染。
- 3.0 的边界图为架构图；每个 C++ 模块使用独立 本机 IPC。IPC 不占用网络端口，只有 `fg-device` 和 `fg-media` 可开放设备协议或媒体接收端口。
- 若渲染器不支持 `erDiagram` 或 `stateDiagram-v2`，升级 Mermaid 版本，或仅复制对应代码块到 Mermaid Live Editor 预览。
- 图中节点使用中文显示名，实体和字段使用英文，便于后续映射数据库和代码。
- 修改业务对象或状态时，应同步修改本文、数据库迁移、OpenAPI、前端状态和测试用例，避免文档与实现漂移。
