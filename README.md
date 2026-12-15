# FactoryGuard 智守

FactoryGuard 智守是面向商户店主、物业和安保负责人的多摄像头、多区域智能安防平台，
正在从视频监控中心演进为多源工业安全事件接入、关联研判和人工处置平台。

本仓库按产品代际拆分分支。GitHub 默认分支 `master` 只保存已经封存的版本归档和
仓库级说明；当前活跃开发分支是 `develop`，正在推进 FactoryGuard 3.1。`master` 与
`develop` 不是同一棵源码树，`master` 根目录没有 `cpp/`、`web/`、`contracts/`、
`packaging/` 或 `test/`，这些内容按版本存放在 `2.0/` 和 `3.0/` 目录中，或在
`develop` 上继续开发。

## 仓库导航

| 入口 | 当前内容 | 状态 |
| --- | --- | --- |
| `master` | 根说明、`2.0/` 归档、`3.0/` 归档、许可证 | 默认分支；版本归档，不用于日常开发 |
| [`2.0/`](2.0/) | 2.0.0 源码、测试、部署、证据、设计及全周期文档 | 已封存；可追溯，但不是最终生产放行版本 |
| `v2.0.0` | 2.0.0 原始完整源码快照标签 | 精确回溯基线 |
| [`3.0/`](3.0/) | 3.0 纯 C++ 七进程源码、Vue 控制台、契约、测试、打包、文档和验收记录 | 已封存；3.0 开发已结束，不是生产放行声明 |
| `develop` | 3.1 活跃开发基线；当前仍保留 3.0 源码并完成 Phase 0 契约与设计 | 活跃开发；3.1 Phase 1 尚未开始，3.1 业务尚未实现 |

