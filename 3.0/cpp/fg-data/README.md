# fg-data

唯一 SQLite 模块。

- IPC 目录按顺序解析：`$FG_IPC_DIR`；未设置时 `$XDG_RUNTIME_DIR/factoryguard`；若 `XDG_RUNTIME_DIR` 也未设置则为 `/tmp/factoryguard-$UID`。
- 独立 Unix Domain Socket：`<IPC_DIR>/factoryguard-data.sock`
- 管理 `factoryguard.db` 和 `agent_scheduler.db`。
- 负责鉴权、权限、险情、审计、Agent 持久化、Provider 配置和 AES-256-GCM 密钥存储。
- SQLite 3.54.1 amalgamation 已放入 `third_party/sqlite/`。
- 其他 C++ 模块和 Python 不直接打开 SQLite。
- 用户写操作必须由 root 逐项授权；未知用户、权限键和场所必须显式失败，不能静默忽略。
