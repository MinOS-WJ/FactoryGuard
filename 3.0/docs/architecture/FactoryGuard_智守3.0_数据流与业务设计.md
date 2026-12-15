# FactoryGuard 智守 3.0 数据流与业务设计

> 文档版本：V3.1
> 修订日期：2026-12-01
> 修订说明：产品运行时收口为纯 C++ 总分拓扑；Python 仅用于模拟器和测试工具；Agent 使用固定快照报告。
> 文档职责：业务对象、状态、事务和数据流；实现状态、构建和部署分别以状态文档与部署设计为准。
> 架构导航：`docs/architecture/README.md`
> 编制日期：2026-11-26
> 产品基线：FactoryGuard 智守 3.0
> 参考基线：3.0 开发目标与实施计划、2.0 SSDD/SDD/DBDD/DRD/SRS、2.0 源码与全周期文档
> 文档状态：开发设计基线
> 图形格式：Mermaid，直接嵌入 Markdown

## 1. 文档目的

本文固定 3.0 的业务对象、状态、主流程、数据责任和关键约束，并明确区分：

- `factoryguard-supervisor + fg-core + fg-data/fg-device/fg-media/fg-ops/fg-egress` 纯 C++ 产品运行时。
- 只用于模拟、黑盒测试和开发验证的 Python 工具，不属于产品启动链、进程树或网络路径。

本文重点回答：

1. 设备、频道、录像、事件、险情、证据和固定 Agent 报告之间如何流转。
2. 每个数据域由哪个进程独占写入，事务边界和幂等边界在哪里。
3. HLS、MP4、权限、WebSocket 和 Agent 如何形成可验收闭环。
4. 如何区分已实现能力、未执行验收和剩余风险，不把目标能力误写成已实现事实。

业务对象、状态机、险情和证据语义保持稳定；语言归属和 IPC 方法以当前产品契约为准。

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
| 无大模型时本地规则可回答 | 保留为固定 Agent 报告的确定性规则降级路径 |
| 视频文件不写入数据库 | 继续强制执行，证据仅保存对象键和校验信息 |
| 不进行视觉模型推理 | 继续不纳入 3.0 核心范围 |

### 2.2 2.0 中不直接沿用的部分

- 单机 PySide6 桌面入口不沿用，3.0 以服务器 Web 控制台为主入口。
- SQLite 本身继续使用，但不再由 Python 直接访问；3.0 由唯一 C++ 数据库模块 `fg-data` 负责全部数据库读写。
- JSON 明文保存设备密码不沿用，3.0 将设备凭据限制在 C++ 模块层的受控配置或加密存储中。
- 单用户、本机角色模拟不沿用，3.0 采用唯一应用 root 管理员、非 root 账号、逐用户权限和场所数据范围；不设置角色模板。
- 2.0 的 `open / acknowledged / resolved / false_alarm` 四态不足以表达指派、复核、关闭和重开，3.0 扩展为完整险情状态机。
- 2.0 的 `recording_index` 仅是接口预留，3.0 必须实现可查询、可校验、可清理的频道录像时间索引。

### 2.3 必须保持的设计不变量

- **频道是录像、事件、证据和时间索引的统一粒度**。设备可以承载多个频道，但业务不以“摄像头画面”这一模糊概念建索引。
- **产品运行时由七个独立进程组成**：`factoryguard-supervisor`、`fg-core`、`fg-data`、`fg-device`、`fg-media`、`fg-ops` 和 `fg-egress`。每个业务模块拥有独立进程、独立 UDS、独立 CMake 工程和独立 `doctor`；不存在承载全部业务与 IO 的集中式后端核心。
- **`fg-core` 是唯一浏览器入口和业务编排节点**，但不承载持久化、媒体文件、设备协议或外部应用网络。supervisor 只管理生命周期，不代理业务请求。
- **SQLite 由 `fg-data` 独占管理**。`fg-core`、其他业务模块和 Python 测试工具都不打开数据库文件、不持有数据库连接、不执行 SQL。
- **模块只通过受权限保护的 Linux Unix Domain Socket 通信**。业务模块只连接 `fg-core` 形成星型拓扑，不互相直连，也不共享内存或编译接口库。
- **媒体字节由 `fg-media` 通过 IPC 流提供**。`fg-core` 只做 HLS/证据字节代理和背压控制，不读取媒体文件、不解析、不转封装、不切片。
- **SQLite 不保存视频、缩略图或大文件二进制**，只保存路径、大小、编码、校验值、状态和时间范围。
- **大模型不直接访问数据库、文件系统或设备凭据**。授权事实由 `fg-core` 通过星型 IPC 汇总为固定快照，再交给 `fg-egress` 调用 LLM；LLM 不拥有查询能力。
- **任何写操作必须经过服务端权限校验**，前端隐藏按钮不构成权限控制。
- **任何重复投递都应返回幂等结果**，不得因网络重试或 IPC 重试生成重复事件、重复险情或重复证据。

### 2.4 2.0 → 3.0 完整业务升级矩阵

3.0 不是把 2.0 的桌面功能搬到浏览器，而是在业务闭环、数据责任、运维能力和安全态势理解上整体升级。

| 业务域 | 2.0 基线 | 3.0 升级目标 | 升级性质 |
| --- | --- | --- | --- |
| 产品形态 | PySide6 单机桌面 | Vue Web 控制台 + 纯 C++ 七进程后端 | 形态升级 |
| 用户与权限 | 单用户/本机角色模拟 | 唯一应用 root 逐用户逐条授权、细粒度权限点、场所范围 | 安全升级 |
| 设备接入 | 桌面进程内适配器 | C++ 模块层 独占协议、媒体和 FFmpeg libav* | 架构升级 |
| 实时视频 | FFmpeg libav* 预览、最多四路 | 实时预览、频道状态、短期流会话 | 媒体升级 |
| 录像 | `recording_index` 预留 | 录像策略、分段索引、时间轴、回放、保留清理 | NVR 能力升级 |
| 事件 | `event` 表与原生事件去重 | 原始事件/标准事件双层模型、规则、跨源关联 | 数据升级 |
| 险情 | 四态险情与手工处置 | 受理、指派、处置、复核、关闭、重开、SLA、班次 | 流程升级 |
| 证据 | 事件媒体 URI 为主 | 自动切片、缩略图、SHA-256、证据状态和访问审计 | 证据升级 |
| 问询 | 本地规则 + 可选单轮 LLM | 固定状态快照 + 固定提示词 + 可选 LLM + 规则降级，不提供工具调用循环 | 智能升级 |
| 运维 | 基本健康检查 | CPU/内存/磁盘/网络/SQLite/FFmpeg/频道监控和告警 | 运维升级 |
| 数据库 | Python 直接访问 SQLite | 唯一 C++ 模块 `fg-data` 负责 SQLite、事务、迁移、备份和 IO | 数据责任升级 |
| 通知 | 设备事件 outbox 为主 | 险情、SLA、态势报告、运维告警统一 outbox | 业务升级 |

**升级原则：**

- 2.0 的业务对象和领域语义保留，但存储、权限和运行边界重做。
- 3.0 不设置角色模板或身份预设，所有非 root 账号权限由唯一应用 root 直接逐条勾选。
- 2.0 的本地规则问询不属于当前产品入口；当前产品仅保留固定快照报告失败时的确定性规则降级。
- 3.0 Agent 是 `fg-core` 中的固定快照报告流水线：一次性构建脱敏快照、拼接固定提示词、经 `fg-egress` 调用 LLM、校验固定 JSON，失败时规则降级。不存在 tool schema、工具调用循环或自主查询。
- 3.0 不把“无人操作”误解为“无人负责”：Agent 只输出态势、风险和建议，不提供业务写工具。

本矩阵覆盖 2.0 的拓扑、设备、预览、事件、险情、问询历史、通知、存储和权限主线；3.0 在此基础上新增完整录像、证据、自定义权限、运维监控和 Agent 自动态势能力。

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
- Agent 固定状态快照、固定提示词、固定 JSON、引用校验、拒答和规则降级。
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

- 目标现场至少覆盖 4 个模拟频道；两小时稳定性测试是发布前门禁，本轮迁移只执行短时全流程，不得虚报通过。
- 正式推荐 Ubuntu 26.04 LTS x64；Ubuntu 24.04 LTS 仅作最低源码兼容构建。所有进程位于同一台服务器，其他 Linux 发行版、Ubuntu 22.04 及更早版本和非 x86_64 架构不进入当前发布矩阵。
- 浏览器只访问 `fg-core` 的 HTTPS/WSS。业务 IPC 不使用网络端口；`fg-device` 和 `fg-media` 可按协议要求访问受控的设备或媒体网络，但不监听浏览器业务 API 端口。
- `fg-core` 分别与 `fg-data`、`fg-device`、`fg-media`、`fg-ops`、`fg-egress` 建立独立 UDS；业务模块之间不直接通信。
- SQLite 数据库文件必须放在本地磁盘，不放在 SMB/NFS 共享目录，并且只由 `fg-data` 打开；录像和证据可以放本地盘或 NAS，但只由 `fg-media` 访问。
- 连续录像与证据片段分开目录、分开配额、分开清理策略。
- 关键业务时间统一保存为 UTC 时间戳，展示时使用现场时区。

