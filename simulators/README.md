# Simulators

外部测试工具，不属于产品安装包。

- `rtsp_source.py`：启动 MediaMTX，并通过 FFmpeg 发布 4 路 RTSP 测试画面。默认读取 `videos-for-test/` 下的 MP4/MOV/MKV，不足 4 路时循环复用；没有素材时退回 testsrc2 合成画面，可用 `--synthetic` 强制合成源。
- `stability_test.py`：创建 4 路 HLS、触发一次事件切片、每 30 秒记录健康/媒体/进程指标，输出 `logs/stability-*`。

MediaMTX 是独立便携可执行程序，不是 Python 库。FFmpeg CLI 只用于测试源，产品媒体路径由 `fg-media` 直接链接 libav。
