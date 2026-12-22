# FactoryGuard 智守架构文档索引

> 文档版本：V1.1
> 修订日期：2026-12-18
> 当前分支：`develop`（FactoryGuard 3.1 活跃开发）
> 3.0 归档：`master:3.0/`（源提交 `735c90a6daa3a598f409e15e2176f448cb6e7001`）
> 当前状态：3.1 Phase 1（8 进程、Source/Ingress、fg-data V2 迁移和 fg-agent 独立）与 Phase 2（V3 迁移、遥测、标准事件暂存、确定性规则、状态恢复和触发去重）已完成并通过门禁；控制台拓扑/安全态势/用户管理/险情工作台增量已完成并通过本轮验证；Phase 3 尚未开始。3.0 的短时视频主链和已有验证记录保留为历史基线；两小时稳定性、真实摄像头、mTLS 客户端证书、Source 管理 UI、统一险情和 Phase 5 AI 辅助仍未通过

`docs/architecture/` 不是一组互相复述的长文档，而是按决策、业务、状态、安全、部署和实施计划分工。发生冲突时，按本文第 2 节的职责边界选择唯一事实来源。

## 1. 建议阅读顺序

### 3.1 活跃开发基线

1. 本文：先了解文档职责、版本状态和当前基线。
2. [`FactoryGuard_智守3.1_多源安全接入与AI辅助设计基线.md`](FactoryGuard_智守3.1_多源安全接入与AI辅助设计基线.md)：八进程边界、模块责任、Ingress/Source 安全、确定性规则、无状态 AI、范围和阶段门禁。
3. [`FactoryGuard_智守3.1_SQLite迁移设计.md`](FactoryGuard_智守3.1_SQLite迁移设计.md)：Phase 1/2 前向迁移、迁移前备份、事务化迁移、旧表调整、校验、回滚测试和保留策略。
4. [`FactoryGuard_智守3.1_Phase1实现与验证.md`](FactoryGuard_智守3.1_Phase1实现与验证.md)：Phase 1 实际实现、CTest/黑盒/回归验证结果和未实现项。
5. [`FactoryGuard_智守3.1_Phase2实现与验证.md`](FactoryGuard_智守3.1_Phase2实现与验证.md)：Phase 2 遥测、标准事件、规则、恢复、去重、HTTP 编排和门禁证据。
6. [`FactoryGuard_智守3.1_控制台增量验证.md`](FactoryGuard_智守3.1_控制台增量验证.md)：2026-12-22 拓扑、安全态势、用户管理和险情工作台增量及验证记录。
7. [`FactoryGuard_智守3.1_Phase0基线.md`](FactoryGuard_智守3.1_Phase0基线.md)：Phase 0 历史产出、基线验证结果和 Phase 1 入口。
8. [`FactoryGuard_智守3.1_Ubuntu部署设计.md`](FactoryGuard_智守3.1_Ubuntu部署设计.md)：Ubuntu 26.04 八进程预编译 tar.gz、systemd、备份卸载和阶段边界。
9. [`FactoryGuard_智守3.1_Linux平台支持基线.md`](FactoryGuard_智守3.1_Linux平台支持基线.md)：3.1 发布目标、八模块源码兼容基线和二进制 ABI 边界。
10. [`contracts/README.md`](../../contracts/README.md)：3.0 历史/当前契约、Phase 1/2 已实现条目和 Phase 3+ `DRAFT / TARGET / NOT IMPLEMENTED` 契约索引。
11. [`ADR-001-pure-cpp-backend.md`](ADR-001-pure-cpp-backend.md)：纯 C++ 总分结构决策、替代方案和后果。
12. [`../decisions/README.md`](../decisions/README.md)：结构决议、理由、证据边界和替代方案。

### 3.0 历史实现与归档参考

以下文档描述已归档的 3.0 基线和实现事实，不是 3.1 已实现能力：

