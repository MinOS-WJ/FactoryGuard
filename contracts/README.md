# Contracts

本目录同时保存当前 v1 实现契约和纯 C++ v2 迁移目标契约。两者不得混写。

## 当前迁移基线：v1 兼容 + C++ 主链

- `ipc-v1.md`：Python Gateway/Agent 与四个 C++ 模块之间的 Linux Unix Domain Socket 契约。
- `http-api-v1.md`：当前 Python FastAPI 提供的浏览器 API。
- `permission-catalog-v1.md`：首版权限点目录。
- `error-codes.md`：统一错误码和 HTTP 映射。

v1 IPC 仍是四个业务模块和 `fg-core` 之间的兼容事实；supervisor 与 `fg-egress` 的管理面使用 typed v2 帧。`fg-core` 已代理 bootstrap/login、设备、频道、HLS、险情和证据等主链路由，但尚未完成用户写路由、运维/系统聚合、固定快照 Agent 和正式七模块生命周期。`agent.tool_*` 和 `agent.context.*` 是冻结契约中的 legacy 名称；新 Agent 流程不再调用它们，`fg-data` 对相关请求返回 `BAD_REQUEST`。

## 目标：v2（部分实现，禁止按完成验收）

- `ipc-v2-draft.md`：supervisor + fg-core + 五个业务模块的星型 IPC。
- `agent-snapshot-v1.md`：固定快照、固定提示词、固定 JSON 和规则降级。
- `http-api-v2-draft.md`：由 fg-core 提供的 HTTP/WebSocket、HLS 与证据代理。

v2 文件中的 `TARGET / NOT IMPLEMENTED` 或逐项 `IMPLEMENTED / PARTIAL` 标记必须与状态文档、CTest 和黑盒证据一致。契约变更必须同步 C++、前端、测试和审核文档；不得把目标方法写成当前能力，也不得把 v1 兼容帧包装成“统一 v2 已完成”。
