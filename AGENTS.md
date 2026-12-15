# FactoryGuard Codex 开发规则

本文件是 Codex 在仓库中的最高优先级开发约束。所有开发任务先读取本文件，再读取 `docs/architecture/` 和下发的任务提示词。

> 当前版本基线（2026-12-15）：FactoryGuard 3.0 已结束开发并归档到 `master:3.0/`，归档源提交为 `735c90a6daa3a598f409e15e2176f448cb6e7001`。`develop` 为 FactoryGuard 3.1 活跃开发分支；当前仅完成 Phase 0 的契约、迁移设计、架构基线和基线验证记录，Phase 1（Source 注册与 Ingress 接收）尚未开始，3.1 业务代码尚未实现。3.1 必须按 `docs/architecture/FactoryGuard_智守3.1_多源安全接入与AI辅助设计基线.md`、`docs/architecture/FactoryGuard_智守3.1_SQLite迁移设计.md` 和 `contracts/` 中 `DRAFT / TARGET / NOT IMPLEMENTED` 契约的阶段门禁推进。

## 1. 开发模式

- 由一个 Codex 窗口完成全部代码开发，不创建多智能体开发团队。
- 当前人工团队为两名成员；两人共同承担关键决策、远程代码审核和最终验收，不参与日常编码。
- `docs/reviews/01` 至 `04` 是四个审核域，不是四名自然人；审核人 A 主责架构/后端/数据域，审核人 B 主责设备/媒体/前端/E2E 域，所有合入 `master` 的变更必须两人明确通过。
- 使用短分支和提交记录隔离工作，不把所有改动堆成一次提交。
- 同一时间只运行一套全栈 integration 环境，避免端口、数据库和媒体目录冲突。
- 当前 Codex 沙箱可能把 `.git` 视为只读目录；`git add/commit/branch` 需要批准时，应合并为一次 Git 操作集中申请。
- 每日结束前必须留下可启动版本或明确标注不可启动的原因。

## 2. 不可突破的架构边界

产品运行时的权威边界如下。当前后端主体已切换为 `factoryguard-supervisor + 6 个直接子模块`，总计七个 C++ 产品进程；Python 仅用于模拟器、黑盒测试和开发验证工具，不属于产品启动链、进程树或网络路径。未完成能力必须按 `PARTIAL / TARGET` 记录，不得写成已验收事实。

3.1 延续同一七进程、单 SQLite、单媒体读取、单摄像头协议和单出站边界。外部机器 Ingress 继续由 `fg-core` 提供唯一 HTTP 入口，Source 凭据解密、HMAC、Nonce 去重和原始消息落库由 `fg-data` 执行；不新增 `fg-ingress`、`fg-integration` 或共享 C++ 接口库。Source、遥测、规则、统一险情和无状态 AI 辅助的 3.1 能力在对应阶段门禁通过前必须保持 `TARGET / NOT IMPLEMENTED`。

