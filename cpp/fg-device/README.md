# fg-device

摄像头设备面模块：GB/T 28181、ONVIF、RTSP 控制、事件和媒体票据。

- 独立 Named Pipe：`\\.\pipe\factoryguard-device`
- 不访问 SQLite。
- 不直接调用其他 C++ 模块。
- 允许按协议打开摄像头控制端口。
