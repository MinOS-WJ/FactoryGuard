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
9. [`FactoryGuard_智守3.0_Ubuntu部署设计.md`](FactoryGuard_智守3.0_Ubuntu部署设计.md)：编译、运行、二进制测试包和部署边界。
10. [`FactoryGuard_智守3.0_Debian打包设计.md`](FactoryGuard_智守3.0_Debian打包设计.md)：Ubuntu `.deb` 安装布局、systemd 生命周期和打包验证。
11. [`../decisions/README.md`](../decisions/README.md)：结构决议、理由、证据边界和替代方案。
12. [`FactoryGuard_智守3.0开发目标与实施计划.md`](FactoryGuard_智守3.0开发目标与实施计划.md)：后续里程碑、门禁和停止条件。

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
| `FactoryGuard_智守3.0_Ubuntu部署设计.md` | 工具链、构建、启动停止、二进制测试包和部署约束 | 业务状态机、历史迁移过程 |
| `FactoryGuard_智守3.0_Debian打包设计.md` | Debian 包布局、systemd 生命周期、安装/升级边界和打包验收 | 业务状态机、逐路由实现状态 |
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

## 4. Linux 源码构建与 Ubuntu 部署测试包

产品运行时当前只支持 Linux x86_64。完整实机与 `.deb` 基线是 Ubuntu 26.04.1；C++ 源码使用发行版原生编译器，Ubuntu 24.04 和 Debian 12 已完成七模块从零构建与 12/12 CTest。Fedora 43、Arch Linux、openSUSE Tumbleweed 和 AlmaLinux 10 已有 CI 构建矩阵，但首次实际运行前状态为 `NOT RUN`。Ubuntu 22.04 和 RHEL 9 及更早版本缺少满足要求的 Qt 6.4+ HttpServer 系统包，不在默认开箱构建支持范围内。

兼容构建可通过 `scripts/install_linux_build_deps.sh` 安装系统开发依赖，再由 `scripts/test_cpp_linux_matrix.sh` 在全新目录配置、构建和测试七个独立工程。日常构建仍可输出到 `cpp/<module>/build/`。用户部署测试包由 `scripts/package_linux.sh` 组装到：

```text
testbuild-linux/FactoryGuard-<version>-<commit>-<timestamp>-linux-x86_64/
testbuild-linux/current -> 最新的完整包目录
testbuild-linux/FactoryGuard-<version>-linux-x86_64.tar.gz
```

该产物是**二进制部署测试包**，不是正式安装包。它包含七个 C++ ELF、Vue 生产构建、启停/预检/smoke 脚本、构建信息和动态依赖清单；不包含 Python 产品运行时、SQLite 数据库、密钥、日志、媒体、证据、FFmpeg CLI、MediaMTX 或构建目录。包内二进制动态依赖目标机的 Qt 6、OpenSSL 和 libav，因此目标 ABI 必须与 Ubuntu 26.04.x x86_64 兼容。

```bash
./scripts/install_linux_build_deps.sh
FG_JOBS=4 ./scripts/test_cpp_linux_matrix.sh
./scripts/package_linux.sh --skip-build --smoke
./testbuild-linux/current/preflight.sh
./testbuild-linux/current/smoke-test.sh
```

已有由 `scripts/package_deb.sh` 组装的 `.deb` 安装包原型和 systemd unit；当前 `3.0.0-5` 已在 Ubuntu 26.04.1 主机完成 `dpkg -i` 安装和覆盖升级，systemd enabled/active、七进程 READY、health 与 bootstrap 状态正常。监听地址可通过 conffile 配置，维护脚本临时目录回归已覆盖安装用户家目录备份、备份失败保留数据、成功备份后清理安装内容和 root 管理的卸载标记。真实重启、开机自启、回滚、加固版 purge、HTTPS 终止、自动升级和跨发行版可移植包仍属于后续工作。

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