1. 产品运行时使用纯 C++：`factoryguard-supervisor`、`fg-core`、`fg-data`、`fg-device`、`fg-media`、`fg-ops`、`fg-egress`。
2. Python 最终只保留模拟器、黑盒测试和开发验证工具，不进入正式启动脚本、测试包主进程树或产品网络路径。
3. `factoryguard-supervisor` 只负责启动顺序、进程组、信号、PID、日志、socket 回收和独立重启；不承载业务、SQLite、媒体或外部网络。
4. `fg-core` 是唯一浏览器入口和业务编排中心：HTTP/WebSocket、Ingress 编排、HLS/证据字节代理、会话、规则调度、统一险情编排、3.0 Agent 固定快照与报告流程，以及 3.1 无状态 AI 辅助编排。
5. 业务模块只通过受权限保护的 Linux Unix Domain Socket 与 `fg-core` 通信，形成星型拓扑；supervisor 不代理业务请求。
6. C++ 模块之间不直接调用、不共享源码、不共享内存、不共享编译接口库，不新增 `fg-integration`。
7. supervisor 直接管理六个子模块；七个产品进程各自拥有独立 CMake 工程、UDS、`doctor` 和重启能力。
8. 只有 `fg-data` 可以打开 SQLite；只有 `fg-media` 可以读取媒体/证据文件；只有 `fg-device` 可以接摄像头协议。
9. `fg-egress` 独占 LLM、Webhook、SMTP 和短信 HTTP/SMTP 出站；只接受 allow-list 目标，不提供任意 URL 代理。
10. `fg-core` 不打开 SQLite、不读取媒体/证据文件、不链接 FFmpeg、不调用 FFmpeg CLI、不直连摄像头协议。
11. 实时预览使用 HLS；`fg-media` 直接链接 Ubuntu 系统 libav，不使用 FFmpeg CLI 作为产品主链路。
12. AI/Agent 采用无状态一次性工作流：3.0 为固定快照 Agent，3.1 为 `AI(mode, authorized_context, policy_pack) -> validated_output`；不存在聊天历史、tool schema、tool-call loop、自主查询、数据源选择、身份切换、自动通知或自动处置。
13. AI/Agent 只读业务数据；3.0 Agent 只能写自身任务、置顶、优先级、运行状态和报告，3.1 AI 只能写自身 `ai_assist_run` 和经人工提交的 `ai_assist_decision`，不得创建/关闭险情、改变险情状态、自动通知或控制设备。LLM 输出必须经过白名单、长度、citation 和敏感信息校验，失败时规则降级。
14. 系统只有一个应用 root；其他账号权限由 root 逐用户、逐条授权，无角色模板。
15. `ops.server.view` 不参与预览授权；预览使用 `media.preview.view` 加场所范围。
16. 证据下载使用 `evidence.view + evidence.export`。
17. LLM/Webhook/SMTP/短信密钥由 `fg-data` 使用 AES-256-GCM 与权限为 `0600` 的本地主密钥文件加密保存；`fg-core` 仅在单次流程中按最小权限请求 `fg-egress`。3.1 Source Secret 同样由 `fg-data` 加密保存，凭据解密、HMAC、Nonce 去重和原始消息落库只在 `fg-data` 内完成；`fg-core` 不接收、缓存或记录已存 Secret。
18. 禁止在日志、前端、IPC 事件或提交中写入密钥、密码、令牌和设备凭据。
19. 不提交 `reference/`、`vendor/downloads/`、FFmpeg 解压目录、数据库、媒体文件、日志、测试账号、`test/runtime/`、`test/build/`、`test/artifacts/` 和构建产物。
20. 不保留 Windows 运行时、PowerShell 主链、Windows DLL/import library、Named Pipe、Job Object 或 Windows 安装包分支。

## 3. 目录职责

| 目录 | 产品职责 | 当前状态 |
| --- | --- | --- |
| `cpp/factoryguard-supervisor/` | 生命周期、进程组、PID、日志、socket 回收 | supervisor manifest 拉起六个直接子模块、依赖就绪、正常停止和短时资源回收已通过黑盒流程；子模块连续两次 SIGKILL 后独立重启和资源回收已通过 CTest；fg-core IpcClient 已验证响应帧中途断开返回可重试错误；模块服务端半关闭、磁盘满和 supervisor 自身故障未验证 |
| `cpp/fg-core/` | 浏览器 HTTP/WS、HLS/证据字节代理、业务编排、Agent 快照 | 主要 HTTP/WS 路由、Provider 管理路由和邮件草稿/查询/确认路由已实现；system、固定快照 Agent 和权限化 WS 已通过短时黑盒流程 |
| `cpp/fg-device/` | ONVIF、GB/T 28181、RTSP 控制、发现、媒体票据 | v2 IPC 原型已实现；真实厂商矩阵未验证 |
| `cpp/fg-media/` | RTSP/RTP、系统 libav、录像、HLS、MP4、媒体文件 | v2 IPC、HLS 视频、合成源首分片 H.264+AAC 与 AAC 实际解码、视频 MP4 证据已通过短时黑盒流程；真实设备音频编码矩阵、浏览器播放、慢客户端和真实媒体矩阵未验证 |
| `cpp/fg-data/` | 唯一 SQLite、权限、险情、审计、Agent 持久化、密钥密文 | v2 IPC 已实现并有 CTest；系统完整性和备份 API 已具备；备份成功、目标不可创建/在线备份失败返回 `UNAVAILABLE`、残留文件清理和失败审计已有 selftest |
| `cpp/fg-ops/` | `/proc` 主机指标、模块健康、阈值判断 | v2 IPC 已实现；长期稳定性未验证 |
| `cpp/fg-egress/` | LLM、Webhook、SMTP、短信、URL allow-list | Webhook allow-list、Provider LLM、SMTP 传输和短信固定 HTTP JSON 传输已实现并有本地 CTest；真实企业 Provider/SMTP/短信网关联调、STARTTLS 过程夹具、AUTH LOGIN/OAuth2 和现场投递未验收 |
| `web/` | Vue 3 控制台，只访问 `fg-core` | 已存在 |
| `test/simulators/` | 外部 Python 协议、事件、媒体和黑盒测试工具 | 保留；不属于产品运行时 |
| `contracts/` | 3.0 当前 v2 契约 + 3.1 Phase 0 目标契约 + 明确标注的历史兼容契约 | 已分版本；3.1 目标契约均为 `DRAFT / TARGET / NOT IMPLEMENTED` |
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

