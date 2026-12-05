# FactoryGuard 智守

FactoryGuard 智守是面向商户店主、物业和安保负责人的多摄像头、多区域智能安防平台。

本仓库使用 `master` 保存已封存、可追溯的稳定版本归档；`develop` 用于下一版本开发。两个分支承担不同职责，不应把开发分支内容直接视为生产放行版本。

## 分支与版本布局

| 目录或分支 | 用途 |
| --- | --- |
| `master` | 稳定版本归档入口。当前包含 FactoryGuard 2.0.0 归档，不包含 3.0 产品源码。 |
| [`2.0/`](2.0/) | FactoryGuard 2.0.0 完整源码、部署资料、测试证据、设计文档和全周期文档归档。 |
| `develop` | FactoryGuard 3.0 当前开发分支。3.0 源码、测试、文档和交付验证在该分支仓库根目录维护。 |
| `v2.0.0` | FactoryGuard 2.0.0 原始完整快照标签，可作为精确回溯基线。 |

短生命周期的 `feat/`、`fix/`、`docs/`、`chore/` 分支只用于隔离单个变更。变更完成审核并合入目标分支后，应删除对应短分支，不将其作为长期版本入口。

## FactoryGuard 2.0.0

2.0 归档对应标签 `v2.0.0`，包含：

- [2.0 产品说明与快速开始](2.0/README.md)
- [2.0 开发与运维文档](2.0/docs/README.md)
- [2.0 全周期标准化文档包](2.0/项目全周期文档/README.md)
- [系统设计报告](2.0/FactoryGuard_DESIGN_REPORT.md)
- [归档清单与状态说明](2.0/ARCHIVE_MANIFEST.md)

2.0 已完成开发方自动化测试、真实设备接入验证和交付证据整理，但全周期文档记录的独立虚拟机验收尚未通过。归档用于版本追溯、问题修复和后续演进参照，不应据此表述为已通过最终生产放行。

2.0 是 Windows 时代的 PySide6 单机实现，和 3.0 的 Linux 纯 C++ 多进程架构不是同一运行时，也不能用 2.0 的测试结果替代 3.0 验收。

## FactoryGuard 3.0 当前开发状态

FactoryGuard 3.0 正在 `develop` 分支开发，当前不进入 `master` 稳定归档：

- [3.0 当前开发说明](https://github.com/MinOS-WJ/FactoryGuard/blob/develop/README.md)
- [3.0 开发目标与实施计划](https://github.com/MinOS-WJ/FactoryGuard/blob/develop/docs/architecture/FactoryGuard_智守3.0开发目标与实施计划.md)
- [3.0 纯 C++ 实现状态](https://github.com/MinOS-WJ/FactoryGuard/blob/develop/docs/architecture/FactoryGuard_智守3.0_纯C++实现状态.md)

3.0 的后端权威边界是 `factoryguard-supervisor + 6 个直接子模块`，共七个 C++ 产品进程。Python、Node.js、Playwright、MediaMTX 和合成媒体只用于模拟器、黑盒测试和开发验证，不进入产品启动链或安装包。

当前正式运行和预编译交付基线为 **Ubuntu 26.04 LTS x86_64**；Ubuntu 24.04 LTS 作为最低源码兼容构建基线。Ubuntu 22.04 及更早版本、其他发行版和非 x86_64 架构不在当前支持范围内。平台边界以 `develop` 分支文档为准。

3.0 的安装、监听地址、卸载备份和恢复说明均在 `develop` 分支维护。预编译 tar.gz、测试运行时、构建产物、数据库、密钥、日志和媒体文件不提交到本仓库；具体交付状态以 `develop` 的验收记录为准。

## 分支规则

- `master`：只接收经过完整审核和验收的稳定版本归档，不用于日常开发。
- `develop`：3.0 日常开发目标和集成入口，不等同于已发布稳定版本。
- `feat/`、`fix/`、`docs/`、`chore/`：只能作为短期变更分支，合入后删除。
- 禁止直接提交到 `master`，禁止强制推送。
- 合入 `master` 前必须完成对应审核域的明确审核意见闭环。

## 许可证

本项目采用 [MIT License](LICENSE)。
