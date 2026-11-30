# FactoryGuard 智守 3.0 四日开发任务书｜C++ B（fg-device / fg-media）

> 文档版本：V2.0
> 修订日期：2026-11-30
> 角色：设备面协议与媒体文件所有者
> 当前事实：两模块均使用 typed v2 IPC 并可独立构建；真实媒体矩阵和短时全流程仍待验收

## 1. 模块职责

### fg-device

- ONVIF、GB/T 28181、RTSP 控制、发现、事件候选和媒体票据。
- 不打开 SQLite，不写媒体文件，不提供浏览器 API。
- 设备地址和凭据只在本模块内使用，不进入日志或 `fg-core` 明文响应。

### fg-media

- RTSP/RTP、Ubuntu 系统 libav、录像、HLS、MP4 和媒体文件所有权。
- 只有本模块可以读取媒体/证据文件并返回二进制 transfer。
- 不打开 SQLite，不提供浏览器 API，不使用 FFmpeg CLI 作为产品主路径。
- 不接收任意本地路径；只接受 `fg-core` 转发、`fg-data` 已授权的证据票据。

## 2. P0 工作

1. 维持 typed v2 JSON/BINARY 帧；历史 v1 编解码只保留显式兼容测试。
2. `fg-device` 完成 `device.discover`、`device.health`、媒体票据和事件候选。
3. `fg-media` 完成 HLS open、分片 transfer、clip enqueue、evidence open、Range/取消。
4. 二进制块建议 ≤64 KiB，支持慢客户端、背压、取消和不完整传输识别。
5. `doctor.get` 报告 libav 版本、HLS/MP4 能力和最后错误，不泄露路径。
6. 测试真实 MP4 分片、视频和 AAC 音频；发现损坏时记为 P1，不掩盖。
7. 停止时结束所有媒体会话、等待写线程、关闭 socket 并清理临时文件。

## 3. 第三方策略

- Qt Core/Network 通过 Ubuntu 系统包 `find_package` 解析。
- libav 通过 `pkg-config` 链接系统 `libavformat/libavcodec/libavutil/libswscale/libswresample`。
- 不使用 `FFMPEG_ROOT`、私有 FFmpeg ZIP、Windows DLL/import library 或 MinGW。
- 测试推流可使用系统 FFmpeg CLI，但不得成为产品媒体主链路。
- 记录系统包版本、许可证和发行组合。

## 4. 构建和测试

```bash
for m in factoryguard-supervisor fg-core fg-data fg-ops fg-device fg-media fg-egress; do
  cmake -S "cpp/$m" -B "cpp/$m/build" -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build "cpp/$m/build"
  ctest --test-dir "cpp/$m/build" --output-on-failure
done

ldd cpp/fg-media/build/fg-media | rg 'libav|libsw'
```

## 5. 验收

- 4 路模拟 RTSP 可被发现并建立预览票据。
- HLS 播放列表和分片可读取，视频和音频均需检查。
- MP4 可由 ffprobe 识别，SHA-256 与元数据一致。
- Range、HEAD、取消、断流和慢客户端有测试。
- 不读取数据库，不接收任意路径，不链接 Python 运行时。
