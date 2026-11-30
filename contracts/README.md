# Contracts

本目录保存纯 C++ v2 当前契约，以及为追溯和显式兼容测试保留的历史 v1 契约。v1 不得描述为当前产品入口。

## 历史契约：v1 兼容

- `ipc-v1.md`：历史 Python Gateway/Agent 与四个 C++ 模块之间的 Linux Unix Domain Socket 契约，仅供追溯和兼容测试。
- `http-api-v1.md`：历史 Python FastAPI 浏览器 API，不是当前产品入口。
- `permission-catalog-v1.md`：首版权限点目录。
- `error-codes.md`：统一错误码和 HTTP 映射。

七个产品进程统一使用 8 字节 typed v2 帧；v1 编解码只保留为显式兼容测试和历史追溯。`fg-core` 已代理 bootstrap/login、设备、频道、HLS、险情、证据、用户写权限、运维和七模块聚合 health；固定快照 Agent、system/Provider 路由与正式七模块生命周期按状态文档逐项收口。`agent.tool_*` 和 `agent.context.*` 是历史名称；当前 Agent 流程不得调用，`fg-data` 会返回 `BAD_REQUEST`。

## 当前：v2（逐项实现，未覆盖项禁止按完成验收）

- `ipc-v2-draft.md`：supervisor + fg-core + 五个业务模块的星型 IPC。
- `agent-snapshot-v1.md`：固定快照、固定提示词、固定 JSON 和规则降级。
- `http-api-v2-draft.md`：由 fg-core 提供的 HTTP/WebSocket、HLS 与证据代理。

v2 文件中的 `TARGET / NOT IMPLEMENTED` 或逐项 `IMPLEMENTED / PARTIAL` 标记必须与状态文档、CTest 和黑盒证据一致。契约变更必须同步 C++、前端、测试和审核文档；不得把目标方法写成当前能力，也不得把 v1 兼容帧包装成“统一 v2 已完成”。