> 如果要查看或运行 FactoryGuard 3.0，直接阅读 [`3.0/README.md`](3.0/README.md)
> 或切换到 `master` 后进入 `3.0/`。如果要参与 3.1 开发，请切换到 `develop`，
> 并阅读该分支的
> [`README.md`](https://github.com/MinOS-WJ/FactoryGuard/blob/develop/README.md)。

## FactoryGuard 3.0 归档

FactoryGuard 3.0 面向 Linux x86_64，正式运行和预编译 tar.gz 交付基线为
**Ubuntu 26.04 LTS x86_64**；Ubuntu 24.04 LTS 仅作为最低源码兼容构建基线。
Ubuntu 22.04 及更早版本、其他发行版和非 x86_64 架构不在当前支持范围内。

3.0 开发已于 2026-12-15 结束，并原样归档到 `master:3.0/`。归档源提交为
`735c90a6daa3a598f409e15e2176f448cb6e7001`（原 `develop` 3.0 最终提交），
不包含之后在 `develop` 上编写的 3.1 Phase 0 文档。完整范围、排除项和验证边界见
[`3.0/ARCHIVE_MANIFEST.md`](3.0/ARCHIVE_MANIFEST.md)。

### 3.0 架构与能力

产品运行时为纯 C++ 七进程总分结构：

```text
factoryguard-supervisor
├── fg-core      浏览器 HTTP/WebSocket、HLS/证据代理、业务编排、Agent 快照
├── fg-data      唯一 SQLite、权限、险情、审计、Agent 持久化、密钥密文
├── fg-device    ONVIF、GB/T 28181、RTSP 控制、发现、媒体票据
├── fg-media     RTSP/RTP、系统 libav、录像、HLS、MP4、媒体文件
├── fg-ops       /proc 主机指标、模块健康、阈值判断
└── fg-egress    LLM、Webhook、SMTP、短信、URL allow-list
```

关键边界：

- 浏览器只访问 `fg-core`，业务模块只通过受权限保护的 Linux Unix Domain Socket
  与 `fg-core` 通信，形成星型拓扑；
- 只有 `fg-data` 可以打开 SQLite，只有 `fg-media` 可以读取媒体和证据文件，只有
  `fg-device` 可以接摄像头协议，只有 `fg-egress` 可以发起外部应用网络请求；
- Python、Node.js、Playwright、MediaMTX 和合成媒体只用于模拟器、黑盒测试和开发
  验证，不进入产品启动链、产品网络路径或安装载荷；
- Agent 使用固定状态快照、固定提示词和固定 JSON 报告，不存在 tool-call、自主查询、
  历史会话、设备控制或自动处置。

3.0 归档时已记录七工程构建与 CTest `14/14`、Ruff、mypy、pytest `46 passed`、
Vue 生产构建、ASan/UBSan/LSan、Valgrind、clang-tidy、Playwright、full-flow smoke 和
30 分钟四路合成源稳定性验证；最终 clean tar.gz 已在本机完成包内 smoke、安装、监听
配置、七进程启动、卸载前备份、完整清理、重装恢复和恢复后启动验证。卸载器将数据、
日志和配置备份到安装用户 HOME 的 `factoryguard-backups/`，校验成功后才清理原安装
内容。

3.0 归档仍不是生产放行声明。下游真实摄像头与厂商协议矩阵、真实企业
LLM/SMTP/短信网关、两小时稳定性、tar.gz 升级/回滚以及另一台干净
Ubuntu 26.04 主机的安装/卸载恢复均未完成，不能把自动化测试结果写成现场验收通过。

3.0 归档入口：

- [3.0 产品说明与快速开始](3.0/README.md)
- [3.0 架构文档索引](3.0/docs/architecture/README.md)
- [3.0 纯 C++ 实现状态](3.0/docs/architecture/FactoryGuard_智守3.0_纯C++实现状态.md)
- [3.0 验收报告](3.0/docs/testing/验收报告.md)
- [3.0 Ubuntu 部署与打包说明](3.0/packaging/linux/README.md)
- [3.0 测试入口](3.0/test/README.md)
- [3.0 归档清单](3.0/ARCHIVE_MANIFEST.md)

## FactoryGuard 3.1 开发状态

`develop` 已进入 FactoryGuard 3.1 开发，目标是在 3.0 纯 C++ 七进程底座上增加多源
工业安全接入、确定性规则、统一险情和无状态 AI 辅助。

当前只有 Phase 0 完成：

- 已建立 Ingress、SourceType、Telemetry、RiskRule、Incident/AI Assist 目标契约；
- 已补充 HTTP、IPC、权限和错误码目标增量；
- 已编写 SQLite 迁移设计、架构设计基线和基线验证记录；
- 所有 3.1 目标契约仍标记为 `DRAFT / TARGET / NOT IMPLEMENTED`。

Phase 1（Source 注册与 Ingress 接收）尚未开始，3.1 业务代码尚未实现。下一步应严格
按阶段顺序推进，不跳过 Ingress、规则和审计基础直接开发前端或 AI。3.1 设计基线
继续遵守七进程、单 SQLite、单媒体读取、单摄像头协议和单出站边界，不新增
`fg-ingress` 或 `fg-integration`，不把 Python 重新引入产品运行时。

`develop` 关键文档：

- [3.1 开发分支说明](https://github.com/MinOS-WJ/FactoryGuard/blob/develop/README.md)
- [3.1 Phase 0 基线](https://github.com/MinOS-WJ/FactoryGuard/blob/develop/docs/architecture/FactoryGuard_智守3.1_Phase0基线.md)
- [3.1 多源安全接入与 AI 辅助设计基线](https://github.com/MinOS-WJ/FactoryGuard/blob/develop/docs/architecture/FactoryGuard_智守3.1_多源安全接入与AI辅助设计基线.md)
- [3.1 SQLite 迁移设计](https://github.com/MinOS-WJ/FactoryGuard/blob/develop/docs/architecture/FactoryGuard_智守3.1_SQLite迁移设计.md)
- [3.1 契约目录](https://github.com/MinOS-WJ/FactoryGuard/blob/develop/contracts/README.md)

## FactoryGuard 2.0.0 归档

2.0 是 Windows 单机版本，采用 Python 3.11+、PySide6 Qt Widgets、FFmpeg
子进程、JSON 配置、SQLite 和本地媒体文件。主要能力包括：

- ONVIF 自动发现、GB/T 28181 设备注册和手工 RTSP 接入；
- “场所 → 区域 → 摄像头 → 码流”多层管理，单路预览和最多四路画面墙；
- 本地规则问答，以及可选的 OpenAI Chat Completions 兼容文本增强；
- 险情上报、确认、处置、误报、重新打开和审计留痕；
- Webhook、SMTP、短信通知、本地备份与安全恢复；
- 不包含视觉模型、ONNX Runtime、目标检测或自动处置能力。

完整产品能力、Windows 环境要求、安装和测试命令以
[`2.0/README.md`](2.0/README.md) 为准。归档入口如下：

- [2.0 产品说明与快速开始](2.0/README.md)
- [2.0 文档中心](2.0/docs/README.md)
- [部署手册](2.0/docs/operations/01-deployment.md)
- [用户手册](2.0/docs/operations/02-user-guide.md)
- [测试报告](2.0/docs/testing/03-test-report.md)
- [系统设计报告](2.0/FactoryGuard_DESIGN_REPORT.md)
- [全周期标准化文档包](2.0/项目全周期文档/README.md)
- [归档清单、目录范围与交付状态](2.0/ARCHIVE_MANIFEST.md)

2.0 已完成开发方自动化测试、真实媒体接入验证和截图/录屏证据整理，但归档文档
明确记录了独立虚拟机验收未通过、Qt6Core 稳定性异常和 Windows Defender 隔离等
阻断问题。因此，`master` 中的 2.0 是“已封存、可追溯、可复现”的版本基线，不等同
于已通过最终生产放行。2.0 的验证结论不能替代 3.0/3.1 的 Linux 验收。

2.0 将 API Key 和设备密码直接保存在本地 JSON 配置文件中，只适合受控的小规模单机
部署，部署时必须限制配置文件权限并避免随项目分发。客户原始监控视频、数据库、
运行日志、备份、构建产物和密钥未提交到仓库。`v2.0.0` 标签保存原始快照；`master`
的 `2.0/` 目录在该快照之上增加了归档清单、设计阶段报告和可复现校验资料。

## 分支、交付与审核规则

- `master` 只接收经过审核的版本归档和仓库级说明更新，不用于日常开发；
- `develop` 是 FactoryGuard 3.1 的日常开发和集成入口，不等同于已归档稳定版本；
- 远程长期分支只保留 `master` 和 `develop`；如确需短期特性分支，完成后应合入目标
  分支并删除，不建立额外长期并行分支；
- 禁止 force push，禁止未经审核直接提交到 `master`；
- 合入 `master` 前必须按相应审核域完成审核意见闭环，并由两位审核人明确通过。
  审核流程见
  [`docs/reviews/00_审核流程.md`](https://github.com/MinOS-WJ/FactoryGuard/blob/develop/docs/reviews/00_审核流程.md)。

预编译包、测试运行时、构建产物、数据库、密钥、日志、媒体和证据文件均属于本地
交付或运行数据，不提交到 Git。具体交付状态只以对应版本的验收记录和归档清单为准。

## 许可证

本仓库及归档版本采用 [MIT License](LICENSE)。Qt、OpenSSL、系统 libav、SQLite 和
前端依赖按各自许可证处理；最终 Linux 分发组合必须在发布前复核，并记录在对应版本
的 `THIRD_PARTY_NOTICES.md`。