### 3.4 模块与构建基线

产品进程：

```text
factoryguard-supervisor
├── fg-core
├── fg-data
├── fg-device
├── fg-media
├── fg-ops
└── fg-egress
```

| 模块 | 职责 |
| --- | --- |
| supervisor | 启动顺序、进程组、信号、PID、日志、socket 回收、独立重启；不承载业务 |
| fg-core | 浏览器 HTTP/WebSocket、HLS/证据字节代理、会话、业务编排、Agent 快照 |
| fg-data | 唯一 SQLite、权限、险情、审计、证据索引、Agent 持久化、密钥密文 |
| fg-device | ONVIF、GB/T 28181、RTSP 控制、发现、媒体票据 |
| fg-media | RTSP/RTP、系统 libav、录像、HLS、MP4、媒体文件 |
| fg-ops | `/proc` 指标、模块健康、阈值判断 |
| fg-egress | LLM、Webhook、SMTP、短信、URL allow-list |

构建边界：

- 每个模块独立 CMake、进程入口、`doctor`、CTest 和重启单元。
- 构建目录统一为 `cpp/<module>/build`。
- 模块之间不共享源码、内存、运行状态或编译接口库；只共享文字契约。
- 只有 `fg-data` 可以编译和打开 SQLite amalgamation。
- `fg-media` 通过 pkg-config 直接链接 Ubuntu 系统 shared libav。
- 当前环境使用 Ubuntu 原生 GCC/G++ 15.2、CMake 4.2.3、Ninja 1.13.2、Qt 6.10.2、OpenSSL 3.5.5 和 libav 8.0.1。
- Qt HttpServer 和 Qt WebSockets 6.10.2 由 Ubuntu 系统包提供，并由 `fg-core-selftest` 覆盖 HTTP/WS、Range 和流式夹具；夹具通过不代表真实 HLS/MP4 全流程已验收。

产品启动链只包含 supervisor 和六个 C++ 模块。Python 模拟器、黑盒测试和开发工具不得由 supervisor 启动。

### 3.5 网络责任分工

| 网络/IO 类型 | 产品负责方 | 边界 |
| --- | --- | --- |
| 浏览器 HTTP/WebSocket、HLS/证据代理 | `fg-core` | 唯一浏览器入口；只代理字节，不读文件 |
| LLM、Webhook、SMTP、短信 | `fg-egress` | 受 allow-list 限制的应用层出站 |
| GB/T 28181、ONVIF、RTSP 控制 | `fg-device` | 设备协议、发现和凭据 |
| RTSP/RTP 媒体、HLS、MP4 | `fg-media` | 系统 libav 和媒体文件 |
| 模块 IPC、supervisor 管理 | Unix Domain Socket | 不占 TCP/UDP 控制端口 |
| SQLite | `fg-data` | 唯一数据库模块 |
| 主机指标 | `fg-ops` | `/proc`、statvfs、doctor |
| 模拟推流和黑盒测试 | Python | 不进入产品运行时 |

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
  → 基于授权事实和证据的 Agent 态势报告
```

媒体域负责回答“有没有录像、能否回放、证据是否可信”；事务域负责回答“发生了什么、谁负责、是否闭环、依据是什么”。两者只通过频道、时间范围和引用标识连接。

### 4.2 账号类型与参与者

| 账号类型/参与者 | 主要目标 | 权限方式 |
| --- | --- | --- |
| 应用 root 管理员 | 唯一部署级管理、维护和授权主体 | 系统初始化创建，隐式拥有全部应用权限；只有 root 能授权 |
| 一般管理员 | 被 root 授予部分管理能力的非 root 账号 | 只是展示标签，按 `user_permission` 实际勾选结果工作 |
| 普通用户 | 按实际职责使用系统 | 默认无业务权限，由 root 逐用户逐条勾选权限点和场所范围 |
| C++ 业务模块 | `fg-data` 独占 SQLite；`fg-device` 独占设备协议；`fg-media` 独占媒体文件和系统 libav；`fg-ops` 独占主机指标 | 独立进程、独立 UDS、`SO_PEERCRED`、单实例和模块自身事务 |
| `fg-core` | 唯一浏览器 HTTP/WS 入口、HLS/证据字节代理、业务编排和固定 Agent 快照 | 只连接业务模块 UDS；不打开 SQLite、不读取媒体文件、不接设备协议 |
| `factoryguard-supervisor` | 进程组、启动顺序、信号、PID、日志和 socket 回收 | 只提供生命周期管理接口，不代理业务 |
| Agent 固定报告流程 | 固定快照、固定提示词、固定 JSON、校验和规则降级 | 无 tool-call、无自主查询、无自动处置；LLM 仅由 `fg-egress` 调用 |
| 外部集成 | 提供事件或接收通知 | 入站由 `fg-core` 接收；LLM/Webhook/SMTP/短信出站只由 `fg-egress` 执行 |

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
    UC07["Agent 自动巡检与态势报告"]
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
  subgraph CORE["fg-core 入口与编排面"]
    P1["Vue 静态资源"]
    P2["HTTP / WebSocket"]
    P3["认证、会话、CSRF 与权限上下文"]
    P4["事件、险情与证据业务编排"]
    P5["Agent 固定快照与提示词"]
    P6["报告校验、规则降级与推送"]
    P7["HLS / 证据字节代理"]
  end

  subgraph SUP["factoryguard-supervisor"]
    S1["进程组与启动顺序"]
    S2["PID / 日志 / socket 回收"]
  end

  subgraph IPC["受保护的 Unix Domain Socket"]
    I1["JSON 命令与事件"]
    I2["二进制媒体流"]
    I3["SO_PEERCRED + capability"]
  end

  subgraph MODS["独立业务模块"]
    C1["fg-data<br/>SQLite / 权限 / 审计"]
    C2["fg-device<br/>ONVIF / GB28181 / RTSP 控制"]
    C3["fg-media<br/>libav / HLS / MP4 / 文件"]
    C4["fg-ops<br/>/proc / 健康 / 阈值"]
    C5["fg-egress<br/>LLM / Webhook / SMTP / SMS"]
  end

  S1 -.-> CORE
  S1 -.-> MODS
  S2 -.-> MODS
  P3 --> I3
  P4 --> I1
  P5 --> I1
  P6 --> I1
  P7 --> I2
  I1 --> C1
  I1 --> C2
  I1 --> C3
  I1 --> C4
  I1 --> C5
  I2 --> C3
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
| AgentSnapshot 固定状态快照 | 一次性脱敏事实、覆盖说明和快照哈希 | 供固定提示词和报告校验使用 |
| AuditLog 审计日志 | 登录、播放、下载、报告生成和写操作记录 | 只追加，不随业务删除 |
| OpsMetric 运维指标 | CPU、内存、磁盘、网络、SQLite、libav、频道健康 | `fg-ops` 采集，`fg-core` 编排 `fg-data` 持久化并按权限展示 |
| OpsAlert 运维告警 | 阈值告警、确认、恢复和升级记录 | 关联告警规则和操作者 |
| Permission 权限点 | 系统定义的功能权限目录，按模块分组 | 只有应用 root 可直接分配给具体用户 |
| UserPermission 用户权限 | 某个非 root 账号被勾选的具体权限点 | 关联用户、权限点、root 授权人和授权时间 |
| DataScope 数据范围 | 用户可访问的场所，以及场所范围内的区域、频道和自身任务 | 与权限叠加判断 |
| AgentSchedule Agent 巡检计划 | 定时和异常事件触发的当前态势巡检 | 关联场所、触发器和报告类型 |
| AgentRun Agent 运行实例 | 一次固定快照报告任务的执行记录 | 记录触发者、快照哈希、报告类型、状态和耗时 |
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
| BR-007 | 险情状态由 `fg-core` 做业务判断，`fg-data` 在一个 SQLite 事务内完成状态、动作和审计写入。 |
| BR-008 | 关闭险情必须填写处置结果；高危和紧急险情必须由非处置人复核。 |
| BR-009 | 证据生成失败不得阻断险情受理和处置，险情可带 `PENDING` 或 `FAILED` 证据继续流转。 |
| BR-010 | 回放、下载、截图、删除和证据访问必须经过 `fg-core` 授权，并由 `fg-media` 通过 IPC 流提供媒体字节。 |
| BR-011 | Agent 不提供业务写操作；处置建议只作为报告文字输出，不能转化为可执行的自动动作。 |
| BR-012 | 大模型不接收设备密码、原始视频帧、完整数据库表或未授权场所数据。 |
| BR-013 | 场所、区域、设备删除采用停用或软删除，历史险情依靠名称快照保持可读。 |
| BR-014 | `fg-core` 不直接访问 SQLite、媒体/证据文件、FFmpeg CLI 或设备协议；所有持久化和 IO 请求通过星型 UDS 调用对应业务模块。 |
| BR-015 | 业务模块之间只通过 `fg-core` 中转的受保护 Unix Domain Socket 通信；只有 `fg-device` 接设备协议，只有 `fg-media` 接 RTSP/RTP 媒体面。 |
| BR-016 | LLM、Webhook、SMTP 和短信出站只由 `fg-egress` 执行；`fg-core` 负责入站 HTTP/WebSocket 和业务编排，其他模块不发起外部应用网络请求。 |
| BR-017 | 系统不设角色模板、身份预设或默认业务权限；非 root 账号默认无权限，由唯一应用 root 逐项授权。 |
| BR-018 | 只有唯一应用 root 可以给非 root 账号授予或撤销权限点和数据范围；一般管理员不能授权，任何非 root 账号不能自行提权。 |
| BR-019 | 权限点目录由代码和系统维护，权限申请只能从已有目录中选择，不能动态创建无代码校验的权限键。 |
| BR-020 | 权限变更必须递增用户 `authz_version`，使相关会话缓存失效；授权和撤销必须写审计。 |
| BR-021 | 服务器状态、视频预览、Agent、证据和审计是独立权限域，“一般管理员”标签不能隐式放行任何能力。 |
| BR-022 | Agent 必须按计划由 `fg-core` 构建当前授权范围内的固定快照，生成态势摘要和简单风险发现，不需要用户先提问。 |
| BR-023 | Agent 只读取 `fg-core` 构建的固定快照，不存在 tool-call、自主查询、数据源选择或追加读取。 |
| BR-024 | Agent 的报告和建议必须带数据时间、来源、险情/证据引用和置信度；无依据时明确拒答。 |
| BR-025 | Agent 全程只读分析并输出固定 JSON 建议；它不能写险情、证据、设备、权限或模块生命周期状态。 |
| BR-026 | 自动巡检任务必须可停用、可限定场所、可配置频率，并记录每次运行和失败原因。 |
| BR-027 | 系统只允许一个应用 root；root 不可删除、不可停用、不可被降权，非 root 账号不能获得授权能力。 |
| BR-028 | 所有 SQLite 访问只由 `fg-data` 完成；`fg-core`、其他业务模块和 Python 测试工具不得打开、链接或持有数据库连接。 |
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

| 数据域 | 主要内容 | 业务编排 | 持久化 / IO |
| --- | --- | --- | --- |
| 身份与权限 | root、用户、权限点、会话、场所范围 | `fg-core` | `fg-data` / `factoryguard.db` |
| 拓扑与设备 | 场所、区域、设备、频道、码流、录像策略 | `fg-core` / `fg-device` | `fg-data` |
| 录像索引 | 分段起止、对象键、状态、大小、校验、PTS | `fg-media` | `fg-data` 元数据；`fg-media` 文件 |
| 原始与标准事件 | 原始载荷、归一化类型、时间去重、关联 | `fg-device` / `fg-core` | `fg-data` |
| 险情事务 | 险情、动作、指派、复核、SLA、班次 | `fg-core` | `fg-data` |
| 证据元数据 | 对象键、编码、大小、SHA-256、状态 | `fg-media` | `fg-data` 索引 |
| 证据对象 | MP4、缩略图、补录文件 | `fg-media` | 本地证据目录 |
| 连续录像 | 连续、计划、事件、滚动缓存 | `fg-media` | 录像目录 |
| Agent 运行与报告 | 调度、运行、快照哈希、报告、findings、citations | `fg-core` | `fg-data` / `agent_scheduler.db` |
| 运维当前状态 | CPU、内存、磁盘、模块和媒体健康 | `fg-ops` | 进程内存 |
| 运维历史 | 指标、聚合、告警规则和状态 | `fg-core` | `fg-data` |
| 审计 | 登录、播放、下载、权限、配置、Agent 运行 | `fg-core` 调度 | `fg-data` 追加表 |
| Provider / 外部秘密 | 模式、地址、模型、超时、加密密钥引用 | `fg-egress` 使用 | `fg-data` AES-256-GCM |
| 前端静态资源 | Vue 构建产物 | `fg-core` | 只读静态目录 |

唯一写入原则：

1. `fg-data` 独占 SQLite。
2. `fg-device`、`fg-media`、`fg-ops`、`fg-egress` 和 `fg-core` 都不链接 SQLite。
3. `fg-core` 只提交高层业务命令，不执行 SQL，不读取数据库文件。
4. 运维历史由 `fg-ops` 产生快照，`fg-core` 调 `fg-data` 批量持久化。
5. 媒体/证据字节只由 `fg-media` 读取并经 IPC 流交给 `fg-core` 代理。

### 5.2 系统上下文与数据边界

```mermaid
flowchart LR
  U["浏览器用户"] -->|"HTTPS / WSS"| CORE["fg-core<br/>入口 / 编排 / Agent 快照"]
  SUP["factoryguard-supervisor"] -.->|"生命周期管理"| CORE
  SUP -.->|"生命周期管理"| DATA
  SUP -.->|"生命周期管理"| DEV
  SUP -.->|"生命周期管理"| MED
  SUP -.->|"生命周期管理"| OPS
  SUP -.->|"生命周期管理"| EGRESS
  CORE <-->|"UDS"| DATA["fg-data<br/>唯一 SQLite"]
  CORE <-->|"UDS"| DEV["fg-device<br/>设备协议"]
  CORE <-->|"UDS"| MED["fg-media<br/>libav / 媒体文件"]
  CORE <-->|"UDS"| OPS["fg-ops<br/>/proc / doctor"]
  CORE <-->|"UDS"| EGRESS["fg-egress<br/>LLM / 通知"]
  DEV <-->|"SIP / ONVIF / RTSP 控制"| CAM["摄像头 / NVR / 编码器"]
  MED <-->|"RTSP / RTP"| CAM
  DATA --> DB[("factoryguard.db")]
  DATA --> AGS[("agent_scheduler.db")]
  DATA --> SECRET[("AES-256-GCM 密文")]
  MED --> FILES[("录像 / 证据目录")]
  EGRESS --> EXT["LLM / Webhook / SMTP / 短信"]
