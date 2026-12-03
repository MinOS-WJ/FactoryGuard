# FactoryGuard 智守 3.0 架构文档索引

> 文档版本：V1.0
> 修订日期：2026-12-03
> 适用基线：Ubuntu 26.04.1 LTS x64、C++20、Vue 3
> 当前状态：纯 C++ 七进程短时视频主链和 30 分钟四路稳定性已验证；DeepSeek 官方基础路径已验证；两小时、真实摄像头和完整产品门禁仍未通过

`docs/architecture/` 不是一组互相复述的长文档，而是按决策、业务、状态、安全、部署和实施计划分工。发生冲突时，按本文第 2 节的职责边界选择唯一事实来源。

## 1. 建议阅读顺序

1. 本文：先了解文档职责和当前基线。
2. [`ADR-001-pure-cpp-backend.md`](ADR-001-pure-cpp-backend.md)：为什么采用纯 C++ 总分结构。
3. [`FactoryGuard_智守3.0_Python2.0到C++3.0架构演进复盘.md`](FactoryGuard_智守3.0_Python2.0到C++3.0架构演进复盘.md)：2.0 故障证据、重写决策、分阶段迁移、结构性收益和未验证风险。
4. [`FactoryGuard_智守3.0_纯C++实现状态.md`](FactoryGuard_智守3.0_纯C++实现状态.md)：当前代码实际完成到什么程度。
5. [`FactoryGuard_智守3.0_自然语言Agent与外发安全设计.md`](FactoryGuard_智守3.0_自然语言Agent与外发安全设计.md)：固定意图问询、授权快照、外发草稿、自审核和确认流程。
6. [`FactoryGuard_智守3.0_LLM应用质量与评测设计.md`](FactoryGuard_智守3.0_LLM应用质量与评测设计.md)：LLM 应用任务、上下文、输出校验、质量评测和版本回归。
7. [`FactoryGuard_智守3.0_可信模块身份与秘密边界.md`](FactoryGuard_智守3.0_可信模块身份与秘密边界.md)：UDS 来源、用户权限和秘密边界。
8. [`FactoryGuard_智守3.0_数据流与业务设计.md`](FactoryGuard_智守3.0_数据流与业务设计.md)：业务对象、状态机、事务和数据流。
9. [`FactoryGuard_智守3.0_Ubuntu部署设计.md`](FactoryGuard_智守3.0_Ubuntu部署设计.md)：Ubuntu 26.04 预编译 tar.gz、systemd、备份卸载和部署边界。
10. [`FactoryGuard_智守3.0_Linux平台支持基线.md`](FactoryGuard_智守3.0_Linux平台支持基线.md)：正式目标、最低源码基线、二进制 ABI 和构建矩阵边界。
11. [`FactoryGuard_智守3.0_Debian打包设计.md`](FactoryGuard_智守3.0_Debian打包设计.md)：历史 `.deb` 原型和迁移参考，不是当前正式交付方式。
12. [`../decisions/README.md`](../decisions/README.md)：结构决议、理由、证据边界和替代方案。
13. [`FactoryGuard_智守3.0开发目标与实施计划.md`](FactoryGuard_智守3.0开发目标与实施计划.md)：后续里程碑、门禁和停止条件。

## 2. 文档唯一职责

| 文档 | 唯一职责 | 不应承载 |
| --- | --- | --- |
| 本文 | 导航、术语、文档职责和维护规则 | 详细状态表、业务状态机 |
| `../decisions/README.md` | 决议编号、理由、证据边界和替代项 | 逐路由状态、会议纪要 |
| `ADR-001-pure-cpp-backend.md` | 已接受的结构决策、替代方案和后果 | 最新构建结果、逐路由状态 |
| `FactoryGuard_智守3.0_Python2.0到C++3.0架构演进复盘.md` | 2.0 历史故障证据、迁移根因、重构过程、结构性收益和未量化风险 | 当前逐路由状态、完整验收结果 |
| `FactoryGuard_智守3.0_纯C++实现状态.md` | 当前实现状态、已验证项、未验证项和剩余门禁 | 目标业务规则全文、安装教程 |
| `FactoryGuard_智守3.0_自然语言Agent与外发安全设计.md` | 固定意图、授权快照、citation 校验、外发草稿和确认流程的设计基线 | 当前实现状态、验收结果 |
| `FactoryGuard_智守3.0_LLM应用质量与评测设计.md` | LLM 应用任务、上下文、结构化输出、质量指标、评测集和版本回归 | 当前实现状态、推理引擎调优、模型训练 |
| `FactoryGuard_智守3.0_可信模块身份与秘密边界.md` | IPC 身份推导、授权双门禁、Agent 写入范围、秘密保存 | 通用业务流程、构建命令 |
| `FactoryGuard_智守3.0_数据流与业务设计.md` | 业务对象、状态、事务、数据责任和端到端业务流 | 当前验收结论、发布状态 |
| `FactoryGuard_智守3.0_Ubuntu部署设计.md` | 工具链、预编译 tar.gz、systemd、备份卸载和部署约束 | 业务状态机、历史迁移过程 |
| `FactoryGuard_智守3.0_Linux平台支持基线.md` | 发布目标、最低源码兼容基线、host-native 包规则和矩阵范围 | 逐路由状态、安装步骤 |
| `FactoryGuard_智守3.0_Debian打包设计.md` | 历史 Debian 包布局和迁移参考 | 当前正式交付、业务状态机、逐路由实现状态 |
| `FactoryGuard_智守3.0开发目标与实施计划.md` | 后续里程碑、执行顺序、验收门禁和退出条件 | 与状态文档重复的逐项完成表 |

