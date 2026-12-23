# FactoryGuard Codex 开发规则

本文件是 Codex 在仓库中的最高优先级开发约束。所有开发任务先读取本文件，再读取 `docs/architecture/` 和下发的任务提示词。

> 当前版本基线（2026-12-22）：FactoryGuard 3.0 已结束开发并归档到 `master:3.0/`，归档源提交为 `735c90a6daa3a598f409e15e2176f448cb6e7001`。`develop` 为 FactoryGuard 3.1 活跃开发分支；3.1 已确认采用 `factoryguard-supervisor + 7 个直接子模块` 的八进程架构（`fg-discovery` 取代 `fg-device`，`fg-agent` 独立），Phase 1（Source 注册与 Ingress 接收）和 Phase 2（遥测样本、标准事件、确定性规则、状态恢复与触发去重）均已实现并通过门禁；2026-12-22 在既有固定快照上增量实现了无状态自然语言问询 `agent-dialogue/v2`、多源遥测/Source/规则触发快照和 `fg-agent` 调度触发；Phase 3 尚未开始，统一险情、多源证据、人工上报和 Phase 5 完整无状态 AI 辅助仍未实现。3.1 必须按 `docs/architecture/FactoryGuard_智守3.1_多源安全接入与AI辅助设计基线.md`、`docs/architecture/FactoryGuard_智守3.1_SQLite迁移设计.md`、`docs/architecture/FactoryGuard_智守3.1_Phase1实现与验证.md`、`docs/architecture/FactoryGuard_智守3.1_Phase2实现与验证.md` 和 `contracts/` 中当前状态契约的阶段门禁推进。

## 1. 开发模式

- 由一个 Codex 窗口完成全部代码开发，不创建多智能体开发团队。
- 当前人工团队为两名成员；两人共同承担关键决策、远程代码审核和最终验收，不参与日常编码。
- `docs/reviews/01` 至 `04` 是四个审核域，不是四名自然人；审核人 A 主责架构/后端/数据域，审核人 B 主责设备/媒体/前端/E2E 域，所有合入 `master` 的变更必须两人明确通过。
- 使用短分支和提交记录隔离工作，不把所有改动堆成一次提交。
- 同一时间只运行一套全栈 integration 环境，避免端口、数据库和媒体目录冲突。
- 当前 Codex 沙箱可能把 `.git` 视为只读目录；`git add/commit/branch` 需要批准时，应合并为一次 Git 操作集中申请。
- C++ 代码按领域拆分 translation unit：路由、服务生命周期、校验、持久化、查询/聚合和协议适配不得长期堆在单一 `.cpp`。单个产品 `.cpp` 原则上不超过 800 行，硬上限 1000 行；超过时必须拆分并保留模块内私有头文件，不新增跨模块共享编译库。
- 优先使用现代 C++20 的值语义、RAII、`std::unique_ptr`、`std::string_view`/Qt 视图类型、强类型小结构体和职责单一的类；禁止用超长匿名函数或复制粘贴替代模块化。测试夹具文件可适当放宽，但也要按场景拆分。
- 每日结束前必须留下可启动版本或明确标注不可启动的原因。

## 2. 不可突破的架构边界

产品运行时的权威边界如下。3.1 已确认采用 `factoryguard-supervisor + 7 个直接子模块`，总计八个纯 C++ 产品进程；3.0 归档（`master:3.0/`）仍是七进程/`fg-device` 历史基线，不回溯改写。Python 仅用于模拟器、黑盒测试和开发验证工具，不属于产品启动链、进程树或网络路径。未完成能力必须按 `PARTIAL / TARGET` 记录，不得写成已验收事实。

3.1 延续单 SQLite、单媒体读取、单数据源发现/摄像头协议和单出站边界。外部机器 Ingress 继续由 `fg-core` 提供唯一 HTTP 入口，Source 凭据解密、HMAC、Nonce 去重和原始消息落库由 `fg-data` 执行；不新增 `fg-ingress`、`fg-integration` 或共享 C++ 接口库。Phase 1 与 Phase 2 已实现并验证；Phase 3 及后续的统一险情、多源证据、人工上报和无状态 AI 辅助在对应阶段门禁通过前必须保持 `TARGET / NOT IMPLEMENTED`。

