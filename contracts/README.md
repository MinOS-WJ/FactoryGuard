# Contracts

本目录保存纯 C++ v2 当前契约、FactoryGuard 3.1 阶段契约，以及为追溯和显式兼容测试保留的历史 v1 契约。v1 不得描述为当前产品入口。3.1 Phase 1 的 `source-type-v1`、`ingress-v1` 与 Phase 2 的 `telemetry-v1`、`risk-rule-v1` 后端及对应 HTTP/IPC 增量已实现并通过门禁；Phase 3+ 契约仍标记为 `DRAFT / TARGET / NOT IMPLEMENTED`，不得写成已实现能力。

## 历史契约：v1 兼容

- `ipc-v1.md`：历史 Python Gateway/Agent 与四个 C++ 模块之间的 Linux Unix Domain Socket 契约，仅供追溯和兼容测试。
- `http-api-v1.md`：历史 Python FastAPI 浏览器 API，不是当前产品入口。
- `permission-catalog-v1.md`：首版权限点目录。
- `error-codes.md`：统一错误码和 HTTP 映射。

八进程产品运行时（supervisor + 7 个直接子模块）统一使用 8 字节 typed v2 帧；3.0 历史七进程记录见 `master:3.0/`，v1 编解码只保留为显式兼容测试和历史追溯。`fg-core` 已代理 bootstrap/login、SourceType/Source/凭据/健康、Ingress、遥测查询/摘要/保留清理、RiskRule 管理/评估/触发查询、设备/频道、HLS、险情、证据、用户写权限、运维、system integrity/backup、fg-agent 转发、Provider 管理路由、邮件草稿/查询/确认路由和权限化 WebSocket；supervisor manifest 已能拉起七个直接子模块。`egress.llm.complete`、Provider 驱动的固定快照报告、`egress.smtp.send` 和 `egress.sms.send` 传输已有本地 CTest；邮件草稿、内容策略自审核、内容哈希、一次性确认、Outbox 投递成功/失败/超时和状态持久化也已有本地夹具。真实企业 SMTP、STARTTLS 过程夹具、前端邮件操作页、现场投递回执和真实短信网关联调仍未验收。`agent.tool_*` 和 `agent.context.*` 是历史名称；当前 Agent 流程不得调用，`fg-data` 会返回 `BAD_REQUEST`。

## 当前：v2（逐项实现，未覆盖项禁止按完成验收）

- `ipc-v2-draft.md`：supervisor 管理七个直接子模块（8 进程），业务模块通过各自 UDS 与 `fg-core` 形成星型 IPC，并记录 `fg-agent`/`fg-egress` 受控白名单直连。
- `agent-snapshot-v1.md`：独立 `fg-agent` 的固定快照、固定提示词、固定 JSON 和规则降级。
- `http-api-v2-draft.md`：由 fg-core 提供的 HTTP/WebSocket、HLS、证据代理、Source/Ingress Phase 1、遥测/规则 Phase 2 路由和后续目标路由。

v2 文件中的 `TARGET / NOT IMPLEMENTED` 或逐项 `IMPLEMENTED / PARTIAL` 标记必须与状态文档、CTest 和黑盒证据一致。契约变更必须同步 C++、前端、测试和审核文档；不得把目标方法写成当前能力，也不得把 v1 兼容帧包装成“统一 v2 已完成”。

## 3.1 阶段契约

### Phase 1 已实现

- `ingress-v1.md`（`IMPLEMENTED / PHASE 1`）：统一机器 Ingress、Source HMAC 认证、时间窗、重放与幂等、原始消息箱、单条/批量接收和 receipt；mTLS 客户端证书验证仍为 `TARGET`（当前 fail-closed）。
- `source-type-v1.md`（`IMPLEMENTED / PHASE 1`）：不可变 SourceType Manifest、五个内置类型、Source/Point/Credential/Health 模型、root-only 凭据和私有协议 Adapter 边界；Source 管理前端 UI 仍为 `TARGET`。

对应 HTTP/IPC/权限增量记录在 `http-api-v2-draft.md` 第 11 节、`ipc-v2-draft.md` 第 12 节、`permission-catalog-v1.md` 和 `error-codes.md`；实现与验证证据见 [`docs/architecture/FactoryGuard_智守3.1_Phase1实现与验证.md`](../docs/architecture/FactoryGuard_智守3.1_Phase1实现与验证.md)。

### Phase 2 后端已实现

- `telemetry-v1.md`（`PARTIAL / PHASE 2 BACKEND IMPLEMENTED`）：遥测样本、稳定/回退去重、有限查询、摘要与 `factId`、缺测/质量/序号统计和保留清理已实现；Phase 5 LLM 上下文消费与 `factId` validator 仍为 `TARGET / NOT IMPLEMENTED`。
- `risk-rule-v1.md`（`PARTIAL / PHASE 2 RULE ENGINE IMPLEMENTED`）：声明式白名单规则、阈值/持续时间/变化率/逻辑/两源时间窗、状态恢复、陈旧计时器复位、触发去重和审计已实现；Phase 3 统一 Incident 查找/关联、`incident_source` 和严重度升级仍为 `TARGET / NOT IMPLEMENTED`。

对应 HTTP/IPC 增量记录在 `http-api-v2-draft.md` 第 11.3 节、`ipc-v2-draft.md` 第 12.2–12.3 节；实现与验证证据见 [`docs/architecture/FactoryGuard_智守3.1_Phase2实现与验证.md`](../docs/architecture/FactoryGuard_智守3.1_Phase2实现与验证.md)。

### Phase 3+ 目标契约（DRAFT / TARGET / NOT IMPLEMENTED）

以下文件仍为后续阶段目标，当前不得宣称实现：

- `incident-assist-v1.md`：统一险情、多源证据、人工上报和无状态 AI 草稿/研判/人工决定流程。

### 3.1 设备网络与连接器增量（已实现）

- `device-network-v1.md`（`IMPLEMENTED / 3.1 DEVICE-NETWORK INCREMENT`）：V4 迁移、拓扑节点/关联、场景闭包与场景关联、协议无关连接器网关与凭据、设备网络配置导入导出、业务态势事件与事件驱动 Agent 摘要。

对应实现边界：统一 Incident、多源证据、人工上报和 Phase 5 无状态 AI 辅助仍为 `TARGET / NOT IMPLEMENTED`；真实厂商协议矩阵、两小时稳定性、真实 LLM/SMTP/短信网关联调与干净 Ubuntu 主机安装验证仍未验收。