12. [`FactoryGuard_智守3.0_Python2.0到C++3.0架构演进复盘.md`](FactoryGuard_智守3.0_Python2.0到C++3.0架构演进复盘.md)：2.0 故障证据、重写决策、迁移过程和结构性收益。
13. [`FactoryGuard_智守3.0_纯C++实现状态.md`](FactoryGuard_智守3.0_纯C++实现状态.md)：3.0 代码实际完成程度、已验证项和未验证边界。
14. [`FactoryGuard_智守3.0_自然语言Agent与外发安全设计.md`](FactoryGuard_智守3.0_自然语言Agent与外发安全设计.md)：3.0 固定意图问询、授权快照、外发草稿和确认流程。
15. [`FactoryGuard_智守3.0_LLM应用质量与评测设计.md`](FactoryGuard_智守3.0_LLM应用质量与评测设计.md)：LLM 应用任务、上下文、输出校验和质量评测。
16. [`FactoryGuard_智守3.0_可信模块身份与秘密边界.md`](FactoryGuard_智守3.0_可信模块身份与秘密边界.md)：UDS 来源、权限和秘密边界。
17. [`FactoryGuard_智守3.0_数据流与业务设计.md`](FactoryGuard_智守3.0_数据流与业务设计.md)：3.0 业务对象、状态机、事务和端到端数据流。
18. [`FactoryGuard_智守3.0_Ubuntu部署设计.md`](FactoryGuard_智守3.0_Ubuntu部署设计.md)：3.0 历史预编译 tar.gz、systemd、备份卸载和部署边界。
19. [`FactoryGuard_智守3.0_Linux平台支持基线.md`](FactoryGuard_智守3.0_Linux平台支持基线.md)：3.0 历史目标、最低源码基线、二进制 ABI 和构建矩阵边界。
20. [`FactoryGuard_智守3.0_Debian打包设计.md`](FactoryGuard_智守3.0_Debian打包设计.md)：历史 `.deb` 原型和迁移参考，不是当前正式交付方式。
21. [`FactoryGuard_智守3.0开发目标与实施计划.md`](FactoryGuard_智守3.0开发目标与实施计划.md)：3.0 后续里程碑和停止条件，仅供历史追溯。

## 2. 文档唯一职责

| 文档 | 唯一职责 | 不应承载 |
| --- | --- | --- |
| 本文 | 导航、版本状态和文档职责 | 详细状态表、业务状态机 |
| `FactoryGuard_智守3.1_多源安全接入与AI辅助设计基线.md` | 3.1 架构、职责、安全边界、AI 边界、范围和阶段门禁 | 逐项实现完成表、部署教程 |
| `FactoryGuard_智守3.1_SQLite迁移设计.md` | 3.1 数据迁移、备份、事务、校验、回滚和保留策略 | 阶段实现与验证结果（见 Phase 文档） |
| `FactoryGuard_智守3.1_Phase1实现与验证.md` | Phase 1 实现、自动测试、黑盒和回归证据 | Phase 2+ 实现说明（另见 Phase 2 文档） |
| `FactoryGuard_智守3.1_Phase2实现与验证.md` | Phase 2 实现、自动测试、黑盒和回归证据 | Phase 3+ 统一险情与 AI 实现说明 |
| `FactoryGuard_智守3.1_Phase0基线.md` | Phase 0 产出、已执行验证和未执行项（历史快照） | 3.1 当前业务实现说明 |
| `contracts/README.md` | 当前契约、历史契约和 3.1 目标契约索引 | 业务状态机全文 |
| `ADR-001-pure-cpp-backend.md` | 已接受的结构决策、替代方案和后果 | 最新构建结果、逐路由状态 |
| `../decisions/README.md` | 决议编号、理由、证据边界和替代项 | 逐路由状态、会议纪要 |
| `FactoryGuard_智守3.0_纯C++实现状态.md` | 3.0 历史实现状态、已验证项和未验证项 | 3.1 目标业务规则全文 |
| `FactoryGuard_智守3.0_*` 其余文档 | 3.0 历史设计、部署、演进和复盘参考 | 3.1 当前能力宣称 |

## 3. 当前架构基线

3.1 产品运行时已确认采用八个独立 C++ 进程，不包含 Python（3.0 归档继续保留七进程历史记录）：

```text
factoryguard-supervisor
├── fg-core      唯一外部 HTTP/WS、Ingress 编排、业务编排、HLS/证据代理、无状态 AI 编排
├── fg-data      唯一 SQLite、权限、险情、审计、Source 凭据密文、原始消息箱、规则与 AI 运行
├── fg-discovery 摄像头/传感器等数据源发现候选、ONVIF/RTSP 控制、媒体票据
├── fg-media     RTSP/RTP、系统 libav、录像、HLS、MP4、媒体/证据文件
├── fg-ops       Linux /proc、主机指标、健康快照和阈值
├── fg-egress    LLM、Webhook、SMTP、短信、URL allow-list 与 fg-data Secret 租约
└── fg-agent     独立固定快照 Agent、报告、问句和受控 LOOKUP/validator
```

不可突破的边界：