1. 产品运行时使用纯 C++：`factoryguard-supervisor`、`fg-core`、`fg-data`、`fg-discovery`、`fg-media`、`fg-ops`、`fg-egress`、`fg-agent`。
2. Python 最终只保留模拟器、黑盒测试和开发验证工具，不进入正式启动脚本、测试包主进程树或产品网络路径。
3. `factoryguard-supervisor` 只负责启动顺序、进程组、信号、PID、日志、socket 回收和独立重启；不承载业务、SQLite、媒体或外部网络。
4. `fg-core` 是唯一浏览器入口和业务编排中心：HTTP/WebSocket、Ingress 编排、HLS/证据字节代理、会话、规则调度、统一险情编排、3.1 无状态 AI 辅助编排，以及 `fg-agent` 路由转发；固定快照 Agent 的构建、报告和问句处理由独立 `fg-agent` 执行。
5. 业务模块主要通过受权限保护的 Linux Unix Domain Socket 与 `fg-core` 形成星型拓扑；supervisor 不代理业务请求。经过明确白名单，`fg-agent` 可调用 `fg-data`、`fg-discovery`、`fg-media`、`fg-ops`、`fg-egress` 的明确方法，`fg-egress` 可向 `fg-data` 申请单次 Provider Secret 租约。
6. 除上述白名单直连外，C++ 模块之间不直接调用、不共享源码、不共享内存、不共享编译接口库，不新增 `fg-integration`。
7. supervisor 直接管理七个业务子模块；八个产品进程各自拥有独立 CMake 工程、UDS、`doctor` 和重启能力。
8. 只有 `fg-data` 可以打开 SQLite；只有 `fg-media` 可以读取媒体/证据文件；只有 `fg-discovery` 可以接摄像头/数据源发现协议；`fg-agent` 不打开 SQLite、不读取媒体/证据文件、不直连摄像头协议。
9. `fg-egress` 独占 LLM、Webhook、SMTP 和短信 HTTP/SMTP 出站；只接受 allow-list 目标，不提供任意 URL 代理。
10. `fg-core` 不打开 SQLite、不读取媒体/证据文件、不链接 FFmpeg、不调用 FFmpeg CLI、不直连摄像头协议。
11. 实时预览使用 HLS；`fg-media` 直接链接 Ubuntu 系统 libav，不使用 FFmpeg CLI 作为产品主链路。
12. AI/Agent 采用无状态一次性工作流：3.0 为固定快照 Agent，3.1 为 `AI(mode, authorized_context, policy_pack) -> validated_output`；不存在聊天历史、tool schema、tool-call loop、自主查询、数据源选择、身份切换、自动通知或自动处置。
13. AI/Agent 只读业务数据；3.0 Agent 只能写自身任务、置顶、优先级、运行状态和报告，3.1 AI 只能写自身 `ai_assist_run` 和经人工提交的 `ai_assist_decision`，不得创建/关闭险情、改变险情状态、自动通知或控制设备。LLM 输出必须经过白名单、长度、citation 和敏感信息校验，失败时规则降级。
14. 系统只有一个应用 root；其他账号权限由 root 逐用户、逐条授权，无角色模板。
15. `ops.server.view` 不参与预览授权；预览使用 `media.preview.view` 加场所范围。
16. 证据下载使用 `evidence.view + evidence.export`。
17. LLM/Webhook/SMTP/短信密钥由 `fg-data` 使用 AES-256-GCM 与权限为 `0600` 的本地主密钥文件加密保存；`fg-egress` 仅可为单次 Provider 调用向 `fg-data` 申请 `provider.secret.lease`。3.1 Source Secret 同样由 `fg-data` 加密保存，凭据解密、HMAC、Nonce 去重和原始消息落库只在 `fg-data` 内完成；`fg-core` 不接收、缓存或记录已存 Secret，新 Secret 仅在 root 创建/轮换当次响应一次性返回。
18. 禁止在日志、前端、IPC 事件或提交中写入密钥、密码、令牌和设备凭据。
19. 不提交 `reference/`、`vendor/downloads/`、FFmpeg 解压目录、数据库、媒体文件、日志、测试账号、`test/runtime/`、`test/build/`、`test/artifacts/` 和构建产物。
20. 不保留 Windows 运行时、PowerShell 主链、Windows DLL/import library、Named Pipe、Job Object 或 Windows 安装包分支。

## 3. 目录职责

