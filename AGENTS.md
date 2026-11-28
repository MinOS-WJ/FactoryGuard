# FactoryGuard Codex 开发规则

本文件是 Codex 在仓库中的最高优先级开发约束。所有开发任务先读取本文件，再读取 `docs/architecture/` 和下发的任务提示词。

## 1. 开发模式

- 由一个 Codex 窗口完成全部代码开发，不创建多智能体开发团队。
- 人工只做远程代码审核、关键决策和验收，不参与日常编码。
- 使用短分支和提交记录隔离工作，不把所有改动堆成一次提交。
- 同一时间只运行一套全栈 integration 环境，避免端口、数据库和媒体目录冲突。
- 当前 Codex 沙箱可能把 `.git` 视为只读目录；`git add/commit/branch` 需要批准时，应合并为一次 Git 操作集中申请。
- 每日结束前必须留下可启动版本或明确标注不可启动的原因。

## 2. 不可突破的架构边界

1. Python 负责全部应用层网络：浏览器 HTTP/WebSocket、HLS 代理、LLM HTTP、Webhook、SMTP、短信。
2. C++ 只保留 4 个模块：`fg-device`、`fg-media`、`fg-data`、`fg-ops`。
3. C++ 负责摄像头设备面网络、RTSP/RTP 媒体、文件、SQLite 和主机指标。
4. Python 不打开 SQLite、不读取录像/证据文件、不链接 FFmpeg、不直接接摄像头协议。
5. 只有 `fg-data` 可以打开 SQLite；其他 C++ 模块和 Python 不得包含 SQLite 客户端依赖。
6. Python 与 C++ 只通过本机 IPC 通信，不占用网络端口承载 IPC：Windows 使用 Named Pipe，Ubuntu/Linux 使用受权限保护的 Unix Domain Socket。
7. C++ 模块之间不直接调用、不共享源码、不共享内存、不共享编译接口库。
8. 每个 C++ 模块拥有独立进程、独立 CMake 工程、独立 `doctor` 和独立重启能力。
9. 首版不提供模块热更新。
10. 不建立 `fg-integration` 或其他集中式 C++ 网络模块。
11. 实时预览使用 HLS；`fg-media` 直接链接 libav，不使用 FFmpeg CLI 作为产品主链路。
12. Agent 只读业务数据；只能写自身任务、置顶、优先级、运行状态和报告。
13. Agent 不存在业务动作单、确认后执行、设备控制或自动处置路径。
14. 系统只有一个应用 root；其他账号权限由 root 逐用户、逐条授权，无角色模板。
15. `ops.server.view` 不参与预览授权；预览使用 `media.preview.view` 加场所范围。
16. 证据下载使用 `evidence.view + evidence.export`。
17. LLM/Webhook/SMTP/短信密钥由 `fg-data` 加密保存：Windows 使用 DPAPI；Linux 使用 AES-256-GCM 与权限为 0600 的本地主密钥文件。Python 仅在单次请求内临时取用。
18. 禁止在日志、前端、IPC 事件或提交中写入密钥、密码、令牌和设备凭据。
19. 不提交 `reference/`、`vendor/downloads/`、FFmpeg 解压目录、数据库、媒体文件、日志和构建产物。

## 3. 目录职责

| 目录 | 职责 |
| --- | --- |
| `python/` | Gateway、业务编排、Agent、网络适配、跨平台模块管理、launcher |
| `cpp/fg-device/` | GB/T 28181、ONVIF、RTSP 控制、事件、媒体票据 |
| `cpp/fg-media/` | RTSP/RTP、libav、录像、HLS、MP4 证据 |
| `cpp/fg-data/` | 唯一 SQLite、权限、险情、审计、Agent 持久化、跨平台密钥存储 |
| `cpp/fg-ops/` | 主机指标、模块健康、阈值判断 |
| `web/` | Vue 3 控制台 |
| `simulators/` | 外部 Python 协议和媒体模拟器 |
| `contracts/` | IPC/API/错误码契约，由开发任务统一维护 |
| `docs/` | 架构、团队任务、Codex 提示词和审核清单 |

## 4. Git 工作流

- 从 `develop` 创建短分支。
- 分支命名：
  - `feat/<scope>`
  - `fix/<scope>`
  - `docs/<scope>`
  - `chore/<scope>`
- 提交信息使用：
  - `feat(data): ...`
  - `feat(media): ...`
  - `fix(ipc): ...`
  - `docs(arch): ...`
  - `test(e2e): ...`
- 每个提交尽量对应一个可验证增量。
- 禁止 force push。
- 禁止直接提交到 `master`。
- 合并到 `develop` 前必须完成对应审核清单。
- D4 创建 `release/4day-demo`，四项审核全部通过后合入 `master`。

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

## 6. 四天优先顺序

1. 契约和 4 个 C++ 模块骨架。
2. root 登录、频道查询、HLS 预览、运维状态。
3. 事件 → 险情 → MP4 证据。
4. 权限逐条授权、Agent 只读摘要。
5. 4 路模拟源连续运行 2 小时。
6. 安装包留到后续。

不得为真实摄像头兼容、复杂日报、多智能体或正式安装包牺牲主链。

## 7. 人工审核入口

- 审核流程：`docs/reviews/00_审核流程.md`
- 架构与 Python：`docs/reviews/01_架构与Python审核.md`
- 数据与运维：`docs/reviews/02_数据与运维审核.md`
- 设备与媒体：`docs/reviews/03_设备与媒体审核.md`
- 前端与端到端：`docs/reviews/04_前端与端到端审核.md`

没有审核意见闭环，不合并到 `master`。