```

边界：

- 浏览器只访问 fg-core，不连接任何 UDS。
- 业务模块只与 fg-core 通信；supervisor 不代理业务。
- 模块间不直接调用，不共享内存、源码或编译接口库。
- fg-core 不打开 SQLite、不读取媒体/证据文件、不调用 FFmpeg CLI、不接摄像头协议。
- Agent 不拥有 tool-call；LLM 只接收 fg-core 构建的固定快照。

### 5.3 总体数据流

```mermaid
flowchart LR
  BROWSER["浏览器"] -->|"HTTP / WS"| CORE["fg-core"]
  CORE <-->|"data.*"| DATA["fg-data"]
  CORE <-->|"device.*"| DEV["fg-device"]
  CORE <-->|"media.* + binary"| MED["fg-media"]
  CORE <-->|"ops.*"| OPS["fg-ops"]
  CORE <-->|"egress.*"| EGRESS["fg-egress"]
  DATA --> DB[("SQLite")]
  DEV <-->|"设备协议"| CAM["摄像头"]
  MED <-->|"RTSP/RTP"| CAM
  MED --> FILES[("媒体/证据")]
  EGRESS --> EXT["外部服务"]
```

典型流程：

- 登录：fg-core 接收 HTTP，调 fg-data 完成凭据和会话校验。
- HLS：fg-core 调 fg-device 获取票据，调 fg-media 打开流，再将 playlist/segment 字节转发给浏览器。
- 事件：fg-device 接候选事件，fg-core 编排 fg-data 标准化并创建险情。
- 证据：fg-data 创建证据索引，fg-core 派发 fg-media 切片；完成后更新状态并经 WS 通知。
- Agent：fg-core 汇总授权事实形成 AgentSnapshot，调 fg-egress LLM，校验报告后写 fg-data。
- 停止：supervisor 按 shutdown → SIGTERM → SIGKILL → PID 复核顺序回收；不得用 `pkill -f`。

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
| 审计日志 | 长期或按合规要求 | 归档后清理 | 回放、下载和报告生成均记录 |
| 通知出站记录 | 180 天建议 | 成功记录批量清理 | 失败记录先排障 |
| Agent 报告 | 90 天建议 | 按报告和保留策略清理 | citation 随报告保留 |
| 运维原始指标 | 24 小时～7 天可配置 | 批量清理或滚动窗口 | C++ 采集，默认 5 秒粒度 |
| 运维分钟聚合 | 30 天建议 | 批量清理 | 用于趋势图 |
| 运维告警 | 90～365 天建议 | 批量清理 | 告警确认和恢复记录需审计 |
| 权限变更记录 | 长期 | 不自动删除 | 用户权限和数据范围变更可追溯 |
| Agent 运行与固定快照报告 | 30 天建议 | 批量清理 | 位于 `agent_scheduler.db`，用于复盘快照、校验、降级和耗时 |
| Agent 报告与风险发现 | 365 天或随班次策略 | 归档后清理 | 高风险报告长期保留 |
| 内部任务 | 秒级到数天 | 完成即删或归档 | `fg-data` 存 Outbox，`fg-core` 领取并通过星型 IPC 派发 |
| 证据对象 | 与证据元数据一致 | 元数据先行标记 | C++ 删除失败可重试 |
| SQLite 备份 | 按运维策略 | 保留最近 N 份 | 使用在线备份，不直接复制写入中的文件 |

### 5.5 运维监控数据流

`fg-ops` 负责采集和阈值判断，`fg-data` 负责唯一数据库持久化，`fg-core` 只做权限查询、编排和页面推送：

- `fg-core` 每 5 秒通过 UDS 读取各模块 `doctor`，并把规范化健康快照送入 `fg-ops`。
- `fg-ops` 采集主机 CPU、内存、磁盘、网络和自身可观测指标。
- 当前值保存在 `fg-ops` 内存环形缓冲区；历史样本由 `fg-core` 编排 `fg-data` 批量写入。
- 原始 5 秒指标默认保留 24 小时～7 天，分钟聚合保留 30 天。
- 告警规则由 root 或被授予 `ops.alert.manage` 的账号配置，`fg-data` 持久化；`fg-core` 在启动时和规则变更后把启用的规则推送给 `fg-ops`。
- `fg-ops` 执行阈值判断和去抖，告警变化由 `fg-core` 编排 `fg-data` 持久化。
- `fg-ops` 重启后由 `fg-core` 从 `fg-data` 重新加载规则和未恢复告警状态。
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
  participant CORE as fg-core
  participant B as 浏览器值班端

  loop 每 5 秒
    CORE->>MOD: doctor.get
    MOD-->>CORE: 模块状态与检查项
    CORE->>OPS: ops.ingest_health(模块快照)
    OPS->>HOST: 采集 CPU / 内存 / 磁盘 / 网络
    OPS->>OPS: 更新内存快照与阈值判断
    OPS-->>CORE: 当前指标与告警变化
    CORE->>DATA: ops.ingest_batch(指标/告警)
    DATA->>DB: 批量写样本、聚合与告警状态
  end

  B->>CORE: GET /api/ops/status
  CORE->>DATA: authz.check(user_id, authz_version)
  DATA-->>CORE: 权限与场所范围
  alt 有 ops.server.view
    CORE->>OPS: ops.status(授权范围快照)
    OPS-->>CORE: 当前状态与告警摘要
    CORE-->>B: 按权限裁剪后的服务器状态
  else 无权限
    CORE->>DATA: audit.append(权限拒绝)
    CORE-->>B: 403
  end

  B->>CORE: GET /api/ops/metrics?range=1h
  CORE->>DATA: authz.check + ops.metrics.query
  DATA->>DB: 查询聚合指标
  DB-->>DATA: 时间序列
  DATA-->>CORE: 按权限裁剪后的数据
  CORE-->>B: 趋势图数据

  B->>CORE: POST /api/ops/alerts/{id}/ack
  CORE->>DATA: authz.check + ops.alert.ack
  DATA->>DB: 更新告警并写审计
  DATA-->>CORE: 确认结果
  CORE-->>B: 刷新告警状态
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

  subgraph COREIN["fg-core 入口"]
    WEBHOOK["Webhook / 人工入口"]
    VERIFY{"HMAC / 时间戳 / 防重放"}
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

  subgraph CORE["fg-core 业务层"]
    RULE["规则引擎"]
    INC["险情 / 证据编排"]
    WS["前端 WebSocket"]
  end

  GB --> AD
  ON --> AD
  MQ --> AD
  HT --> WEBHOOK
  HM -->|"HTTP 人工上报"| WEBHOOK
  WEBHOOK --> VERIFY
  VERIFY -->|"失败"| REJECT
  VERIFY -->|"通过，device.event.ingest_external"| AD
  AD --> VAL
  VAL -->|"失败"| WEBHOOK
  VAL -->|"通过"| NORM
  NORM -->|"device.event.candidate"| RULE
  RULE -->|"event.ingest"| DEDUP
  DEDUP -->|"重复"| HIT["返回已有事件结果"]
  DEDUP -->|"新事件"| RAW
  DEDUP -->|"新事件"| STD
  RAW --> DB
  STD --> DB
  DB -->|"event.ingest 结果"| RULE
  RULE --> INC
  INC -->|"incident.create / transition"| DB
  DB --> OUTBOX
  OUTBOX -->|"fg-core 领取后推送"| WS
```