| 目录 | 产品职责 | 当前状态 |
| --- | --- | --- |
| `cpp/factoryguard-supervisor/` | 生命周期、进程组、PID、日志、socket 回收 | supervisor manifest 校验并拉起七个直接子模块（8 进程）；依赖就绪、正常停止、短时资源回收、连续两次 SIGKILL 后独立重启和 supervisor 故障清理已通过 CTest/黑盒；模块服务端半关闭、磁盘满和 supervisor 自身故障仍未验证 |
| `cpp/fg-core/` | 浏览器 HTTP/WS、HLS/证据字节代理、业务编排、Source/Ingress/遥测规则 Phase 1–2 编排、fg-agent 转发 | 主要 HTTP/WS、Provider、邮件、SourceType/Source/凭据/健康、Ingress、遥测查询/摘要、保留清理、风险规则/状态/触发路由已实现；system、Agent 转发、权限化 WS 和 Phase 1/2 路由夹具已通过测试；Source 管理 UI 仍为 TARGET |
| `cpp/fg-discovery/` | 摄像头/传感器等数据源发现候选（可改名、注册后 `sourceId` 稳定）、ONVIF/RTSP 控制、媒体票据 | `source.discover` 候选、媒体票据、ONVIF/模拟器发现和 v2 IPC 已实现；真实厂商矩阵未验证 |
| `cpp/fg-media/` | RTSP/RTP、系统 libav、录像、HLS、MP4、媒体文件 | v2 IPC、HLS 视频、合成源首分片 H.264+AAC 与 AAC 实际解码、视频 MP4 证据已通过短时黑盒流程；真实设备音频编码矩阵、慢客户端和真实媒体矩阵未验证 |
| `cpp/fg-data/` | 唯一 SQLite、权限、险情、审计、Agent 持久化、Source/Ingress/遥测/规则/密钥密文 | v2 IPC、Phase 1 V2 与 Phase 2 V3 前向迁移、SourceType/Source/Point/Credential/Health、Ingress、Nonce、幂等、限流、TelemetrySample、StandardEvent 暂存、确定性风险规则、状态恢复、触发去重、保留清理和 Provider Secret 单次租约已实现并有 CTest/黑盒；Phase 3+ 统一险情与多源证据表仍为 TARGET |
| `cpp/fg-ops/` | `/proc` 主机指标、模块健康、阈值判断 | v2 IPC 已实现；长期稳定性未验证 |
| `cpp/fg-egress/` | LLM、Webhook、SMTP、短信、URL allow-list | Webhook allow-list、Provider LLM、SMTP、短信固定传输和通过 `fg-data` 单次租约获取 Provider Secret 已实现并有本地 CTest；真实企业网关联调等仍未验收 |
| `cpp/fg-agent/` | 独立固定快照 Agent、报告、自然语言问句、调度和 validator | 已从 `fg-core` 独立，`agent-selftest` 2/2、真实 8 进程报告/自然对话、`agent-dialogue/v2`、多源快照、调度触发和 DeepSeek `deepseek-flash` 联调通过；直接白名单调用限制已实现；Phase 5 完整 IncidentAssist 仍为 TARGET |
| `web/` | Vue 3 控制台，只访问 `fg-core` | 3.0 设备/频道控制台已存在并可运行；3.1 Source/Ingress 管理界面 `TARGET / NOT IMPLEMENTED` |
| `test/simulators/` | 外部 Python 协议、事件、媒体和黑盒测试工具 | 保留；不属于产品运行时 |
| `contracts/` | 3.0 当前 v2 契约 + 3.1 阶段契约 + 明确标注的历史兼容契约 | `source-type-v1`/`ingress-v1` 的 Phase 1 条目与 `telemetry-v1`/`risk-rule-v1` 的 Phase 2 条目已实现；`incident-assist-v1`、统一险情关联和 AI 辅助等 Phase 3+ 契约仍为 `DRAFT / TARGET / NOT IMPLEMENTED` |
| `test/` | 测试脚本、模拟器、夹具、便携运行时、测试产物和最终 tar.gz | 测试材料统一归档；运行时、构建、媒体和安装包二进制不提交 Git |
| `docs/` | 架构、契约、审核、测试和迁移计划 | 保留 |

## 4. Git 工作流

- 远程长期分支只保留 `master` 和 `develop`；不创建额外长期分支，不推送未清理的临时分支。
- `develop` 是 3.1 日常开发和集成入口；`master` 只保存版本归档和仓库级说明更新，不用于日常开发。
- 如确需本地短期分支，完成后及时合并并删除；分支命名：`feat/<scope>`、`fix/<scope>`、`docs/<scope>`、`chore/<scope>`。
- 提交信息使用：`feat(data): ...`、`feat(media): ...`、`fix(ipc): ...`、`docs(arch): ...`、`test(e2e): ...`。
- 每个提交尽量对应一个可验证增量。
- 禁止 force push。合入 `develop` 前必须完成对应审核清单；`master` 归档和仓库说明更新必须按用户明确要求执行并记录来源提交。
- 用户明确暂停 GitHub 推送时，只做本地提交和验证，不尝试 push。

## 5. 每个任务的完成条件

