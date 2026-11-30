# C++ Modules

## 当前迁移实现

当前已建立七个独立 C++ 工程：

| 模块 | 职责 | Unix Domain Socket |
| --- | --- | --- |
| `factoryguard-supervisor` | 生命周期、进程组、PID、日志和 socket 回收 | `<RUN_DIR>/factoryguard-supervisor.sock` |
| `fg-core` | 浏览器 HTTP/WS、业务编排、HLS/证据代理、固定快照 Agent | 浏览器 TCP；下游使用 UDS 客户端 |
| `fg-data` | 唯一 SQLite、权限、险情、审计、密钥密文 | `<RUN_DIR>/factoryguard-data.sock` |
| `fg-device` | GB/T 28181、ONVIF、RTSP 控制、事件、媒体票据 | `<RUN_DIR>/factoryguard-device.sock` |
| `fg-media` | RTSP/RTP、系统 libav、录像、HLS、MP4 证据 | `<RUN_DIR>/factoryguard-media.sock` |
| `fg-ops` | Linux `/proc` 主机指标、模块健康、阈值判断 | `<RUN_DIR>/factoryguard-ops.sock` |
| `fg-egress` | LLM、Webhook、SMTP、短信 allow-list 出站 | `<RUN_DIR>/factoryguard-egress.sock` |

目标产品进程树为：

```text
factoryguard-supervisor
├── fg-core
├── fg-data
├── fg-device
├── fg-media
├── fg-ops
└── fg-egress
```

- supervisor 只管理生命周期，不承载业务。
- `fg-core` 是唯一浏览器入口和业务编排节点。
- 业务模块只与 `fg-core` 通过星型 UDS 通信。
- 模块之间不直接调用、不共享源码、不共享内存、不共享编译接口库。
- 每个模块独立 CMake、独立进程、独立 UDS、独立 `doctor`、独立 CTest 和独立重启。
- 业务模块当前仍使用 v1 兼容的 4 字节长度前缀，supervisor/fg-egress 管理面使用 typed v2 帧；不得把混合迁移期协议写成“统一 v2 已完成”。
- 用户写入、运维/系统聚合、固定快照 Agent、正式七模块生命周期和短时全流程仍按状态文档逐项收口。
- 迁移状态以 `docs/architecture/FactoryGuard_智守3.0_纯C++实现状态.md` 为单一事实来源。

## 构建

```bash
cd /home/fgdev/workspace/FactoryGuard
for m in factoryguard-supervisor fg-core fg-data fg-ops fg-device fg-media fg-egress; do
  cmake -S "cpp/$m" -B "cpp/$m/build" -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build "cpp/$m/build"
  ctest --test-dir "cpp/$m/build" --output-on-failure
done
```

构建只使用 Ubuntu 原生 GCC/G++、系统 Qt/OpenSSL/libav 和仓库内 SQLite amalgamation；不提交 Windows DLL、import library、构建目录或第三方二进制压缩包。
