# Contracts

本目录同时保存当前 v1 实现契约和纯 C++ v2 迁移目标契约。两者不得混写。

## 当前可运行：v1

- `ipc-v1.md`：Python Gateway/Agent 与四个 C++ 模块之间的 Linux Unix Domain Socket 契约。
- `http-api-v1.md`：当前 Python FastAPI 提供的浏览器 API。
- `permission-catalog-v1.md`：首版权限点目录。
- `error-codes.md`：统一错误码和 HTTP 映射。

v1 是当前可运行事实。`agent.tool_*` 和 `agent.context.*` 是冻结契约中的 legacy 名称；新 Agent 流程不再调用它们，`fg-data` 对相关请求返回 `BAD_REQUEST`。

## 目标：v2（未实现）

- `ipc-v2-draft.md`：supervisor + fg-core + 五个业务模块的星型 IPC。
- `agent-snapshot-v1.md`：固定快照、固定提示词、固定 JSON 和规则降级。
- `http-api-v2-draft.md`：由 fg-core 提供的 HTTP/WebSocket、HLS 与证据代理。

v2 文件中的 `TARGET / NOT IMPLEMENTED` 在实现和验收完成前不得删除。契约变更必须同步 C++、前端、测试和审核文档；不得把目标方法写成当前能力。
