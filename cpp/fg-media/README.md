# fg-media

媒体模块：RTSP/RTP 接入、libav、录像、HLS、MP4 证据和缩略图。

- 独立 Named Pipe：`\\.\pipe\factoryguard-media`
- FFmpeg 固定目录：`cpp/fg-media/ffmpeg/`
- 不访问 SQLite。
- 直接链接 libav，不用 FFmpeg CLI 作为产品主路径。
