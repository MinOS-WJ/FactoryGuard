# FactoryGuard 智守 3.0 Ubuntu 部署设计

> 文档版本：V2.1
> 修订日期：2026-12-01
> 状态：纯 C++ 当前部署基线；未完成能力按 PARTIAL/TARGET 标记
> 关联：`ADR-001-pure-cpp-backend.md`、`contracts/ipc-v2-draft.md`

目标平台为 Ubuntu 26.04.1 LTS x64。Ubuntu 22.04/24.04 只是后续兼容目标，尚未独立回归。

## 1. 运行模型

### 1.1 产品运行时

```text
factoryguard-supervisor
  ├── fg-data
  ├── fg-ops
  ├── fg-device
  ├── fg-media
  ├── fg-egress
  └── fg-core  ← 唯一浏览器入口
```

Python 不是产品运行时，只用于模拟器、黑盒测试和开发验证。

### 1.2 职责拓扑

```text
factoryguard-supervisor
├── fg-core
├── fg-data
├── fg-device
├── fg-media
├── fg-ops
└── fg-egress
```

职责：

| 进程 | 职责 |
| --- | --- |
| `factoryguard-supervisor` | 启动顺序、进程组、信号、PID、日志、socket 回收、独立重启；不承载业务 |
| `fg-core` | 浏览器 HTTP/WebSocket、HLS/证据字节代理、会话、业务编排、Agent 快照 |
| `fg-data` | 唯一 SQLite、权限、险情、审计、证据索引、Agent 持久化、密钥密文 |
| `fg-device` | ONVIF、GB/T 28181、RTSP 控制、发现、媒体票据 |
| `fg-media` | RTSP/RTP、系统 libav、录像、HLS、MP4、媒体文件 |
| `fg-ops` | `/proc` 主机指标、模块健康、阈值判断 |
| `fg-egress` | LLM、Webhook、SMTP、短信、URL allow-list |

业务模块只与 `fg-core` 通过 UDS 星型通信。supervisor 只提供生命周期管理接口，不代理业务。模块之间不直接调用、不共享源码、不共享内存或编译接口库。

## 2. 本机 IPC

`<FG_RUN_DIR>` 解析顺序：

1. `$FG_RUN_DIR`。
2. `$XDG_RUNTIME_DIR/factoryguard`。
3. `/tmp/factoryguard-$UID`。

v2 socket：

```text
factoryguard-supervisor.sock  management only
factoryguard-core.sock        optional core-internal management/doctor
factoryguard-data.sock
factoryguard-device.sock
factoryguard-media.sock
factoryguard-ops.sock
factoryguard-egress.sock
```

要求：

- 运行目录权限 `0700`，socket 权限 `0600`。
- 服务端使用 `SO_PEERCRED` 校验对端 PID/UID/GID。
- 控制帧使用 `contracts/ipc-v2-draft.md` 冻结的 8 字节头。
- 媒体和证据使用 `BINARY_CHUNK`/`BINARY_END`，不得塞入 JSON 或 base64。
- 单体二进制流必须有背压、取消和超时。
- 生产部署建议使用专用系统账号和逐 socket ACL；同一 UID 不是强沙箱。

## 3. 启动与停止

### 3.1 启动顺序

1. supervisor 创建 `0700` 运行目录和实例锁。
2. 启动 `fg-data`，等待 `doctor.get` 为 `READY` 或 `DEGRADED`。
3. 启动 `fg-ops`、`fg-device`、`fg-media`、`fg-egress`，分别等待 ready。
4. 最后启动 `fg-core`，等待浏览器端口和所有依赖 doctor 完成。
5. supervisor 写 PID/状态文件；任一必备模块失败时整体启动失败并回收已启动进程。

所有子进程使用独立进程组。不得以 shell 字符串拼接启动命令，不得依赖 Windows Job Object、Named Pipe 或 PowerShell。

### 3.2 停止顺序

每个模块的停止顺序固定为：

1. 通过目标模块 UDS 调用 `shutdown`。
2. 在期限 A 内等待正常退出。
3. 向目标进程组发送 `SIGTERM`。
4. 在期限 B 内等待退出。
5. 向目标进程组发送 `SIGKILL`。
6. 等待并确认 PID 不再存在。
7. 删除 PID 文件和 socket。
8. 任一步失败返回非零，不打印虚假成功。

全局停止先停 `fg-core`，再停 `fg-egress`、`fg-media`、`fg-device`、`fg-ops`，最后停 `fg-data`。禁止使用 `pkill -f`、按进程名模糊匹配或未确认 PID 的产品停机手段。

### 3.3 重启

- 每个模块可独立重启。
- 重启必须确认旧 PID、进程组、socket 和监听端口已回收。
- 首版不提供热更新。
- 同一时间只运行一套 integration 环境，避免端口、数据库和媒体目录冲突。

## 4. 密钥、票据与数据库

- 只有 `fg-data` 打开 SQLite。
- `factoryguard.db` 保存业务数据；`agent_scheduler.db` 保存 Agent 调度和运行数据。
- Provider、Webhook、SMTP、短信密钥使用 AES-256-GCM。
- 主密钥文件默认 `data/.factoryguard.key`，权限必须为 `0600`。
- 媒体访问票据由 `fg-device` 使用本地密钥签发，由 `fg-media` 解密校验。
- 证据票据由 `fg-data` 签发，由 `fg-media` 解密校验。
- root 密码使用 PBKDF2-HMAC-SHA256；初始化密钥只保存 SHA-256 摘要。
- 只有 `fg-core` 能临时请求 `fg-egress` 使用秘密；日志和 IPC 事件不得回传明文秘密。

## 5. 主机指标

