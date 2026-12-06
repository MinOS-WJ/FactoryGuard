# FactoryGuard 智守

FactoryGuard 智守是面向商户店主、物业和安保负责人的多摄像头、多区域智能安防平台。

本仓库按产品代际拆分分支。当前 GitHub 默认分支是 `master`，只保存已封存的
FactoryGuard 2.0.0 归档；FactoryGuard 3.0 的源码、测试和文档全部位于
`develop`。两个分支不是同一棵源码树，`master` 检出内容也不是 3.0 的子集。

## 仓库导航

| 入口 | 当前内容 | 状态 |
| --- | --- | --- |
| `master` | 根说明、`2.0/` 归档、许可证 | 默认分支；版本归档，不用于日常开发 |
| [`2.0/`](2.0/) | 2.0.0 源码、测试、部署、证据、设计及全周期文档 | 已封存；可追溯，但不是最终生产放行版本 |
| `v2.0.0` | 2.0.0 原始完整源码快照标签 | 精确回溯基线 |
| `develop` | 3.0 的 C++、Vue、契约、测试、打包和架构文档 | 活跃开发；尚未归档到 `master`，不是稳定发布版 |

> 如果要查看或运行 FactoryGuard 3.0，请先切换到 `develop`，并阅读该分支的
> [`README.md`](https://github.com/MinOS-WJ/FactoryGuard/blob/develop/README.md)。
> 在 `master` 中找不到 3.0 的 `cpp/`、`web/`、`contracts/`、`packaging/` 或
> `test/`，这是预期的版本隔离，不是文件丢失。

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

### 归档状态

2.0 已完成开发方自动化测试、真实媒体接入验证和截图/录屏证据整理，但归档
文档明确记录了独立虚拟机验收未通过、Qt6Core 稳定性异常和 Windows Defender
隔离等阻断问题。因此：

- `master` 中的 2.0 是“已封存、可追溯、可复现”的版本基线；
- 它不等同于已通过最终生产放行；
- 不能使用 2.0 的测试结论替代 FactoryGuard 3.0 的 Linux 验收；
- 2.0 将 API Key 和设备密码直接保存在本地 JSON 配置文件中，只适合受控的
  小规模单机部署，部署时必须限制配置文件权限并避免随项目分发。

客户原始监控视频、数据库、运行日志、备份、构建产物和密钥未提交到仓库。
`v2.0.0` 标签保存原始快照；`master` 的 `2.0/` 目录在该快照之上增加了归档
清单、设计阶段报告和可复现校验资料。

## FactoryGuard 3.0 开发状态

FactoryGuard 3.0 是面向 Linux x86_64 的 NVR、险情处置和安全态势平台，当前
仅在 `develop` 分支维护。产品后端采用
`factoryguard-supervisor + 6 个子模块` 的七进程结构：

```text
factoryguard-supervisor
├── fg-core      浏览器 HTTP/WebSocket、HLS/证据代理、业务编排
├── fg-data      唯一 SQLite、权限、审计、密钥密文和备份
├── fg-device    ONVIF、GB/T 28181、RTSP 控制与媒体票据
├── fg-media     RTSP/RTP、系统 libav、HLS、录像和 MP4 证据
├── fg-ops       /proc 主机指标、模块健康和阈值判断
└── fg-egress    LLM、Webhook、SMTP、短信和 URL allow-list
```

关键边界：

- 浏览器只访问 `fg-core`，业务模块只通过受权限保护的 Unix Domain Socket
  与 `fg-core` 通信；
- 只有 `fg-data` 可以打开 SQLite，只有 `fg-media` 可以读取媒体和证据文件；
- Python、Node.js、Playwright、MediaMTX 和合成媒体只用于模拟器、黑盒测试和
  开发验证，不进入产品启动链、产品网络路径或安装载荷；
- 当前正式运行与预编译 tar.gz 交付基线为 **Ubuntu 26.04 LTS x86_64**；
  Ubuntu 24.04 LTS 仅作为最低源码兼容构建基线。Ubuntu 22.04 及更早版本、
  其他发行版和非 x86_64 架构不在当前支持范围内。

3.0 当前已有合成 RTSP/HLS、AAC 解码、事件与险情、MP4 证据、权限、固定快照
Agent、Provider 代码链路和包内七进程 smoke 的验证记录。真实摄像头与厂商协议
矩阵、真实企业 AI/SMTP/短信网关、两小时稳定性、另一台干净 Ubuntu 26.04
主机的安装/卸载恢复仍未验收，不能表述为已生产放行。

3.0 的准确状态以以下 `develop` 文档为准：

- [3.0 当前开发说明](https://github.com/MinOS-WJ/FactoryGuard/blob/develop/README.md)
- [Linux 平台支持基线](https://github.com/MinOS-WJ/FactoryGuard/blob/develop/docs/architecture/FactoryGuard_智守3.0_Linux平台支持基线.md)
- [纯 C++ 当前实现状态](https://github.com/MinOS-WJ/FactoryGuard/blob/develop/docs/architecture/FactoryGuard_智守3.0_纯C++实现状态.md)
- [测试入口与测试材料](https://github.com/MinOS-WJ/FactoryGuard/blob/develop/test/README.md)
- [当前验收报告](https://github.com/MinOS-WJ/FactoryGuard/blob/develop/docs/testing/验收报告.md)

## 分支与审核规则

- `master` 只接收经过审核的版本归档和仓库级说明更新，不用于日常开发。
- `develop` 是 3.0 的日常开发和集成入口，不等同于已归档稳定版本。
- `feat/`、`fix/`、`docs/`、`chore/` 是短期变更分支；完成后应合入目标分支并
  删除，不建立长期并行分支。
- 禁止直接提交到 `master`，禁止 force push。
- 合入 `master` 前必须完成对应审核域的明确审核意见闭环，并由两位审核人明确
  批准。审核流程见
  [`docs/reviews/00_审核流程.md`](https://github.com/MinOS-WJ/FactoryGuard/blob/develop/docs/reviews/00_审核流程.md)。

预编译包、测试运行时、构建产物、数据库、密钥、日志、媒体和证据文件均属于
本地交付或运行数据，不提交到 Git。具体交付状态只以对应分支的验收记录为准。

## 许可证

本仓库及归档版本采用 [MIT License](LICENSE)。
