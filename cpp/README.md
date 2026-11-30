# C++ Modules

## v1 当前实现

当前可构建的 v1 模块：

| 模块 | 职责 | Unix Domain Socket |
| --- | --- | --- |
| `fg-device` | GB/T 28181、ONVIF、RTSP 控制、事件、媒体票据 | `<RUN_DIR>/factoryguard-device.sock` |
| `fg-media` | RTSP/RTP、libav、录像、HLS、MP4 证据 | `<RUN_DIR>/factoryguard-media.sock` |
| `fg-data` | 唯一 SQLite、权限、险情、审计、密钥存储 | `<RUN_DIR>/factoryguard-data.sock` |
| `fg-ops` | `/proc` 主机指标、模块健康、阈值判断 | `<RUN_DIR>/factoryguard-ops.sock` |

v1 由 Python Gateway/Agent 编排。Agent 新流程已使用固定快照、固定报告和规则降级；旧 tool/context 方法在新流程中禁用。v1 仍是迁移期事实，不是 v2 纯 C++ 进程树。

## v2 目标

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
- v2 契约见 `contracts/ipc-v2-draft.md`；在实现和 E2E 验收前保持 `TARGET / NOT IMPLEMENTED`。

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