`fg-ops` 只读取 Linux 主机事实：

- `/proc/stat`：CPU。
- `/proc/meminfo`：内存。
- `statvfs`：磁盘。
- `/proc/self/fd`：句柄数。
- 模块 doctor 和进程状态。

`fg-ops` 不读取 SQLite、媒体文件或应用业务数据。非 root 的 ops 响应必须裁剪主机名、绝对路径、命令行和其他敏感字段。

## 6. Ubuntu 编译器与第三方依赖

当前验证环境：

| 组件 | 验证值 | 解析方式 |
| --- | --- | --- |
| GCC/G++ | 15.2.0 | Ubuntu `build-essential`，原生系统编译器 |
| CMake | 4.2.3 | Ubuntu 系统包 |
| Ninja | 1.13.2 | Ubuntu 系统包 |
| pkg-config | 2.5.1 | Ubuntu 系统包 |
| Qt | 6.10.2 Core/Network/HttpServer/WebSockets | `find_package(Qt6 REQUIRED COMPONENTS Core Network HttpServer WebSockets Test)`（按模块裁剪） |
| OpenSSL | 3.5.5 | `find_package(OpenSSL REQUIRED)` |
| FFmpeg/libav | 8.0.1；libavformat 62.3.100 等 | `pkg-config` imported target |
| SQLite | 3.54.1 amalgamation | 仓库内源码，只由 `fg-data` 编译 |

编译器说明：Windows 开发时代留下的 MinGW/MSVC、DLL、import library 和 Windows 路径全部不属于当前产品构建。所有 C++ 检查、构建和测试直接在当前 Ubuntu 工作区执行。

`fg-core` 的 HTTP/WebSocket 使用 Ubuntu 系统包 Qt HttpServer + Qt WebSockets。当前验证环境为 Qt 6.10.2，`fg-core-selftest` 覆盖协议夹具；真实 HLS/MP4 接入以短时全流程结果为准：

- `qt6-httpserver-dev` 当前 `6.10.2-4build1`。
- `qt6-websockets-dev` 当前 `6.10.2-1`。

安装：

```bash
sudo apt install -y qt6-httpserver-dev qt6-websockets-dev
```

fg-core 协议门禁：

- Qt CMake 包可发现。
- HTTP keep-alive 和 SPA fallback。
- HLS playlist/segment 流式响应。
- MP4 `HEAD`、Range、206、416。
- WebSocket 鉴权、心跳、撤销、慢客户端。
- 取消请求和慢客户端不阻塞事件循环。
- 记录实际版本、来源、许可证和通知要求。

协议门禁失败时先修改 ADR，不得静默改为 Python 或未记录的自研 HTTP 栈。

## 7. 统一构建命令

当前七个 C++ 工程统一使用 `cpp/<module>/build`：

```bash
cd /home/fgdev/workspace/FactoryGuard
for m in factoryguard-supervisor fg-core fg-data fg-ops fg-device fg-media fg-egress; do
  cmake -S "cpp/$m" -B "cpp/$m/build" -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build "cpp/$m/build"
  ctest --test-dir "cpp/$m/build" --output-on-failure
done
```

`fg-media` 必须直接链接系统 shared libav：

```cmake
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
  libavformat libavcodec libavutil libswscale libswresample)
```

运行检查：

```bash
pkg-config --modversion libavformat libavcodec libavutil libswscale libswresample
ldd cpp/fg-media/build/fg-media | rg 'libav(format|codec|util)|libsw(scale|resample)'
```

`--as-needed` 可能省略当前未引用符号的 libswscale；报告必须按实际 `ldd` 结果记录，不得声称未进入二进制的库已动态链接。

## 8. 测试目录

```text
testbuild-linux/
  bin/{factoryguard-supervisor,fg-core,fg-data,fg-ops,fg-device,fg-media,fg-egress}
  manifest/cpp-stack.json
  tools/mediamtx
  tools/mediamtx.yml
  web/dist/
  data/
  config/
  logs/
  start.sh
  stop.sh
  INITIAL-ROOT-KEY.txt
```

`bin/` 只能包含 `factoryguard-supervisor`、`fg-core`、`fg-data`、`fg-ops`、`fg-device`、`fg-media` 和 `fg-egress`，不得包含 Python 产品运行时。`testbuild-linux/`、数据库、日志、媒体、账号文件和构建产物不得提交。

## 9. 验收检查

1. 七个 C++ 工程均独立配置、构建通过，CTest 通过；夹具通过不等于产品主链完成。
2. Python ruff/mypy/pytest 只检查模拟器、黑盒测试和开发工具。
3. Vue 生产构建通过。
4. 纯 C++ 短时视频全流程：登录、4 路模拟 RTSP、HLS 视频、事件、险情、MP4、权限、WebSocket、Agent、正常停止回收。
5. 未覆盖项在报告中标注 `PARTIAL / TARGET / NOT RUN`。
6. HLS AAC 音频、慢客户端背压、异常退出和重复恢复仍需单独验证；本轮只有短时视频主链和正常停止回收证据。
7. 本轮不执行两小时稳定性压测、真实摄像头兼容矩阵、正式安装包和 systemd 服务化。
8. 测试账号和初始化密钥只在运行时生成；不得写入文档、日志或提交。

兼容性边界：

- Ubuntu 26.04.1 x64 是当前唯一实机验证基线。
- Ubuntu 22.04/24.04 未独立回归。
- 真实 ONVIF/GB28181/RTSP 摄像头兼容性未完成。
- 当前 HLS AAC 音频尚未验证；短时停止回收有通过记录，但异常退出和重复运行仍需保留为 P1 风险，不能写成全面通过。
