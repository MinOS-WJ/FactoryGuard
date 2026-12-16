# C++ Modules

## 当前迁移实现

当前已建立八个独立 C++ 工程（supervisor + 七个直接子模块）：

| 模块 | 职责 | Unix Domain Socket |
| --- | --- | --- |
| `factoryguard-supervisor` | 生命周期、进程组、PID、日志和 socket 回收 | `<RUN_DIR>/factoryguard-supervisor.sock` |
| `fg-core` | 浏览器 HTTP/WS、业务编排、HLS/证据代理、Ingress 编排 | 浏览器 TCP；下游使用 UDS 客户端 |
| `fg-data` | 唯一 SQLite、权限、险情、审计、密钥密文 | `<RUN_DIR>/factoryguard-data.sock` |
| `fg-discovery` | 数据源发现（摄像头、传感器等统一候选）、ONVIF/RTSP 控制、事件候选、媒体票据 | `<RUN_DIR>/factoryguard-discovery.sock` |
| `fg-media` | RTSP/RTP、系统 libav、录像、HLS、MP4 证据 | `<RUN_DIR>/factoryguard-media.sock` |
| `fg-ops` | Linux `/proc` 主机指标、模块健康、阈值判断 | `<RUN_DIR>/factoryguard-ops.sock` |
| `fg-egress` | LLM、Webhook、SMTP、短信 allow-list 出站；LLM Secret 由 fg-data 单次租约获取 | `<RUN_DIR>/factoryguard-egress.sock` |
| `fg-agent` | 独立固定快照 Agent、报告、固定意图问询与 LOOKUP/validator 编排 | `<RUN_DIR>/factoryguard-agent.sock` |

目标产品进程树为：

```text
factoryguard-supervisor
├── fg-core
├── fg-data
├── fg-discovery
├── fg-media
├── fg-ops
├── fg-egress
└── fg-agent
```

- supervisor 只管理生命周期，不承载业务。
- `fg-core` 是唯一浏览器入口和业务编排节点。
- `fg-core` 是唯一浏览器和外部 HTTP 入口；外部机器 Ingress 仍只经 `fg-core`。内部采用白名单受控调用：`fg-agent` 仅可调用 `fg-data`、`fg-discovery`、`fg-media`、`fg-ops` 与 `fg-egress` 的明确方法；`fg-egress` 仅可向 `fg-data` 申请单次 Provider Secret 租约。
- 模块之间不共享源码、不共享内存、不共享编译接口库；所有跨进程调用必须经过权限校验的 UDS 与 allowed peer/method 白名单。
- 每个模块独立 CMake、独立进程、独立 UDS、独立 `doctor`、独立 CTest 和独立重启。
- 八个产品进程统一使用 8 字节 typed v2 控制帧；v1 的 4 字节长度前缀只保留在显式兼容测试和历史契约中，不是产品默认协议。
- 用户写入、运维/系统聚合、固定快照 Agent、邮件后端组件链、Provider/SMTP/短信传输夹具、合成源 HLS AAC 首分片、supervisor 正常回收、子模块连续两次 SIGKILL 后独立重启和备份目标失败语义已通过 CTest 或短时黑盒流程；真实设备音频矩阵、慢客户端、整机磁盘满/WAL 写满、模块服务端半关闭、二进制传输中断恢复、supervisor 自身故障和长期稳定性仍按状态文档保留为未验证；fg-core IpcClient 的响应帧中途断开已有可重试错误 CTest。
- 3.1 Phase 1 迁移、Source/Ingress 与 8 进程状态以 `docs/architecture/FactoryGuard_智守3.1_Phase1实现与验证.md` 和 3.1 契约状态为准；3.0 历史状态保留在 `docs/architecture/FactoryGuard_智守3.0_纯C++实现状态.md`。

## 构建

```bash
cd /home/fgdev/workspace/FactoryGuard
for m in factoryguard-supervisor fg-core fg-data fg-ops fg-discovery fg-media fg-egress fg-agent; do
  cmake -S "cpp/$m" -B "cpp/$m/build" -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build "cpp/$m/build"
  ctest --test-dir "cpp/$m/build" --output-on-failure
done
```

构建只使用 Ubuntu 原生 GCC/G++、系统 Qt/OpenSSL/libav 和仓库内 SQLite amalgamation；不提交 Windows DLL、import library、构建目录或第三方二进制压缩包。

短时全流程入口：

```bash
cd /home/fgdev/workspace/FactoryGuard
test/runtime/python-venv/bin/python test/simulators/full_flow_smoke.py
```

该命令要求八个工程已构建、`web/dist` 已生成，并准备 Linux MediaMTX 与系统 FFmpeg 测试工具；两者不属于产品运行时。