- supervisor 只管理生命周期，不代理业务请求。
- `fg-core` 是唯一外部业务 HTTP 入口和业务编排节点；3.1 的机器 Ingress 也由该入口提供，不新增 `fg-ingress`。
- 业务模块主要通过受权限保护的 Linux Unix Domain Socket 与 `fg-core` 形成星型通信；经过白名单，`fg-agent` 可调用 `fg-data`/`fg-discovery`/`fg-media`/`fg-ops`/`fg-egress` 的明确方法，`fg-egress` 可向 `fg-data` 申请单次 Provider Secret 租约；不共享源码、不共享内存、不共享编译接口库。
- 只有 `fg-data` 打开 SQLite；Source 凭据解密、HMAC 校验、Nonce 去重和原始消息落库由 `fg-data` 执行。
- 只有 `fg-media` 读取媒体/证据文件并直接链接系统 libav；只有 `fg-discovery` 接摄像头/数据源发现协议；只有 `fg-egress` 发起 LLM、Webhook、SMTP 和短信出站；`fg-agent` 不打开 SQLite、不读取媒体、不直连摄像头。
- Python 只允许用于 `test/simulators/`、黑盒测试和开发验证，不属于产品进程树或产品网络路径。
- 3.0 固定快照 Agent 和固定意图问询维持原边界；3.1 AI 辅助同样是无状态固定上下文流程，不存在聊天历史、tool schema、tool-call loop、自主查询、身份切换、自动通知或自动处置。

详细边界见 [`FactoryGuard_智守3.1_多源安全接入与AI辅助设计基线.md`](FactoryGuard_智守3.1_多源安全接入与AI辅助设计基线.md)。

## 4. Linux 源码构建与 Ubuntu 26.04 预编译 tar.gz

产品正式运行与预编译交付基线为 **Ubuntu 26.04 LTS x86_64**；Ubuntu 24.04 LTS 仅保留为最低源码兼容构建基线。Ubuntu 22.04 及更早版本、其他 Linux 发行版和非 x86_64 架构不在本阶段支持范围内。3.1 Phase 1–2 当前使用八个 C++ 模块构建 `3.1.0-dev` 开发验证 tar.gz；正式 3.1 发布包仍须等待 Phase 3–6 门禁和发布验收。3.1 打包、systemd 和卸载设计见 [`FactoryGuard_智守3.1_Ubuntu部署设计.md`](FactoryGuard_智守3.1_Ubuntu部署设计.md) 与 [`FactoryGuard_智守3.1_Linux平台支持基线.md`](FactoryGuard_智守3.1_Linux平台支持基线.md)，3.0 七进程历史设计保留在 [`FactoryGuard_智守3.0_Ubuntu部署设计.md`](FactoryGuard_智守3.0_Ubuntu部署设计.md)。

兼容构建通过 `test/scripts/install_linux_build_deps.sh` 安装系统开发依赖，再由 `test/scripts/test_cpp_linux_matrix.sh --build-only` 在全新目录配置并编译八个独立工程。完整测试统一运行 `test/scripts/verify_linux.sh`，常规构建输出到 `test/build/linux/`，不向产品源码目录写入构建垃圾。

当前开发的默认输出为：

```text
dist/FactoryGuard-3.1.0-dev-ubuntu-26.04-x86_64.tar.gz
dist/FactoryGuard-3.1.0-dev-ubuntu-26.04-x86_64.tar.gz.sha256
```

该产物是 3.1 Phase 1–2 的八进程开发验证包，不是正式 3.1 发布包。正式发布前仍需完成后续阶段门禁、安装/卸载生命周期、升级/回滚和对应验收记录；运行时、构建目录、数据库、密钥、日志、媒体和证据不提交 Git。

## 5. 状态标记与维护规则

文档中的状态统一使用：

- `IMPLEMENTED` 或“已实现”：代码、构建和对应自动测试均存在。
- `PARTIAL` 或“部分实现”：主路径存在，但契约、测试、错误处理或现场验证不完整。
- `TARGET` 或“目标”：只有设计，不得作为当前能力宣称。
- `NOT RUN` 或“未执行”：本轮没有可复现验证结果。
- `DRAFT / TARGET / NOT IMPLEMENTED`：3.1 Phase 3+ 目标契约和未完成条目的统一状态；在对应阶段门禁通过前不得改为已实现。

维护规则：

1. 代码实现状态只更新对应状态文档和 Phase 基线，不在架构基线中复制逐项实现结果。
2. 业务规则变化先更新契约和数据设计，再修改代码。
3. 构建、包结构或部署方式变化更新部署设计，并同步 `packaging/linux/`。
4. 安全边界变化更新可信模块身份和 3.1 设计基线，并保留对应负向测试。
5. 任何文档不得把 `PARTIAL`、`TARGET` 或 `NOT RUN` 改写成通过；未执行项必须保留原状态。
6. 历史 3.0 文档和 `master:3.0/` 归档仅作追溯，不得用来证明 3.1 已实现。