### 6.3 事件接入事务边界

事件处理分为四个阶段：

1. **事件入口阶段**：设备协议事件由 `fg-device` 接收；HTTP Webhook 和人工上报由 `fg-core` 接收。`fg-core` 负责入站验签、限流和防重放，`fg-device` 负责设备字段校验、设备映射、标准化和稳定 `dedup_key` 生成。
2. **`fg-data` 原子落库阶段**：`fg-core` 把事件候选交给 `fg-data` 的 `event.ingest` 命令，`fg-data` 在同一 SQLite 事务内写 `raw_event` 和 `standard_event`，并用唯一约束完成去重。
3. **`fg-core` 业务判断阶段**：`fg-data` 返回规范化结果后，`fg-core` 执行规则匹配、合并判断和险情业务决策。重复事件直接返回第一次结果。
4. **`fg-data` 事务执行阶段**：`fg-core` 通过 IPC 提交 `incident.create` 或事务内合并命令，`fg-data` 在同一 SQLite 事务内写 `incident`、`incident_event`、`incident_action`、`audit_log`、`outbox_message` 和 `evidence_clip(QUEUED)`。

IPC 事件采用可恢复游标：`fg-core` 断线重连后可以用最后收到的 `event_cursor` 请求补发，`fg-data` 从 SQLite 事件表恢复，不依赖内存队列。高危/紧急事件、频道离线、SLA 超时和证据失败可由 `fg-core` 触发一次固定快照专项报告。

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
| 设备未映射到频道 | `fg-device` 拒绝候选事件，`fg-data` 记录待修复事实，`fg-core` 查询并提示补映射 |
| 时间缺失或明显异常 | C++ 使用接收时间并标记 `time_estimated=true`，不得静默伪造 |
| 事件码未知 | 保留原始码，映射为 `unknown` 并进入规则审核 |
| 重复投递 | `fg-data` 返回已有事件，不产生新险情 |
| `fg-core` 规则处理失败 | `fg-data` 保留标准事件，`fg-core` 可重新拉取并重试 |
| IPC 断开 | `fg-data` 保留事件和游标，`fg-core` 重连后按游标补发 |
| SQLite 短暂写锁 | `fg-data` 单写者队列重试并记录等待时间 |
| 事件合并冲突 | 以频道、时间窗和规则版本判定；冲突写审计并人工确认 |
| 外部事件来源异常 | `fg-core` 限流并记录拒绝原因，设备协议事件由 `fg-device` 记录模块侧错误 |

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

只有 `INDEXED` 状态的分段可对外提供回放和切片。`FINALIZING` 时文件尚未完整写入，不能进入时间轴结果。`fg-media` 完成文件写入和校验后把元数据返回 `fg-core`，由 `fg-core` 调用 `fg-data` 的 `recording.segment.complete` 原子写索引；索引成功后才能进入 `INDEXED`。

### 7.3 HLS 实时预览与 MP4 下载数据流

实时预览固定使用 HLS，目标端到端延迟 ≤ 15 秒。建议使用 2 秒切片并保留 4～6 个播放列表分片。

```mermaid
sequenceDiagram
  autonumber
  participant B as 浏览器
  participant CORE as fg-core
  participant DEV as fg-device
  participant MED as fg-media
  participant LAV as libav*
  participant DATA as fg-data
  participant DISK as 录像/证据目录

  B->>CORE: 请求 HLS 播放列表
  CORE->>DATA: authz.check + 频道范围
  DATA-->>CORE: 授权结果
  CORE->>DEV: device.media_ticket
  DEV-->>CORE: 短期加密媒体票据
  CORE->>MED: media.hls.open(media_stream_ticket, quality)
  MED->>LAV: 解密票据并解码/转封装生成 HLS 分片
  LAV-->>MED: HLS 播放列表 + 分片
  MED-->>CORE: 播放列表/分片字节
  CORE-->>B: HLS 播放列表和分片
  B->>CORE: 请求 MP4 证据下载
  CORE->>DATA: evidence.lookup(clip_id)
  DATA-->>CORE: evidence_ticket（不暴露路径）
  CORE->>MED: media.evidence.open(evidence_ticket)
  MED->>DISK: 解密票据并读取 MP4
  DISK-->>MED: MP4 字节
  MED-->>CORE: MP4 流
  CORE-->>B: 下载响应
  CORE->>DATA: audit.append
```

浏览器不接触文件路径和 RTSP 地址。`fg-core` 只代理 HLS/MP4 字节，不解析、不转封装、不落盘。
### 7.4 自动切片数据流

