# FactoryGuard 智守 3.0 答辩资料

本目录用于毕业论文、课程设计、项目答辩、演示 PPT 和展板素材整理。所有材料应以当前 Ubuntu 工作区的代码和验收记录为准，不能把设计目标写成已实现能力。

## 项目基本信息

| 项目名称 | 项目技术栈 |
| --- | --- |
| **FactoryGuard 智守 3.0** | C++20、Qt 6 Core/Network/HttpServer/WebSockets、Linux Unix Domain Socket、系统 libav（pkg-config）、SQLite amalgamation、OpenSSL 3、Linux `/proc`、Vue 3 + TypeScript + Vite + Element Plus、CTest、Python 模拟器与黑盒测试工具 |

## 团队分工

当前项目团队为两人。两人共同负责关键决策、代码审核、验收和答辩，不把四个技术审核域写成四名成员。

| 成员 | 主责方向 | 交叉职责 |
| --- | --- | --- |
| 成员 A | 系统架构、supervisor、`fg-core`、`fg-data`、`fg-ops`、`fg-egress`、UDS、安全边界、数据与备份 | 复核设备/媒体/前端的接口边界和验收证据 |
| 成员 B | `fg-device`、`fg-media`、系统 libav、HLS、MP4 证据、模拟器、Vue 控制台、短时 E2E 与部署验证 | 复核架构/后端/数据的安全边界和事实声明 |

答辩分工建议：成员 A 主讲架构演进、进程隔离、UDS、数据所有权、Agent 安全边界和故障模型；成员 B 主讲媒体主链、设备接入、HLS/MP4 证据、前端交互、端到端验证和部署测试包。两人都必须能够回答对方主责方向的基础问题。

## 项目定位

本项目不是“前端页面 + CRUD + 调用大模型 API”的演示型作品，而是一个面向 Ubuntu 单机部署的工业视频安全运行时：

> **用多进程 C++ 隔离设备、媒体、数据、运维和外部网络能力，用有权限边界的 UDS 协议把它们组织成可审计的业务主链，再用受控安全 Agent 解释当前授权快照。**

答辩时应优先强调系统边界、媒体主链、权限链路和可复现证据，而不是堆砌“大模型”字样。项目即使不依赖大模型 API，也具备独立的系统工程价值。

## 推荐题目

**基于多进程 C++ 与可审计安全 Agent 的工厂安全智守系统设计与实现**

**——面向实时视频、险情证据与可审计状态解释**

**——FactoryGuard 智守 3.0**

英文题目：

**Design and Implementation of a Factory Safety Intelligent Guard System Based on Multi-process C++ and an Auditable Safety Agent**

采用该题目的原因：

- “多进程 C++”是系统真正的工程底座，不是实现细节；它对应 supervisor 直接管理六个子模块、总计七个产品进程、typed UDS、独立 doctor 和故障隔离；
- “可审计安全 Agent”对应授权快照、固定意图、事实引用、coverage、validator、规则降级和外发草稿审核，而不是“调用一次模型 API”；
- “工厂安全智守系统”覆盖实时视频、险情、证据、权限、运维和态势解释，业务闭环完整；
- 自然语言意图识别仍然保留在摘要、关键词和系统设计中，但不把主标题写成通用 NLP，避免被误读为语言模型套壳。

## 技术硬核点

| 维度 | 常见演示型方案 | FactoryGuard 智守 3.0 |
| --- | --- | --- |
| 运行时 | Python/Java 单体 Web 服务为主 | C++20 原生运行时，supervisor + 六个直接子模块，总计七个产品进程 |
| 内部调用 | 同进程函数调用或普通 HTTP | 受权限保护的 Linux UDS + typed v2 帧 + 二进制 transfer |
| 媒体 | 上传文件、第三方播放器或 FFmpeg CLI | `fg-media` 直接链接系统 libav，处理 RTSP、HLS、MP4 证据和 SHA-256 |
| 数据 | 多模块共享 ORM/数据库 | 只有 `fg-data` 打开 SQLite，其他模块通过 IPC 请求 |
| 设备 | 前端或后端直接调用 SDK | `fg-device` 独占设备协议、设备凭据和媒体票据 |
| Agent | 自由 prompt + tool-call + 模型自选数据 | 当前授权快照 + 固定意图 + 模板 + citation/coverage/validator + 规则降级 |
| 外发 | 模型直接决定收件人和内容 | 固定模板草稿 + 自审核 + 内容哈希 + 一次性确认令牌 + `fg-egress` |
| 验证 | 页面截图或手工演示 | 七工程独立构建、CTest、四路合成 RTSP/HLS、30 分钟稳定性观察、MP4 哈希、权限负向测试、数据库备份、短时全流程和 DeepSeek 官方 `deepseek-flash` 双格式 smoke |

说明：表中 Agent 的固定意图问询、citation/coverage 和前端问询边界已实现并有本地 CTest/Playwright 证据；固定快照规则报告、validator、规则降级、报告持久化以及邮件草稿/自审核/一次性确认/Outbox 组件链也已实现并有本地验证。具体状态以本文件“当前能力状态”和验收报告为准。

## 统一口径

