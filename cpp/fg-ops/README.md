# fg-ops

运维观测模块。

- IPC 目录按顺序解析：`$FG_IPC_DIR`；未设置时 `$XDG_RUNTIME_DIR/factoryguard`；若 `XDG_RUNTIME_DIR` 也未设置则为 `/tmp/factoryguard-$UID`。
- 独立 Unix Domain Socket：`<IPC_DIR>/factoryguard-ops.sock`
- 采集 CPU、内存、磁盘、网络。
- 接收 `fg-core` 或 supervisor 汇总的各模块 doctor；不依赖 Python 运行时。
- 不访问 SQLite，不读取媒体文件。
- 当前 IPC 帧为 v1 兼容的 4 字节长度前缀；管理面统一 v2 前不得宣称协议已完成。
