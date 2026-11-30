# fg-ops

运维观测模块。

- IPC 目录按顺序解析：`$FG_IPC_DIR`；未设置时 `$XDG_RUNTIME_DIR/factoryguard`；若 `XDG_RUNTIME_DIR` 也未设置则为 `/tmp/factoryguard-$UID`。
- 独立 Unix Domain Socket：`<IPC_DIR>/factoryguard-ops.sock`
- 采集 CPU、内存、磁盘、网络。
- 接收 Python 汇总的各模块 doctor。
- 不访问 SQLite，不读取媒体文件。
