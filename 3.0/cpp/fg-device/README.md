# fg-device

摄像头设备面模块：GB/T 28181、ONVIF、RTSP 控制、事件和媒体票据。

- IPC 目录按顺序解析：`$FG_IPC_DIR`；未设置时 `$XDG_RUNTIME_DIR/factoryguard`；若 `XDG_RUNTIME_DIR` 也未设置则为 `/tmp/factoryguard-$UID`。
- 独立 Unix Domain Socket：`<IPC_DIR>/factoryguard-device.sock`
- 不访问 SQLite。
- 不直接调用其他 C++ 模块。
- 允许按协议打开摄像头控制端口。
