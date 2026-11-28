# External Simulators

测试专用外部模拟器，不属于产品安装包。

计划：

- `rtsp_source.py`
- `gb28181_sim.py`
- `onvif_sim.py`
- `event_control_sim.py`
- 4 路并发启动脚本

模拟器可以用 Python 控制测试视频生成和协议信令，但产品媒体主路径必须由 `fg-media` 直接链接 libav。