当前基线（2026-12-15）：

- FactoryGuard 3.0 已结束开发，完整源码归档到 `master:3.0/`，源提交为 `735c90a6daa3a598f409e15e2176f448cb6e7001`。归档不是生产放行声明；3.0 的未验证项继续保留在 3.0 文档中。
- `develop` 已进入 FactoryGuard 3.1 开发；当前仅完成 Phase 0 契约、迁移设计、架构基线和基线验证记录，Phase 1 尚未开始，3.1 业务代码尚未实现。
- 3.0 基线在 `735c90a6daa3a598f409e15e2176f448cb6e7001` 上完成七工程构建/CTest（14/14）、Ruff、mypy、pytest（46 passed）和 Vue 生产构建；该结果只证明 3.0 基线门禁通过，不代表 3.1 业务已实现。详见 `docs/architecture/FactoryGuard_智守3.1_Phase0基线.md`。

3.1 按以下顺序推进，前一阶段门禁通过后再进入下一阶段：

1. Phase 1：SourceType/Source/Point、凭据注册与轮换、HMAC、原始消息箱、单条/批量 Ingress、幂等、重放和限流。
2. Phase 2：TelemetrySample、StandardEvent、确定性阈值/持续时间/两源规则、状态恢复和触发去重。
3. Phase 3：Incident 可空频道迁移、IncidentSource、多源证据、Source 健康和统一时间线，保证旧视频数据不回归。
4. Phase 4：人工上报、AI 险情草稿、运行记录、确认和幂等；AI 失败时人工上报必须仍可用。
5. Phase 5：无状态 IncidentAssistContext、AI 多源研判、validator、人工决定和规则降级。
6. Phase 6：Playwright、full-flow smoke、自定义 SourceType、报告、打包和生命周期测试。

保持未执行/未验证，不得写成通过：

- 两小时稳定性；
- 真实摄像头和厂商协议矩阵；
- 真实企业 LLM Provider/SMTP/短信网关联调；
- 另一台干净 Ubuntu 26.04 主机的安装/卸载恢复；
- 3.1 Phase 1 及后续业务实现。

不得为复杂日报、多智能体、聊天式 Agent、自动处置、未验证的真实摄像头兼容或正式安装包声明牺牲主链。M1 原型不通过时必须先修改 ADR，不得静默换方案或回退 Python 网络层。

## 7. 人工审核入口

- 审核流程：`docs/reviews/00_审核流程.md`
- 架构、fg-core 与 supervisor：`docs/reviews/01_架构与Python审核.md`
- 数据与运维：`docs/reviews/02_数据与运维审核.md`
- 设备与媒体：`docs/reviews/03_设备与媒体审核.md`
- 前端与端到端：`docs/reviews/04_前端与端到端审核.md`

没有审核意见闭环，不合并到 `master`。
