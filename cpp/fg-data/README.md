# fg-data

唯一 SQLite 模块。

- 独立 Unix Domain Socket：`${FG_IPC_DIR:-$XDG_RUNTIME_DIR/factoryguard}/factoryguard-data.sock`
- 管理 `factoryguard.db` 和 `agent_scheduler.db`。
- 负责鉴权、权限、险情、审计、Agent 持久化、Provider 配置和 AES-256-GCM 密钥存储。
- SQLite 3.54.1 amalgamation 已放入 `third_party/sqlite/`。
- 其他 C++ 模块和 Python 不直接打开 SQLite。
