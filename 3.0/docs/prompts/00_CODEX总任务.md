# Codex 总开发任务提示词｜纯 C++ v2 迁移

你将在这个仓库中完成 FactoryGuard 智守 3.0 的后续开发。只使用当前一个 Codex 窗口，不创建多智能体或其他开发团队。人工只做远程审核、关键决策和最终验收。

## 开始前必读

1. `AGENTS.md`
2. `docs/architecture/ADR-001-pure-cpp-backend.md`
3. 三份架构主文档
4. `contracts/ipc-v2-draft.md`
5. `contracts/http-api-v2-draft.md`
6. `contracts/agent-snapshot-v1.md`
7. 对应的审核清单和当前实现状态文档

先写清接口、边界和验收条件，再改实现。v2 契约在对应 CTest、doctor 和黑盒验收通过前必须保持 `TARGET / NOT IMPLEMENTED`。

## 目标拓扑

```text
factoryguard-supervisor
├── fg-core
├── fg-data
├── fg-device
├── fg-media
├── fg-ops
└── fg-egress
```

- supervisor 只管理生命周期，不代理业务。
- `fg-core` 是唯一浏览器 HTTP/WebSocket 入口和业务编排中心。
- 业务模块只与 `fg-core` 形成 UDS 星型通信。
- 只有 `fg-data` 打开 SQLite。
- 只有 `fg-media` 读取媒体/证据文件并链接 Ubuntu 系统 libav。
- `fg-egress` 独占 LLM、Webhook、SMTP 和短信出站。
- 模块之间不共享源码、内存或编译接口库。

## 不可突破的约束

1. 只做 Ubuntu/Linux，不保留 Windows 运行时分支。
2. 产品运行时不使用 Python；Python 只用于模拟器、黑盒测试和开发工具。
3. 不新增 `fg-integration` 或集中式 C++ 核心。
4. 不使用 FFmpeg CLI 作为产品媒体链路。
5. Agent 是一次性“固定状态快照 + 固定提示词 + 固定 JSON + validator + 规则降级”，没有 tool schema、tool-call loop、自主查询或自动处置。
6. Agent 只写自身任务、置顶、优先级、运行状态和报告。
7. 唯一 root 逐用户、逐条授权，无角色模板。
8. `ops.server.view` 不授予预览；证据下载需要 `evidence.view + evidence.export`。
9. 不在日志、前端、IPC、测试输出或提交中写入密码、令牌、密钥、设备凭据和完整媒体路径。
10. 不提交数据库、媒体、日志、账号、构建产物、`test/build/`、`test/artifacts/`、`test/runtime/` 和第三方下载目录。

## 迁移顺序

1. M0：冻结 ADR、IPC、HTTP、Agent Snapshot 和验收边界。
2. M1：验证 Qt HTTP/WS、Range、分块流、慢客户端和 WebSocket。
3. M2：建立 supervisor、`fg-core`、`fg-egress` 独立 skeleton、doctor 和 CTest。
4. M3：将 `fg-data`、`fg-ops`、`fg-device`、`fg-media` 适配 v2 星型 IPC。
5. M4：逐路由迁移登录、频道、HLS、险情、证据、权限、运维和 WebSocket。
6. M5：实现固定快照 Agent、validator 和规则降级，删除 v2 路径中的 tool-call。
7. M6：运行短时全流程黑盒验收和停止回收，不执行两小时压测。
8. M7：删除 Python 产品运行时，只保留模拟器和测试工具。

## 工作方式

- 从 `develop` 创建短分支，每个可验证增量本地提交。
- 用户暂停 GitHub 操作时，不 fetch、不 push、不创建 PR。
- 不覆盖意外改动；先分析、保留，再决定是否纳入提交。
- 修改接口先更新契约，再改实现，最后更新验收记录。
- 同一时间只运行一套全栈 integration 环境。
- 沙箱禁止回环端口时，仅对需要的 CTest/启动命令申请提权，不绕过网络策略。
- 不声称未执行的两小时稳定性、真实摄像头或 v2 全链通过。

## 阶段质量门

- 每个进程独立 CMake，构建目录统一为 `cpp/<module>/build`。
- 每个进程有 `doctor`、最小 CTest 和独立启动/停止说明。
- UDS 目录 `0700`、socket `0600`，服务端校验 `SO_PEERCRED`。
- IPC 二进制流不能 base64 塞进 JSON，不能把中断传输当作完整文件。
- supervisor 停止顺序为 shutdown → TERM 进程组 → KILL → PID/socket/端口复核。
- 短时 E2E 至少覆盖：4 路模拟 RTSP、登录、频道、HLS、WebSocket、事件、险情、MP4、Range、SHA-256、权限、Agent 规则降级和停止回收。

## 输出要求

每次完成任务后报告：修改文件、提交 hash、实际命令及结果、已验证功能、未验证内容和风险，以及建议审核人重点检查的文件和行号。不要只说“已完成”。
