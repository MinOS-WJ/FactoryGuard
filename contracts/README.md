# Contracts

本目录保存纯 C++ v2 当前契约、FactoryGuard 3.1 Phase 0 目标契约，以及为追溯和显式兼容测试保留的历史 v1 契约。v1 不得描述为当前产品入口。3.1 目标契约统一标记为 `DRAFT / TARGET / NOT IMPLEMENTED`，不得写成已实现能力。

## 历史契约：v1 兼容

- `ipc-v1.md`：历史 Python Gateway/Agent 与四个 C++ 模块之间的 Linux Unix Domain Socket 契约，仅供追溯和兼容测试。
- `http-api-v1.md`：历史 Python FastAPI 浏览器 API，不是当前产品入口。
- `permission-catalog-v1.md`：首版权限点目录。
- `error-codes.md`：统一错误码和 HTTP 映射。

七个产品进程统一使用 8 字节 typed v2 帧；v1 编解码只保留为显式兼容测试和历史追溯。`fg-core` 已代理 bootstrap/login、设备、频道、HLS、险情、证据、用户写权限、运维、system integrity/backup、固定快照 Agent、Provider 管理路由、邮件草稿/查询/确认路由和权限化 WebSocket；supervisor manifest 已能拉起六个直接子模块。`egress.llm.complete`、Provider 驱动的固定快照报告、`egress.smtp.send` 和 `egress.sms.send` 传输已有本地 CTest；邮件草稿、内容策略自审核、内容哈希、一次性确认、Outbox 投递成功/失败/超时和状态持久化也已有本地夹具。真实企业 SMTP、STARTTLS 过程夹具、前端邮件操作页、现场投递回执和真实短信网关联调仍未验收。`agent.tool_*` 和 `agent.context.*` 是历史名称；当前 Agent 流程不得调用，`fg-data` 会返回 `BAD_REQUEST`。

## 当前：v2（逐项实现，未覆盖项禁止按完成验收）

- `ipc-v2-draft.md`：supervisor 管理六个直接子模块，业务模块通过各自 UDS 与 `fg-core` 形成星型 IPC。
- `agent-snapshot-v1.md`：固定快照、固定提示词、固定 JSON 和规则降级。
- `http-api-v2-draft.md`：由 fg-core 提供的 HTTP/WebSocket、HLS 与证据代理。

v2 文件中的 `TARGET / NOT IMPLEMENTED` 或逐项 `IMPLEMENTED / PARTIAL` 标记必须与状态文档、CTest 和黑盒证据一致。契约变更必须同步 C++、前端、测试和审核文档；不得把目标方法写成当前能力，也不得把 v1 兼容帧包装成“统一 v2 已完成”。

## 3.1 Phase 0 目标契约（DRAFT / TARGET / NOT IMPLEMENTED）

以下文件定义 FactoryGuard 3.1 多源安全接入与 AI 辅助的 Phase 0 目标边界，当前均尚未实现。只有对应阶段的 CTest、黑盒验收和状态文档更新完成后，才能把具体条目改为 `IMPLEMENTED`。

- `ingress-v1.md`：统一机器 Ingress、Source HMAC/mTLS 认证、重放与幂等、原始消息箱和批量接收。
- `source-type-v1.md`：不可变 SourceType Manifest、内置类型、Source/Point/Credential/Health 模型和私有协议 Adapter 边界。
- `telemetry-v1.md`：遥测样本、去重、时间与缺测、有限查询、LLM 聚合摘要和保留策略。
- `risk-rule-v1.md`：确定性风险规则、状态恢复、两源时间窗、触发去重和险情关联。
- `incident-assist-v1.md`：统一险情、多源证据、人工上报和无状态 AI 草稿/研判/人工决定流程。

对应的 HTTP、IPC、权限和错误码目标增量分别记录在 `http-api-v2-draft.md` 第 11 节、`ipc-v2-draft.md` 第 12 节、`permission-catalog-v1.md` 和 `error-codes.md`。