## 3. 当前架构基线

产品运行时是七个独立 C++ 进程，不包含 Python：

```text
factoryguard-supervisor
├── fg-core      浏览器 HTTP/WS、业务编排、HLS/证据字节代理、固定快照 Agent
├── fg-data      唯一 SQLite、权限、险情、审计、Outbox、秘密密文
├── fg-device    设备协议、发现、媒体票据
├── fg-media     RTSP/RTP、系统 libav、录像、HLS、MP4、媒体文件
├── fg-ops       Linux /proc、主机指标、健康快照和阈值
└── fg-egress    LLM、Webhook、SMTP、短信、URL allow-list
```

不可突破的边界：

- supervisor 只管理生命周期，不代理业务请求。
- `fg-core` 是唯一浏览器入口和业务编排节点。
- 业务模块只通过受权限保护的 Linux Unix Domain Socket 与 `fg-core` 通信。
- 只有 `fg-data` 打开 SQLite；只有 `fg-media` 读取媒体/证据文件并直接链接系统 libav。
- 只有 `fg-device` 接摄像头协议和设备凭据；只有 `fg-egress` 发起 LLM、Webhook、SMTP 和短信出站请求。
- 模块之间不直接调用、不共享源码、不共享内存、不共享编译接口库。
- Python 只允许用于 `simulators/`、黑盒测试和开发验证，不属于产品进程树或产品网络路径。
- Agent 是一次固定状态快照驱动的固定 JSON 报告或固定意图解释；不提供 tool-call、自主查询、历史提示词拼接或自动处置。自然语言问询仍是设计目标；邮件后端组件链已实现并有本地 CTest，但前端操作页和真实企业 SMTP 投递未验收。

详细决策见 ADR；实现状态见状态文档，不在本索引重复维护。

## 4. Linux 源码构建与 Ubuntu 26.04 预编译 tar.gz

产品运行时当前只支持 **Ubuntu 26.04 LTS x86_64**。Ubuntu 24.04 LTS 只作为最低源码兼容构建基线，正式预编译 tar.gz 和现场部署不再推荐；Ubuntu 22.04 及更早版本、其他 Linux 发行版和非 x86_64 架构不在本阶段发布范围内。详细规则见 [`Linux 平台支持基线`](FactoryGuard_智守3.0_Linux平台支持基线.md)。

兼容构建可通过 `scripts/install_linux_build_deps.sh` 安装系统开发依赖，再由 `scripts/test_cpp_linux_matrix.sh --build-only` 在全新目录配置并编译七个独立工程。本轮不把 CTest 作为编译通过的同义词；需要测试时必须另跑目标版本测试门禁。日常构建仍可输出到 `cpp/<module>/build/`。正式预编译 tar.gz 由 `scripts/package_linux.sh` 组装到：

```text
testbuild-linux/tarball/ubuntu-26.04/current/
testbuild-linux/tarball/ubuntu-26.04/FactoryGuard-3.0.0-ubuntu-26.04-x86_64/
testbuild-linux/tarball/ubuntu-26.04/FactoryGuard-3.0.0-ubuntu-26.04-x86_64.tar.gz
```

该产物是**可安装的预编译 tar.gz**。它包含七个 C++ ELF、Vue 生产构建、启停/预检/smoke 脚本、安装/卸载器、systemd unit、构建信息和动态依赖清单；不包含 Python 产品运行时、SQLite 数据库、密钥、日志、媒体、证据、FFmpeg CLI、MediaMTX 或构建目录。包内二进制动态依赖目标机的 Qt 6、OpenSSL 和 libav，因此目标 ABI 必须与 Ubuntu 26.04.x x86_64 兼容。

```bash
./scripts/install_linux_build_deps.sh
FG_JOBS=4 ./scripts/test_cpp_linux_matrix.sh --build-only
./scripts/package_linux.sh --skip-build --smoke
./testbuild-linux/tarball/ubuntu-26.04/current/scripts/preflight_linux.sh
./testbuild-linux/tarball/ubuntu-26.04/current/scripts/smoke_test_linux.sh
```

正式交付脚本为 `packaging/linux/install.sh` 和 `packaging/linux/uninstall.sh`。安装器支持设置监听地址、端口和浏览器 origin，写入并启用 `factoryguard.service`；卸载器先把数据、日志和配置备份到安装用户 home，备份校验成功后才清理安装内容。`.deb` 脚本只保留为内部测试和历史迁移参考，不再作为正式交付方式。

## 5. 状态标记与维护规则

文档中的状态统一使用：

- `IMPLEMENTED` 或“已实现”：代码、构建和对应自动测试均存在。
- `PARTIAL` 或“部分实现”：主路径存在，但契约、测试、错误处理或现场验证不完整。
- `TARGET` 或“目标”：只有设计，不得作为当前能力宣称。
- `NOT RUN` 或“未执行”：本轮没有可复现验证结果。

维护规则：

1. 代码实现状态只更新状态文档，ADR 和实施计划不复制逐项结果。
2. 业务规则变化先更新数据流文档和契约，再修改代码。
3. 构建、包结构或部署方式变化更新部署设计，并同步 `packaging/linux/`。
4. 安全边界变化更新可信模块身份文档，并保留对应负向测试。
5. 任何文档不得把 `PARTIAL`、`TARGET` 或 `NOT RUN` 改写成通过；未执行项必须保留原状态。
6. 历史 Python 或 Windows 说明只有在明确标注“历史 / 迁移前”时才可保留，且不得提供当前可执行命令。
