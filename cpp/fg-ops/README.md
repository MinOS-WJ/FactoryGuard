# fg-ops

运维观测模块。

- 独立 Unix Domain Socket：`${FG_IPC_DIR:-$XDG_RUNTIME_DIR/factoryguard}/factoryguard-ops.sock`
- 采集 CPU、内存、磁盘、网络。
- 接收 Python 汇总的各模块 doctor。
- 不访问 SQLite，不读取媒体文件。
