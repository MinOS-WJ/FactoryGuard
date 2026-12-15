# FactoryGuard 智守 3.0 决议记录

> 快照日期：2026-12-02
> 状态：项目负责人当前技术决议；不是会议纪要，不虚构参会人或审批。
> 约束：本索引解释“为什么”，当前实现程度和验证证据以 [`../architecture/FactoryGuard_智守3.0_纯C++实现状态.md`](../architecture/FactoryGuard_智守3.0_纯C++实现状态.md) 与 [`../testing/验收报告.md`](../testing/验收报告.md) 为准。

| ID | 状态 | 决议 | 理由与当前证据 | 主要替代项 |
| --- | --- | --- | --- | --- |
| DEC-001 | 已采纳 | 产品运行时主体使用纯 C++20 | 消除 Python 产品运行时和多语言启动链；当前 `scripts/start_linux.sh` 由 supervisor manifest 启动六个直接子模块 | Python 编排 + C++ 数据面 |
| DEC-002 | 已采纳 | 只支持 Ubuntu/Linux | 统一原生 ELF、UDS、`/proc` 和 `pkg-config`；不保留 Windows 运行分支 | Windows 单机版、双平台兼容层 |
| DEC-003 | 已采纳 | 采用 supervisor + 六个直接子模块的总分结构 | supervisor 只管理生命周期；`fg-core` 是唯一业务入口；总计七个产品进程 | 单体 C++、集中式 `fg-integration`、多智能体微服务 |
| DEC-004 | 已采纳 | 子模块通过 typed v2 UDS 与 `fg-core` 星型通信 | 本机 IPC 不占 TCP 端口，来源身份可校验；模块不直接调用或共享接口库 | 共享库直调、TCP IPC、消息中间件 |
| DEC-005 | 已采纳 | `fg-media` 直接链接 Ubuntu 系统 libav | 避免 FFmpeg CLI 子进程和私有二进制分发作产品主链；当前由 `pkg-config` 发现系统库 | FFmpeg CLI、私有 FFmpeg ZIP、MediaMTX 产品化 |
| DEC-006 | 已采纳 | `fg-data` 是 SQLite 唯一 Owner | 单一事务和迁移边界；其他模块不得打开数据库 | 多进程共享 SQLite、独立 ORM 数据层 |
| DEC-007 | 已采纳 | `fg-device` 是设备协议与凭据唯一 Owner | 隔离厂商协议、地址和凭据；真实设备矩阵尚未验证 | `fg-core` 直连 RTSP/ONVIF、每厂商独立进程 |
| DEC-008 | 已采纳 | Agent 使用固定授权快照、固定提示词/模板和 validator，不做 tool-call | 可审计、可降级，禁止自主查询和设备控制；当前固定规则报告和固定意图问询已实现，问询不是开放域对话 | ReAct/tool-call、自主多步 Agent、开放域聊天 |
| DEC-009 | 部分实现 | 外发采用草稿、确定性自审核、内容哈希、一次性确认和受控传输 | 降低误发、重放和秘密泄露风险；草稿到 Outbox 的 C++ 组件链、Provider/LLM、SMTP、短信底层传输已有本地测试，DeepSeek 官方 `deepseek-flash` 双格式已完成真实 smoke；前端邮件操作页、其他企业 Provider/SMTP/短信网关联调和现场投递仍未完成 | 模型直接发送、人工复制粘贴、自动重试 |
| DEC-010 | 已采纳 | C++/Linux 经济性必须同功能、同硬件、同负载实测 | 当前只能描述结构性潜力和可测量基础，不能宣称已量化降本 | 仅凭语言或包体积推断降本 |

## 维护规则

- 新增或推翻决议时必须注明日期、动机、证据和替代方案。
- `TARGET` 不能因设计文档完成而升级为 `IMPLEMENTED`。
- 实现状态变化时同步更新状态文档、契约和验收报告，不在本索引复制逐路由状态。