```mermaid
sequenceDiagram
  autonumber
  participant DEV as fg-device
  participant CORE as fg-core
  participant DATA as fg-data
  participant MED as fg-media
  participant DB as SQLite
  participant LAV as libav*
  participant FS as 证据目录
  participant B as 浏览器

  DEV-->>CORE: device.event.candidate
  CORE->>CORE: 规则匹配与险情业务判断
  CORE->>DATA: incident.create / merge
  DATA->>DB: 事务写险情、关联、动作、审计、outbox、evidence QUEUED
  DATA-->>CORE: 险情与证据任务
  CORE->>DATA: media.timeline 查询录像时间索引
  DATA->>DB: 查询录像分段
  DB-->>DATA: 分段清单
  DATA-->>CORE: 可用时间索引
  alt 本地录像完整
    CORE->>MED: media.clip_enqueue(任务、opaque 分段 locator)
  else 本地录像不完整
    CORE->>DEV: device.control(历史补录)
    DEV-->>CORE: 补录结果
    CORE->>MED: media.clip_enqueue(任务、opaque 可用素材 locator)
  end
  MED->>LAV: 按时间窗截取/转封装
  LAV-->>MED: MP4 + 缩略图
  MED->>MED: 计算 SHA-256、时长和覆盖比例
  MED->>FS: 写临时文件并原子提交
  MED-->>CORE: evidence.ready / failed
  CORE->>DATA: evidence.update
  DATA->>DB: 更新证据状态与审计
  CORE-->>B: WebSocket 刷新
```

切片任务、libav* 调用、文件写入和校验由 `fg-media` 完成；录像索引与证据元数据由 `fg-data` 写入。`fg-core` 负责跨模块编排、规则判断和前端推送，业务模块之间不直接调用。证据可下载时间按“后置窗口 + 处理余量”计算，默认 15/30 秒窗口的验收上限为事件后 60 秒。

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

`fg-media` 先把结果写入临时文件，校验成功后原子提交到最终路径，再把引用和校验结果回传 `fg-core`；`fg-core` 调用 `fg-data` 更新 SQLite。重复任务发现已有 `READY` 证据时直接返回，不重新生成。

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

业务状态是否允许变更由 `fg-core` 判断；`fg-core` 通过 IPC 提交带 `expected_version` 的险情命令，`fg-data` 在 SQLite 事务中执行版本校验、状态写入、动作写入和审计。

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

`fg-core` 决定“通知谁、通知什么”并领取 Outbox 租约；`fg-data` 负责持久化、幂等和租约，`fg-egress` 独占 Webhook、SMTP 和短信网络。业务模块不直接投递外部通知。

```mermaid
flowchart LR
  CORE["fg-core 业务编排"] -->|"outbox.claim"| DATA["fg-data"]
  DATA -->|"SQLite 事务"| OUT[("outbox_message<br/>PENDING")]
  CORE -->|"claim due task"| DATA
  DATA -->|"返回租约任务"| CORE
  CORE --> CH["fg-egress"]
  CH --> WH["Webhook"]
  CH --> EM["SMTP 邮件"]
  CH --> SMS["短信网关"]
  WH --> RES["成功 / 失败"]
  EM --> RES
  SMS --> RES
  CORE -->|"outbox.complete + delivery 结果"| DATA
  DATA -->|"成功"| SENT["SENT"]
  DATA -->|"失败"| RETRY["FAILED + next_retry_at"]
  RETRY -->|"到期重新领取"| CORE
```

Outbox 状态建议：

```text
PENDING → CLAIMED → SENT
                  ↘ FAILED → CLAIMED
                           ↘ DEAD
```

`outbox_message` 由 `fg-data` 在 SQLite 中管理，负责内部任务和通知调度的幂等。`fg-core` 领取到期任务后，网络通知交给 `fg-egress`，媒体任务派发给 `fg-media`；结果回到 `fg-core` 后再由 `fg-data` 写 `notification_delivery` 或更新任务状态。C++ 模块之间不直接调用。

约束：

- 通知失败不修改险情主状态。
- 每个险情、事件、渠道和消息类型的组合使用唯一幂等键。
- 领取使用 `lease_until` 和 `next_retry_at`，租约过期可重新领取。
- 多次失败达到上限后进入 `DEAD`，保留错误详情供运维处理。
- 通知载荷只包含处置所需字段，不包含设备密码或完整原始事件。
- Webhook、邮件、短信和 LLM 的出站连接全部由 `fg-egress` 发起。
- `fg-data` 不直接调用 `fg-media`，跨模块动作只由 `fg-core` 编排。

## 9. Agent 固定快照与安全态势报告

### 9.1 定位

Agent 是受控报告流水线，不是自主查询代理：

```text
SnapshotBuilder
  -> AgentSnapshot
  -> PromptRenderer
  -> fg-egress LLM
  -> ReportValidator
  -> fg-data 保存报告
  -> fg-core WebSocket 通知
```

它只回答“基于本次授权快照，当前可见安全态势如何”。不拥有 tool schema、tool-call loop、自由文本查询、数据源选择、SQL、文件访问、设备控制、身份切换或自动处置能力。

### 9.2 触发方式

- 固定计划巡检：每 5 分钟或由 root 配置的间隔。
- 高危事件：险情创建后触发一次固定态势报告。
- 设备/录像异常：按固定规则触发。
- 人工运行：`POST /api/agent/reports/run`，请求体只接受 `reportType` 和 `siteId`，并必须携带 8–128 字符的 `Idempotency-Key` HTTP 头。

产品不提供 `/api/agent/query`。Agent 不读取用户历史对话。

### 9.3 AgentSnapshot

快照包含：

- `snapshotId`、`generatedAt`、`reportType`、`siteId`。
- 固定时间窗。
- 请求者用户 ID、已授权场所和 permission keys。
- 事实数组；每项有唯一 `factId`、类型、观察时间、来源和脱敏数据。
- 模块健康数组。
- 覆盖说明 `coverage.complete/missingSources/notes`。

事实优先级固定为：未关闭险情、证据状态、模块健康、设备健康汇总、媒体健康汇总、覆盖说明。LLM 不能要求增加条数、换时间窗或查询其他场所。

完整字段和限制见 `contracts/agent-snapshot-v1.md`。

### 9.4 提示词

PromptRenderer 只允许拼接：

1. 固定系统指令。
2. 固定输出 JSON Schema。
3. 脱敏 AgentSnapshot。
4. 固定安全规则和长度限制。

不得拼接用户自由文本、历史对话、工具列表、数据库提示、文件内容、完整日志或未授权对象。

### 9.5 固定输出

报告只包含：

- `riskLevel`
- `summary`
- `findings[]`
- `recommendations[]`
- `citations[]`
- `generatedBy`：`llm` 或 `rules`

所有 finding、recommendation 和 citation 必须引用本次快照中的 `factId`。不允许引用快照外事实，不允许写“已处置/已通知/已关闭”等未由系统证明的完成性陈述。

### 9.6 校验与降级

ReportValidator 检查 JSON Schema、字段白名单、枚举、长度、数量、citation 子集、敏感信息和处置动词。

以下情况使用确定性规则报告：

- LLM 未配置。
- fg-egress 超时或返回非 2xx。
- LLM 输出非法 JSON。
- validator 拒绝输出。
- 快照覆盖不足。

规则报告与 LLM 报告使用同一输出结构和 citation 规则。失败时不展示部分 LLM 内容。

### 9.7 持久化

当前 `fg-data` 与产品契约统一使用下列 `agent.*` 方法；历史
`agent.tool_*` / `agent.context.*` 已拒绝，见 `contracts/ipc-v1.md` 的历史说明。

允许：

- `agent.run.begin`
- `agent.run.finish`
- `agent.report_create`
- `agent.report.get`
- `agent.reports.list`
- `agent.findings.list`
- `agent.schedule_due`
- `agent.task_upsert`

禁止：`agent.tool_schema`、`agent.tool_query`、`agent.context.install`、`agent.context.revoke`。

`agent.task_upsert` 只允许写 Agent 自身任务、置顶、优先级和运行状态。报告、审计和调度写入全部由 fg-data 校验。

### 9.8 LLM 配置

root 或获 `agent.provider.manage` 的账号可以配置 Responses 或 Chat Completions 兼容 API。配置包含模式、base URL、模型、超时、输出上限、TLS 校验和 allow-list。

- 非敏感配置和加密密钥引用由 fg-data 保存。
- LLM 请求只由 fg-egress 发起。
- fg-core 和前端只看到掩码或引用。
- 不允许任意 URL、SSRF、跨场所查询或工具选择。
- 未配置 LLM 是正常运行状态，规则报告仍必须可用。

### 9.9 安全与审计

审计记录：

- 谁在何时请求了哪种报告。
- 快照覆盖的场所、时间窗和事实数量。
- 是否使用 LLM、是否降级和失败类别。
- 报告 ID、风险等级和 citation 数量。
- trace id 和耗时。

不记录完整提示词、秘密、设备凭据、媒体路径或未授权对象详情。Agent 不修改险情、证据、设备、权限、录像策略或模块生命周期。

## 10. 事务、一致性与幂等设计

### 10.1 关键命令边界

`fg-core` 不开启数据库事务。每个需要多表原子写入的业务动作，都必须封装成一个 `fg-data` 高层命令：

