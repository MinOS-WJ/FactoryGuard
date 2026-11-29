# Simulators

外部测试工具，不属于产品安装包。

- `rtsp_source.py`：MediaMTX/FFmpeg 推流运行时，默认读取 `videos-for-test/` 下的 MP4/MOV/MKV，不足 4 路时循环复用；没有素材时退回 testsrc2 合成画面，可用 `--synthetic` 强制合成源。
- `rtsp_cli.py`：图形化启动入口。直接运行会打开控制窗口，可选择 1-4 路通道并启动/停止推流；加 `--headless` 时作为主程序启动器的隐藏运行时。
- `stability_test.py`：创建 4 路 HLS、触发一次事件切片、每 30 秒记录健康/媒体/进程指标，输出 `logs/stability-*`。

MediaMTX 是独立便携可执行程序，不是 Python 库。FFmpeg CLI 只用于测试源，产品媒体路径由 `fg-media` 直接链接 libav。

## 图形化使用

双击 `testbuild\rtsp-simulator\rtsp-simulator.exe` 打开控制窗口：

- 选择通道数。
- 点击“启动推流”后访问 `rtsp://127.0.0.1:8554/ch1` 至 `/ch4`。
- 点击“停止推流”或关闭窗口会回收 MediaMTX 与 FFmpeg。
- 主程序启动器已经运行时，推流工具会自动以 `--headless` 启动；不要重复打开独立工具，否则会提示 `8554` 端口占用。