- 代码能编译或能启动。
- 有最小自动测试或可复现验证命令。
- 不破坏既有契约。
- 不引入禁止依赖。
- 更新必要文档和契约。
- 提交前检查 `git diff` 和 `git status`。
- 在最终回复中写明：
  - 修改了什么；
  - 如何运行；
  - 已验证什么；
  - 未完成或阻塞项。

## 6. 当前版本状态与实施顺序

当前基线（2026-12-22）：

- FactoryGuard 3.0 已结束开发，完整源码归档到 `master:3.0/`，源提交为 `735c90a6daa3a598f409e15e2176f448cb6e7001`。归档不是生产放行声明；3.0 的未验证项继续保留在 3.0 文档中。
- `develop` 已完成 FactoryGuard 3.1 Phase 1 与 Phase 2：8 进程 clean 构建（8/8）、CTest（16/16）、Phase 1/Phase 2 真实 8 进程黑盒、full-flow smoke、Ruff/mypy/pytest（50 passed）和 Vue 生产构建均通过。Phase 2 的 TelemetrySample、StandardEvent 暂存、确定性规则、状态恢复、触发去重和保留清理已验证；规则触发当前只写 `risk_trigger` 且 `association_status='PENDING_PHASE3'`，尚未创建/关联统一 Incident。详见 `docs/architecture/FactoryGuard_智守3.1_Phase2实现与验证.md`。
- 2026-12-22 Agent 增量已完成：`agent-dialogue/v2` 自然语言问询、LLM/规则双路径 citation/coverage/unsafe 校验、多源 Source/遥测摘要/规则触发快照、`fg-agent` 独立调度线程、化工厂多源模拟器、Provider 两种模式矩阵、真实 DeepSeek 多源自然问答和 Playwright E2E 均通过；验证记录见 `docs/testing/2026-12-22_Agent自然对话与化工厂多源数据验证.md`。
- Phase 3 尚未开始；统一 Incident、多源来源/证据、人工上报、无状态 AI 辅助和旧表 `NOT NULL` 重建未实现。Phase 1 与 Phase 2 均未修改 Phase 3 才处理的旧表 `NOT NULL` 约束。3.0 基线在 `735c90a6daa3a598f409e15e2176f448cb6e7001` 上完成七工程构建/CTest（14/14）、Ruff、mypy、pytest（46 passed）和 Vue 生产构建；该结果只证明 3.0 基线门禁通过，不代表 3.1 后续阶段已实现。详见 `docs/architecture/FactoryGuard_智守3.1_Phase0基线.md`。

3.1 按以下顺序推进，前一阶段门禁通过后再进入下一阶段：

1. Phase 1（已完成，2026-12-16）：SourceType/Source/Point、凭据注册与轮换、HMAC、原始消息箱、单条/批量 Ingress、幂等、重放和限流。
2. Phase 2（已完成，2026-12-17）：TelemetrySample、StandardEvent 暂存、确定性阈值/持续时间/两源规则、状态恢复和触发去重；统一 Incident 关联留给 Phase 3。
3. Phase 3：Incident 可空频道迁移、IncidentSource、多源证据、Source 健康和统一时间线，保证旧视频数据不回归。
4. Phase 4：人工上报、AI 险情草稿、运行记录、确认和幂等；AI 失败时人工上报必须仍可用。
5. Phase 5：无状态 IncidentAssistContext、AI 多源研判、validator、人工决定和规则降级。
6. Phase 6：Playwright、full-flow smoke、自定义 SourceType、报告、打包和生命周期测试。

保持未执行/未验证，不得写成通过：

- 两小时稳定性；
- 真实摄像头和厂商协议矩阵；
- 真实企业 LLM Provider/SMTP/短信网关联调；
- 另一台干净 Ubuntu 26.04 主机的安装/卸载恢复；
- 3.1 Phase 3 及后续业务实现、Source 管理前端 UI、mTLS 客户端证书验证（当前 fail-closed）。

不得为复杂日报、多智能体、聊天式 Agent、自动处置、未验证的真实摄像头兼容或正式安装包声明牺牲主链。M1 原型不通过时必须先修改 ADR，不得静默换方案或回退 Python 网络层。

## 7. 人工审核入口

- 审核流程：`docs/reviews/00_审核流程.md`
- 架构、fg-core 与 supervisor：`docs/reviews/01_架构与Python审核.md`
- 数据与运维：`docs/reviews/02_数据与运维审核.md`
- 设备与媒体：`docs/reviews/03_设备与媒体审核.md`
- 前端与端到端：`docs/reviews/04_前端与端到端审核.md`

没有审核意见闭环，不合并到 `master`。