| C++ 命令 | 同一事务内写入 | 事务外动作 |
| --- | --- | --- |
| `event.ingest` | `raw_event`、`standard_event`、事件审计、必要的险情和 Outbox | IPC 推送 `event.normalized` / `incident.created` |
| `incident.create` | `incident`、`incident_event`、`incident_action`、`audit_log`、`outbox_message`、`evidence_clip(QUEUED)` | IPC 推送 `incident.created` |
| `incident.transition` | 状态更新、`incident_action`、`audit_log`、`outbox_message` | IPC 推送 `incident.changed` |
| `incident.transition`（assign 动作） | 负责人、期限、动作、审计、通知任务 | IPC 推送 `incident.assigned` |
| `evidence.update` | 证据状态、审计、必要时重试 | IPC 推送 `evidence.ready/failed` |
| `recording.segment.complete` | `recording_segment`、分段审计 | IPC 推送时间轴变化 |
| `outbox.claim / complete` | Outbox 租约与投递状态 | `fg-core` 派发，`fg-egress` 执行 LLM/Webhook/SMTP/短信 |
| `agent.run.begin` | 幂等记录、run id、快照标识、报告类型和请求者 | 返回 run id；同键完成重放返回原报告，不重复调用 Provider |
| `agent.run.finish` | 运行状态、幂等记录、报告 ID 和生成模式 | 不保存完整提示词或秘密 |
| `agent.report_create` | `agent_run`、`agent_finding`、`agent_report`、`agent_report_citation`、审计 | IPC 推送报告事件 |
| `agent.task_upsert` | 写 Agent 自身任务、置顶、优先级和运行状态 | Schema、字段白名单、状态机、范围和幂等校验 |
| `provider.config.get / set` | 读取/保存 LLM Provider 非敏感配置 | 写审计；密钥单独管理 |
| `provider.secret.get` | 单次返回 AES-256-GCM 解密的 API Key | 不写日志、不缓存、不返回浏览器 |
| `integration.secret.get` | 单次返回 Webhook/SMTP/短信密钥 | `fg-egress` 只用于当前网络请求 |
| `ops.ingest_batch` | 运维指标、聚合和告警状态 | `fg-ops` 快照由 `fg-core` 编排写入 |
| `auth.validate` | 校验会话、读取用户与场所范围 | 返回认证上下文 |

原则：

- `fg-core` 只提交业务命令和参数，不提交 SQL。
- 业务模块对每个命令执行参数校验、权限范围校验、版本校验和事务写入。
- 一个业务动作对应一个 IPC 命令，不能让 `fg-core` 通过多次 RPC 拼事务。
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
| `lease_until` | `fg-core` 派发前的任务租约截止 |
| `last_error` | 脱敏错误 |
| `created_at / sent_at` | 时间 |

`fg-core` 定期读取 `PENDING/FAILED` 到期任务，`fg-data` 在事务内条件更新为 `CLAIMED` 并返回租约。`fg-core` 按 `topic` 派发给目标模块或 `fg-egress`，完成后调用 `outbox.complete` 标记 `SENT` 或 `FAILED`，失败按指数退避。`ws.push` 任务只表示“业务状态变化需要通知浏览器”，由 `fg-core` 负责最终 WebSocket 推送。

不引入额外消息中间件。当前单机规模下，任务由 `fg-data` 的 SQLite 单写者、各模块内部执行器和 IPC 事件游标覆盖。

### 10.3 并发控制

- SQLite 采用 WAL 模式，`fg-data` 内部只有一个写线程/写队列。
- 所有写事务由 C++ 串行化；读查询可以使用只读连接。
- 险情状态变更使用 `version` 乐观锁或 C++ 单写事务校验。
- 同一险情的指派、关闭和重开命令串行化。
- 事件合并按 `channel_id + event_type` 建立短时锁或数据库约束，避免并发创建两条险情。
- 证据切片按 `idempotency_key` 唯一约束保证只生成一份主证据。
- 通知按 `incident_id + event_id + channel + message_type` 建立幂等键。
- `fg-core` 对 IPC 命令设置超时、重试和幂等键；服务端对重复命令返回缓存结果。浏览器报告运行以请求者身份和 `Idempotency-Key` 为唯一键，在 `fg-data` 中原子创建幂等记录与 run；同键并发只允许一个执行者，完成后重放原 `runId/reportId/report`，不同请求哈希返回冲突。
- 播放和下载不修改险情状态，但 C++ 必须写审计和访问计数。

### 10.4 失败矩阵

