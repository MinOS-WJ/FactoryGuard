# fg-discovery

数据源发现模块（原 `fg-device`）：按协议发现和探测摄像头、传感器等数据源，并返回可重命名的 Source 候选。摄像头 ONVIF/GB/T 28181/RTSP、媒体票据和既有摄像头控制接口继续保留。

- IPC 目录按顺序解析：`$FG_IPC_DIR`；未设置时 `$XDG_RUNTIME_DIR/factoryguard`；若 `XDG_RUNTIME_DIR` 也未设置则为 `/tmp/factoryguard-$UID`。
- 独立 Unix Domain Socket：`<IPC_DIR>/factoryguard-discovery.sock`
- `source.discover` 返回 `sources` 候选数组；`suggestedName` 可在注册 Source 时修改，`sourceId` 在注册后保持稳定。
- 摄像头候选指向媒体拓扑；传感器等非视频来源不伪造频道或媒体文件。
- 不访问 SQLite。
- 不直接调用其他 C++ 模块。
- 允许按协议打开摄像头/数据源探测端口。
