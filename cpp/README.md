# C++ Modules

首版只有 4 个独立 C++ 模块：

| 模块 | 职责 | Unix Domain Socket |
| --- | --- | --- |
| `fg-device` | GB/T 28181、ONVIF、RTSP 控制、事件、媒体票据 | `${FG_IPC_DIR:-$XDG_RUNTIME_DIR/factoryguard}/factoryguard-device.sock` |
| `fg-media` | RTSP/RTP、libav、录像、HLS、MP4 证据 | `${FG_IPC_DIR:-$XDG_RUNTIME_DIR/factoryguard}/factoryguard-media.sock` |
| `fg-data` | 唯一 SQLite、权限、险情、审计、密钥存储 | `${FG_IPC_DIR:-$XDG_RUNTIME_DIR/factoryguard}/factoryguard-data.sock` |
| `fg-ops` | 主机指标、模块健康、阈值判断 | `${FG_IPC_DIR:-$XDG_RUNTIME_DIR/factoryguard}/factoryguard-ops.sock` |

每个模块必须拥有独立 CMake 工程、独立接口、独立测试和独立进程入口。不得建立共享编译接口库，不得互相直接调用。
