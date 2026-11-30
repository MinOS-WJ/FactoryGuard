# fg-media

媒体模块：RTSP/RTP 接入、libav、录像、HLS、MP4 证据和缩略图。

- 独立 Unix Domain Socket：`${FG_IPC_DIR:-$XDG_RUNTIME_DIR/factoryguard}/factoryguard-media.sock`
- 媒体库：Ubuntu 系统 `libavformat/libavcodec/libavutil/libswscale/libswresample`
- 不访问 SQLite。
- 直接链接 libav，不用 FFmpeg CLI 作为产品主路径。