- 产品运行时：七个独立 C++ 进程组成总分结构，Python 只保留为模拟器、黑盒测试和开发工具。
- 浏览器入口：`fg-core` 统一提供 HTTP、WebSocket、HLS 和证据字节代理。
- 内部通信：仅通过受权限保护的 Linux Unix Domain Socket。
- 数据所有：只有 `fg-data` 打开 SQLite。
- 媒体所有：只有 `fg-media` 读取媒体/证据文件并直接链接系统 libav。
- 设备边界：只有 `fg-device` 接触摄像头协议和设备凭据。
- 外发边界：只有 `fg-egress` 发起 LLM、Webhook、SMTP 和短信出站请求。
- Agent 定位：可审计的受控状态解释与外发草稿组件，不是自主智能体。它使用一次性授权快照、固定意图、模板回答、citation/coverage 校验和规则降级，不采用 tool-call，不自主查询，不控制设备，不自动处置。
- 前端：Vue 3 + TypeScript + Vite + Element Plus 控制台。
- 部署经济性：以 C++20 + Linux 原生运行时降低单位边缘节点的边际部署成本和运行不确定性；这里的“廉价部署”指同功能、同硬件、同负载下更少的运行时层级、更可控的资源和更短的恢复路径，不等于开发成本更低，也不等于已经完成成本量化。

## 当前能力状态

| 状态 | 内容 |
| --- | --- |
| 已实现并有本地验证 | 七进程启动与停止、UDS 星型通信、`fg-data` 独占 SQLite、`fg-media` 独占媒体文件、四路合成 RTSP/HLS、30 分钟四路稳定性观察、事件转险情、MP4 证据与 SHA-256、权限化 WebSocket、固定快照规则/Provider 报告、固定意图问询与前端问询卡片、Provider 管理路由、DeepSeek 官方 `deepseek-flash` 双格式真实 smoke、Webhook allow-list、SMTP 底层传输与本地 SMTPS TLS 夹具、邮件草稿/自审核/一次性确认/Outbox 投递、数据库完整性与备份 |
| 已设计，尚待实现和验证 | 前端邮件操作页和现场邮件演示流程；开放域对话与多轮历史提示词拼接不在当前能力范围 |
| 未实现或未验证 | 通用 NLP、模型训练、开放域自由对话、多轮历史提示词拼接、其他企业 Provider/代理、SMTP/短信网关联调、SMTP STARTTLS 过程夹具、AUTH LOGIN/OAuth2、投递回执、真实摄像头兼容矩阵、真实设备音频编码矩阵、浏览器端音频播放、两小时稳定性、异常故障注入、真实目标机 `.deb` 回滚、加固版 purge 和重启后的 systemd 自启动；真实安装与覆盖升级已完成 |

邮件 C++ 组件链已验证到 `CONFIRMED + queued`、Outbox SMTP 成功/拒绝/超时和状态持久化；前端页面、真实企业 SMTP 和现场投递仍未验收。现场不得把本地夹具或确认动作写成“邮件已发送”。

## 资料目录

| 文件 | 用途 |
| --- | --- |
| `01_题目与摘要.md` | 最终题目、中英文摘要、关键词、创新点和范围边界 |
| `02_系统设计与技术路线.md` | 总体架构、进程职责、Agent 数据流、外发安全流程和主要技术 |
| `03_演示脚本与验收口径.md` | 演示步骤、已实现能力与待实现能力的演示口径、降级方案 |
| `04_答辩问答.md` | 技术追问、真实性边界和建议回答 |
| `05_论文与展示素材清单.md` | 论文章节、图纸、截图、PPT 和展板清单 |
| `06_行业调研与技术研究说明.md` | 行业问题、研究问题、技术路线、替代方案和工程能力证据 |
| `07_工业化工程能力与技术深度.md` | 系统不变量、故障模型、工业化验收维度、技术差异和答辩表达模板 |
| `../architecture/FactoryGuard_智守3.0_Python2.0到C++3.0架构演进复盘.md` | 2.0 历史故障证据、从单进程 Python 到多进程 C++ 的重构过程、收益与风险 |
| `../architecture/FactoryGuard_智守3.0_自然语言Agent与外发安全设计.md` | 固定意图问询、授权快照、外发草稿、自审核和确认流程的设计与实现边界 |
| `../architecture/FactoryGuard_智守3.0_LLM应用质量与评测设计.md` | LLM 应用任务、上下文最小化、结构化输出、质量评测和版本回归的设计基线 |

## 状态来源

状态口径以以下文档为准：

- `../testing/验收报告.md`
- `../testing/已知问题.md`
- `../architecture/FactoryGuard_智守3.0_纯C++实现状态.md`
- `../architecture/FactoryGuard_智守3.0_自然语言Agent与外发安全设计.md`
- `../architecture/FactoryGuard_智守3.0_LLM应用质量与评测设计.md`

答辩材料可以概括已实现主链和明确标注的设计目标，但不得把未执行的两小时稳定性、真实摄像头兼容、真实设备音频编码矩阵、浏览器端音频播放、其他企业 Provider/代理、SMTP/短信网关联调、前端邮件操作页和现场投递写成已通过。DeepSeek 官方 `deepseek-flash` 双格式 smoke 只证明该 Provider 的报告调用路径，不能扩大为其他厂商、余额/429 限流、代理或现场网络已验收；合成 RTSP 的首分片 AAC→HLS 转封装与解码通过也不能扩大解释为真实摄像头音频矩阵通过。