| 失败点 | 业务影响 | 恢复策略 |
| --- | --- | --- |
| `fg-core` 崩溃 | 浏览器入口和业务编排暂时不可用 | supervisor 按固定顺序回收 `fg-core`；人工重启后由 supervisor 重新拉起并按持久游标恢复事件 |
| 单个业务模块崩溃 | 对应设备、媒体、数据或运维能力中断 | supervisor 独立重启该模块；`fg-data` 崩溃时额外执行 SQLite 完整性检查 |
| IPC 连接断开 | 页面操作暂时失败 | 自动重连，命令带幂等键重放 |
| IPC 消息过大 | 命令失败 | 限制控制消息大小，媒体走独立流通道 |
| SQLite 写锁或忙 | 短时写入延迟 | 单写队列、busy_timeout、重试并记录等待 |
| SQLite 损坏 | 核心数据不可用 | 停止写入，使用最近备份恢复，保留损坏文件 |
| libav 解码/编码会话失败 | 单个录制或切片失败 | C++ 隔离会话并重试，不影响其他频道 |
| 录像缺失 | 证据不完整 | 尝试设备补录，仍失败则标记部分或失败 |
| 磁盘配额不足 | 新录像无法写入 | 清理非证据录像、告警并停止非关键录制 |
| 外部通知失败 | 险情主流程继续 | `fg-core` 通过 Outbox 重试调度，`fg-egress` 执行网络请求，`fg-data` 记录退避，达到上限进入 `DEAD` |
| Agent 快照或 LLM 调用失败 | 报告事实不完整 | 标记缺失数据并降级为确定性规则报告 |
| Agent 运行失败 | 自动巡检中断 | 记录失败、告警有权限的用户并保留已完成事实 |
| LLM 超时 | 报告生成延迟 | 回退确定性规则和固定结构化结果 |
| `fg-core` 无法连接必要业务模块 | 对应能力不可用 | 显示维护状态，禁止继续提交需要该模块的写操作 |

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
- 只允许 `fg-data` 打开数据库；`fg-core`、其他 C++ 模块和 Python 测试工具都不知道数据库文件句柄或 SQL。
- 数据库文件必须位于本地磁盘，禁止放在 SMB/NFS 共享目录。
- `fg-data` 使用单实例文件锁，防止两个数据库实例同时写库。
- 迁移前自动创建在线备份，迁移失败回滚并使用旧文件启动。
- 备份使用 SQLite Online Backup API 或 `VACUUM INTO`，不直接复制正在写入的数据库文件；目标不可创建或任一数据库失败时返回 `UNAVAILABLE`，删除本次不完整备份并记录失败审计。目标不可创建路径已有 CTest，整机磁盘满/WAL 写满仍未验收。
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
  OPS_ALERT_RULE ||--o{ OPS_ALERT : triggers
  SITE ||--o{ OPS_ALERT : scopes
  USER ||--o{ OPS_ALERT : acknowledges
  USER ||--o{ AUDIT_LOG : triggers
  SITE ||--o{ AGENT_SCHEDULE : schedules
  AGENT_SCHEDULE ||--o{ AGENT_RUN : produces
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
| 配置与密钥 | `provider_config`、`integration_secret` | `fg-egress` 所需的 LLM/Webhook/SMTP/短信配置和 AES-256-GCM 密钥引用 |
| 场所拓扑 | `site`、`area`、`device`、`channel`、`stream`、`device_status` | 四级拓扑和频道码流 |
| 录像 | `recording_policy`、`recording_segment`、`storage_volume` | 策略、分段索引和存储卷 |
| 事件 | `raw_event`、`standard_event`、`event_rule`、`event_rule_version` | 原始事件、标准事件和规则版本 |
| 险情 | `incident`、`incident_event`、`incident_action`、`incident_sla`、`shift`、`shift_handover` | 险情主表、关联、动作、期限和交接 |
| 证据 | `evidence_clip`、`evidence_segment` | 证据元数据和来源分段 |
| 通知 | `outbox_message`、`notification_delivery` | 内部消息和外部通知投递 |
| Agent | `agent_task`、`agent_schedule`、`agent_run`、`agent_finding`、`agent_report`、`agent_report_citation` | 自身任务置顶、固定快照运行、风险发现和报告；位于独立 `agent_scheduler.db`，由 `fg-data` 管理 |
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
| `agent_task` | `UNIQUE(idempotency_key)` + `INDEX(owner_service_id, site_id, pinned, priority)` | 服务主体隔离、自身任务幂等和置顶排序 |
| `provider_config` | `INDEX(enabled)` | `fg-egress` 通过 `fg-core` 读取启用的 Provider 配置 |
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
- `agent_task`、`agent_run`、`agent_finding` 和 `agent_report` 记录 Agent 控制面和固定快照报告轨迹；全部位于独立 `agent_scheduler.db`。
- LLM Provider 配置中非敏感部分由 `fg-data` 保存，密钥由 `fg-data` 使用 AES-256-GCM 加密保存；`fg-egress` 只在单次网络请求期间经 `fg-core` 请求临时取用。
- Agent 报告默认按场所和权限可见，不接受 Agent 直接发布的业务动作。
- `ops_metric_rollup_1m` 保存 1 分钟均值/最大值/最小值，默认保留 30 天。
- `ops_metric_rollup_1h` 保存小时级趋势，默认保留 365 天。
- 当前状态通过 `fg-ops` 内存快照立即返回，不等待 SQLite 聚合完成。
- 指标写入与聚合由 `fg-data` 单写者批量提交，避免高频事务拖慢业务。
- 告警规则、告警状态和确认动作写入 SQLite，并参与审计。
- 权限变更更新 `app_user.authz_version`；`fg-core` 的权限缓存最多保留 30 秒，写操作前重新校验。

容量策略：

- 单机 4～32 个频道，SQLite 业务库保持在本地 SSD。
- 录像和证据文件不进入数据库，数据库体积主要来自事件、审计、任务、指标和 Agent 报告。
- `raw_event`、`standard_event`、`audit_log` 通过定期清理和归档控制体积；不依赖数据库分区。
- `recording_segment` 必须按 `channel_id, started_at, ended_at` 建组合索引。
- 大列表查询必须分页，险情默认按时间和状态排序。
- SQLite 备份、录像目录和证据目录分开管理，避免一起复制导致不一致。
- 迁移、备份、`integrity_check`、WAL checkpoint 和指标聚合全部由 `fg-data` 执行。

## 12. 接口与 IPC 边界

### 12.1 外部 HTTP/WebSocket

产品外部 API 只由 `fg-core` 提供。详细路由见 `contracts/http-api-v2-draft.md`，核心分组：

- 身份与系统：bootstrap、登录、`/api/me`、integrity、backup。
- 设备与预览：channels、devices、HLS session/playlist/segment。
- 事件与险情：事件接入、险情查询和动作、证据下载。
- 权限与审计：root 用户管理、逐用户权限、场所范围和审计。
- 运维：status、metrics、alerts。
- Agent：固定 `POST /api/agent/reports/run` 和报告查询，不提供自由 query。
- WebSocket：`/ws/events`，鉴权、心跳、authz version 撤销和慢客户端断开。

证据下载支持 `HEAD`、单 Range、`206`、`Content-Range` 和 `416`。HLS/证据字节必须从 fg-media 流式代理，不暴露文件路径。

### 12.2 星型 IPC

业务模块只与 fg-core 通信。详细帧格式和方法见 `contracts/ipc-v2-draft.md`。

模块方法族：

- `auth.*`、`topology.*`、`agent.*`、`ops.*` 等无前缀方法：bootstrap、auth、authz、用户、拓扑、事件、险情、证据、Agent 持久化、运维、审计和秘密。
- `device.*`：发现、设备健康、媒体票据、控制、事件候选。
- `media.*`：HLS、切片、证据、录像健康和二进制流。
- `ops.*`：健康输入、状态、快照和规则。
- `egress.*`：LLM、Webhook、SMTP、短信和 allow-list。

禁止 `agent.tool_schema`、`agent.tool_query`、`agent.context.install/revoke`。

### 12.3 IPC 安全

- 运行目录 `0700`，socket `0600`。
- 服务端用 `SO_PEERCRED` 校验 UID/PID/GID。
- JSON 最大 1 MiB，不得承载媒体。
- 媒体使用二进制 chunk/end，有背压、取消和超时。
- 错误不泄露对象存在性、秘密、路径或设备凭据。
- 写请求必须使用幂等键。
- 同一 UID 不是强沙箱；生产部署需要专用服务账号和 OS 权限加固。

## 13. 安全、权限与审计设计

### 13.1 身份认证

- 密码哈希和凭据校验由唯一数据库模块 `fg-data` 完成，使用 `PBKDF2-HMAC-SHA256`（210,000 次迭代、16 字节随机 salt、`CRYPTO_memcmp` 常量时间比较）。
- 由 `fg-core` 负责 HttpOnly、Secure、SameSite Cookie 和 CSRF 防护。
- 会话记录保存在 SQLite，`fg-core` 通过 `auth.validate` IPC 校验；可短时缓存但不作为最终事实。
- 登录失败限流，连续失败写安全事件。
- 浏览器 WebSocket 只接受已认证会话，校验 Origin、CSRF/会话绑定和权限订阅；连接后权限撤销必须使相关订阅失效。
- 入站 Webhook 由 `fg-core` 校验 HMAC、时间戳和防重放窗口；签名密钥由 `fg-data` 加密保存，`fg-core` 仅在验签时临时取用。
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
- 权限变更递增 `app_user.authz_version`，`fg-core` 缓存最多保留 30 秒；写操作前重新校验。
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
- 页面隐藏不能代替 API 检查；`fg-core` 做第一层检查，目标业务模块做第二层检查。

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
- 查询险情、事件、录像、证据和 Agent 报告时，`fg-core` 传入已认证用户 ID，`fg-data` 在 SQLite 查询层强制附加数据范围。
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
- `fg-core` 先执行权限和场所范围校验，再从 `fg-device`/`fg-data` 获取短期加密媒体票据，并把票据交给 `fg-media` 建立 HLS/MP4 会话。
- `fg-media` 从录像盘或证据目录读取媒体，通过 IPC 二进制流发送给 `fg-core`。
- `fg-core` 只转发 HTTP/WebSocket 字节，不解析、不转封装、不落盘。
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
- Agent 巡检、固定快照、报告、引用和任务置顶；不存在 Agent 业务动作确认。
- 保留清理、备份、恢复、SQLite 迁移、LLM Provider 配置和系统配置变更。

所有审计由 `fg-data` 写入 SQLite，包含操作者、动作、资源、结果、时间、请求 ID、来源 IP（如由 `fg-core` 提供）和脱敏详情。审计详情不得包含密码、令牌、完整视频或敏感原始载荷。

### 13.7 数据保护

- 设备凭据只保存在 `fg-device` 的 AES-256-GCM / Linux AES-256-GCM 加密配置或受控凭据存储中，不写入业务数据库明文。
- `fg-device` 为实时媒体生成 `media_stream_ticket`，`fg-data` 为回放和证据生成 `recording_ticket`/`evidence_ticket`；两类票据都使用 `fg-media` 公钥加密并绑定频道、对象、会话和有效期。`fg-core` 只转发票据，不能解密设备地址、文件路径或凭据。
- SQLite 文件放在本地磁盘，由 `fg-data` 管理数据库文件和备份。
- 数据库加密和软件 RAID 不属于 3.0 应用范围；3.0 不提供相关配置、监控、API、`doctor` 字段或验收项。
- 两个数据库文件独立备份、独立完整性检查，不做跨文件事务；Agent 数据丢失不得阻断险情、证据和设备主流程。
- 备份和导出文件视为高敏感文件，访问控制、磁盘保护和传输保护由运维部署环境独立负责。
- 日志脱敏 URL、令牌、密码、手机号和 Authorization 头。
- 客户视频仅按授权使用，测试数据使用模拟或脱敏素材。
- 大模型请求由 `fg-egress` 发起，只发送 `fg-core` 已脱敏的固定快照和固定提示词，禁止原始视频帧、设备凭据和未授权对象。
- `fg-core` 只能读取自身发行包内的前端静态资源，无权读取录像目录、证据目录、数据目录或 SQLite 文件。
- `fg-device` 和 `fg-media` 的协议监听端口必须绑定指定网卡或 VLAN，防火墙仅允许设备网段；禁止绑定 `0.0.0.0` 后无差别暴露。
- `fg-data` 使用参数化 SQL 和固定白名单表/列，不接受任意 SQL、动态表名或动态列名；数据库错误返回统一错误码，不向调用方返回 SQL 细节。

### 13.8 Agent 安全与审计

- Agent 只接收本次授权范围内、由 fg-core 构建的固定快照。
- LLM 不能选择数据源、追加查询、扩大范围、切换身份或调用写操作。
- 报告必须通过 JSON Schema、长度、citation、敏感信息和处置动词校验。
- 校验失败、LLM 失败或未配置时使用规则降级。
- 审计记录请求者、报告类型、场所、时间窗、事实数量、模型/降级状态、报告 ID、风险等级和 trace id。
- 不记录完整提示词、秘密、设备凭据、媒体路径或未授权对象。
- Agent 不存在业务动作单、确认后执行、设备控制或自动处置路径。

## 14. 非功能与验收设计

### 14.1 性能目标

| 指标 | 目标 | 验证方式 |
| --- | --- | --- |
| IPC 控制命令往返 | P95 ≤ 20 ms | 本机压测 |
| 事件接收并落库 | P95 ≤ 2 秒 | 模拟事件压测 |
| 标准事件到险情生成 | P95 ≤ 3 秒 | `fg-core` 规则 + `fg-data` 事务测试 |
| 险情状态变化到前端刷新 | ≤ 2 秒 | IPC 事件 + WebSocket 测试 |
| 规则态势摘要生成 | 数据变化后 ≤ 10 秒 | Agent 无 LLM 规则巡检压测 |
| LLM 增强态势报告 | 异步完成，P95 ≤ Provider 超时 + 10 秒 | 不阻塞规则摘要和业务主流程 |
| Agent 5 分钟规则巡检 | P95 ≤ 5 秒完成 | 模拟 4 路频道、未启用 LLM |
| Agent 快照/LLM 失败降级隔离 | 不影响主险情流程 | 故障注入测试 |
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
- `fg-core` 崩溃后由 supervisor 按 shutdown → SIGTERM → SIGKILL → PID 复核顺序回收；人工重启后恢复事件游标，不自动无界拉起。
- 单个业务模块崩溃后由 supervisor 独立重启；若 `fg-data` 崩溃，重启时执行 SQLite 完整性检查。
- libav 解码/编码会话失败只影响对应录制/切片任务。
- SQLite WAL 损坏时可以从最近在线备份恢复。
- 运维指标写入失败不阻断业务流程，但必须产生健康告警。
- Agent 自动巡检失败不阻断险情、设备和录像主流程，但必须记录失败并告警。
- Agent 固定快照报告、validator、规则降级和引用写入具备幂等性和重试能力。
- 监控 WebSocket 断开后前端重新拉取快照，不依赖历史推送。
- 录像索引和实际文件可通过对账任务修复。
- `fg-data` 通过单实例锁防止两个进程同时写数据库。
- 关闭系统时 supervisor 先停止 `fg-core` 的新任务领取和浏览器入口，再通知各模块完成 drain，最后由 `fg-data` checkpoint WAL 并安全关闭 SQLite。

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
- `fg-core` 请求量、WebSocket 连接数、错误率、字节代理背压和 Agent 降级次数。
- 服务器 CPU、内存、网络、磁盘 IO 和主机负载。
- 权限缓存命中率、`authz_version` 变更和 403 拒绝次数。
- Agent 快照构建成功率、平均耗时、LLM 失败率、规则降级率、报告发布数和引用完整率。

所有日志必须带 `trace_id`、`request_id`、`ipc_request_id` 和业务对象 ID。产品进程统一输出 JSON 行；Python 测试工具日志也应携带同一追踪 ID。

### 14.4 验收场景

当前纯 C++ 短时全流程：

1. supervisor 启动六个直接子模块（`fg-core`、`fg-data`、`fg-device`、`fg-media`、`fg-ops`、`fg-egress`），不启动 Python。
2. root 初始化、登录、`/api/me`。
3. 4 路模拟 RTSP、频道和设备列表。
4. HLS playlist 和分片。
5. 模拟事件生成险情。
6. MP4 证据生成、`HEAD`、Range、206、416、下载和 SHA-256。
7. 权限、场所范围和越权拒绝。
8. 运维状态、WebSocket 鉴权、心跳和权限化通知。
9. Agent 固定快照、规则报告、持久化、查询和越权 citation 拒绝。
10. 停止后 PID、进程组、UDS、TCP 和模拟器进程回收。

短时全流程不执行的发布前门禁：

- 两小时稳定性压测。
- 真实摄像头兼容矩阵。
- 真实摄像头 HLS AAC/非 AAC 编码矩阵、浏览器端音频播放和长时音画同步。
- fg-core 长时间慢客户端和网络抖动验证。

本阶段未执行两小时稳定性测试、真实摄像头兼容矩阵和真实目标机 `.deb` 回滚/加固版 purge；真实安装与覆盖升级已完成。

## 15. 开发落地顺序

| 阶段 | 内容 |
| --- | --- |
| M0 | 冻结 ADR、IPC v2、HTTP v2、Agent Snapshot 和测试边界 |
| M1 | Qt HTTP/WS 原型；验证 keep-alive、SPA、HLS 流、Range、背压和慢客户端 |
| M2 | 建立 supervisor、fg-core、fg-egress 骨架和 doctor |
| M3（历史迁移阶段） | 四个现有模块迁移到 v2 星型 IPC；当前已由后续里程碑取代 |
| M4 | fg-core 迁移登录、频道、HLS、险情、证据、权限、运维和 WS |
| M5 | 删除 Agent tool-call，完成固定快照、validator 和规则降级 |
| M6 | 纯 C++ 短时 E2E 和停止回收 |
| M7 | 删除 Python 产品运行时，只保留模拟器和测试工具 |

M1 不通过时先修改 ADR；M6 不通过时不得宣称纯 C++ 完成。

## 16. 已确定决策

> 结构决策的索引、理由和替代项见 [`../decisions/README.md`](../decisions/README.md)。本节只保留业务数据设计摘要。

| 主题 | 结论 |
| --- | --- |
| 产品运行时 | 纯 C++ 七进程总分拓扑 |
| 业务入口 | 只有 fg-core 提供浏览器 HTTP/WebSocket |
| IPC | 星型 Unix Domain Socket；supervisor 不代理业务 |
| 数据库 | 只有 fg-data 打开 SQLite |
| 媒体 | 只有 fg-media 读取媒体/证据并直接链接系统 libav |
| 设备 | 只有 fg-device 接 ONVIF/GB28181/RTSP 控制和设备凭据 |
| 外部网络 | 只有 fg-egress 发起 LLM/Webhook/SMTP/短信 |
| Agent | 固定快照 + 固定提示词 + 固定 JSON + validator + 规则降级；无 tool-call |
| 权限 | 唯一 root；非 root 逐用户逐项授权；无角色模板 |
| 预览授权 | `media.preview.view` + 场所范围；`ops.server.view` 不参与 |
| 证据下载 | `evidence.view + evidence.export` |
| 编译器 | Ubuntu 原生 GCC/G++ 15.2，C++20；无 Windows 交叉工具链 |
| 第三方 | Ubuntu 系统 Qt/OpenSSL/libav；仓库内 SQLite amalgamation；包和许可证可追溯 |
| 本阶段测试 | 短时全流程；不执行两小时压测和真实摄像头矩阵 |

## 17. 结论

产品采用“总分结构”的纯 C++ 后端：

```text
factoryguard-supervisor
├── fg-core
├── fg-data
├── fg-device
├── fg-media
├── fg-ops
└── fg-egress
```

- supervisor 管生命周期，不承载业务。
- fg-core 管浏览器入口、字节代理和业务编排。
- 数据、设备、媒体、运维和外部网络各自独立进程，只与 fg-core 星型通信。
- 只有 fg-data 打开 SQLite，只有 fg-media 读取媒体，只有 fg-device 接设备协议，只有 fg-egress 发起外部网络。
- Agent 是固定快照驱动的报告生成器，不存在自主查询或自动处置。
- Python 只作为模拟器、黑盒测试和开发工具，不属于产品运行时。

代码主体已切换为纯 C++，但验收状态必须以实现状态文档和短时全流程报告为准。未执行的测试、真实摄像头兼容性和长期稳定性不得宣称通过。

## 附录 A. 图件索引

| 图号 | 图名 | Mermaid 类型 | 所在章节 |
| --- | --- | --- | --- |
| D3-01 | 业务用例图 | `flowchart` | 4.3 |
| D3-02 | 业务域划分图 | `flowchart` | 4.4 |
| D3-03 | 系统上下文与 IPC 数据边界 | `flowchart` | 5.2 |
| D3-04 | supervisor、fg-core 与独立业务模块总体数据流 | `flowchart` | 5.3 |
| D3-05 | 事件接入与标准化流程 | `flowchart` | 6.2 |
| D3-06 | 实时预览与回放数据流 | `sequenceDiagram` | 7.3 |
| D3-07 | 自动切片数据流 | `sequenceDiagram` | 7.4 |
| D3-08 | 险情状态机 | `stateDiagram-v2` | 8.1 |
| D3-09 | 险情端到端活动流 | `flowchart` | 8.3 |
| D3-10 | 通知 Outbox 流程 | `flowchart` | 8.7 |
| D3-11 | Agent 固定快照与态势报告数据流 | `sequenceDiagram` | 9.5 |
| D3-12 | 核心实体关系图 | `erDiagram` | 11.1 |
| D3-13 | 运维监控数据流 | `sequenceDiagram` | 5.5 |
| D3-14 | Agent 主动巡检流程 | `flowchart` | 9.6 |

## 附录 B. Mermaid 使用说明

- 本文所有图均为 Mermaid 源码，可直接在 GitHub、GitLab、VS Code Markdown Preview、Typora、Obsidian 或支持 Mermaid 的文档平台渲染。
- 3.0 的边界图为架构图；每个子模块通过自身 UDS 与 `fg-core` 星型通信，IPC 不占用网络端口。只有 `fg-device` 可接触设备协议，`fg-media` 负责媒体接收，`fg-egress` 独占出站网络。
- 若渲染器不支持 `erDiagram` 或 `stateDiagram-v2`，升级 Mermaid 版本，或仅复制对应代码块到 Mermaid Live Editor 预览。
- 图中节点使用中文显示名，实体和字段使用英文，便于后续映射数据库和代码。
- 修改业务对象或状态时，应同步修改本文、数据库迁移、OpenAPI、前端状态和测试用例，避免文档与实现漂移。
