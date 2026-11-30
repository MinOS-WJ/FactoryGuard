# fg-ops

运维观测模块。

- IPC 目录按顺序解析：`$FG_IPC_DIR`；未设置时 `$XDG_RUNTIME_DIR/factoryguard`；若 `XDG_RUNTIME_DIR` 也未设置则为 `/tmp/factoryguard-$UID`。
- 独立 Unix Domain Socket：`<IPC_DIR>/factoryguard-ops.sock`
- 采集 CPU、内存、磁盘、网络。
- 接收 `fg-core` 或 supervisor 汇总的各模块 doctor；不依赖 Python 运行时。
- 不访问 SQLite，不读取媒体文件。
- 产品 IPC 使用 8 字节 typed v2 帧；4 字节 v1 帧不再作为默认兼容路径。
