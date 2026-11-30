# FactoryGuard 智守 3.0 四日开发任务书｜C++ B（fg-device / fg-media）

> 文档版本：V1.3
> 编写日期：2026-11-28
> 修订日期：2026-11-30
> 执行周期：2026-11-28 至 2026-12-01（D1～D4）
> 工作目录：`/home/fgdev/workspace/FactoryGuard`
> 上游依据：`FactoryGuard_智守3.0开发目标与实施计划.md` V3.7、`FactoryGuard_智守3.0_数据流与业务设计.md` V2.6
> 角色定位：C++ 设备和媒体小头，负责协议接入、libav、录像、HLS、MP4 证据和外部模拟器
> 平台基线：Ubuntu 26.04.1 x64；不使用 Windows 工具链、FFmpeg ZIP 或 DLL。

> 执行状态说明：本清单保留四日开发目标，不表示其中的两小时稳定性测试已在本轮重新执行。当前 Linux-only 清理轮次只执行可重复的构建、静态检查和最小测试。

## 1. 四天结果定义

你负责把“模拟设备产生的事件和视频”变成 Python 可编排的事实和可播放媒体。

```text
fg-device：设备发现、媒体票据、事件、控制信令
fg-media：RTSP/RTP 接收、libav 解码、录像、HLS、MP4 证据
simulators：外部 Python 模拟设备、媒体源、事件和控制信令
```

D2 18:00 前 1 路 RTSP 模拟源必须通过 `fg-media` 转成 HLS 并在浏览器播放。
D4 12:00 前必须支持 4 路模拟源、1 次事件切片和 2 小时稳定性测试。

## 2. 优先级和冻结范围

### P0 必须完成

- `fg-device`、`fg-media` 两个独立 CMake 子项目，各自有独立 Unix Domain Socket、公开接口、测试和 `doctor`。
- `fg-device` 生成短期 `media_stream_ticket`，不把 RTSP 地址或设备凭据交给 Python。
- `fg-media` 直接链接 FFmpeg `libav*`，不得用 FFmpeg CLI 作为主业务路径。
- RTSP 模拟源接入、HLS 预览、录像分段、MP4 证据切片、SHA-256 校验。
- 外部 Python 模拟器覆盖最小 RTSP 流、事件和控制信令。
- 每个模块可独立启动、停止、重启；模块崩溃不拖死其他模块。
- 2 小时测试期间 4 路模拟源稳定接入。

### P1 应该完成

- GB/T 28181 注册、心跳、目录、告警、媒体点播、控制最小闭环。
- ONVIF 发现、能力、媒体配置、事件订阅和控制最小闭环。
- 录像时间轴、补录、证据部分缺失标记。
- 协议端口的绑定、端口范围和防火墙说明。

### P2 主动延期

- 真实摄像头完整兼容认证。
- GB/T 28181 上下级平台级联。
- ONVIF 全厂商扩展字段和复杂 PTZ。
- 真实 NAS 性能调优。
- 正式发布版编解码策略调优。

## 3. 开发环境要求

### 3.1 Ubuntu 原生 C++ 工具链

```text
系统：Ubuntu 26.04.1 x64
GCC/G++：15.2
CMake：4.2.3
Ninja：1.13.2
pkg-config：2.5.1
Qt：6.10.2（Ubuntu 系统包）
OpenSSL：3.5.5（Ubuntu 系统包）
标准：C++20
```

建议使用 Qt Core/Network 做 JSON、Unix Domain Socket、TCP/UDP/HTTP 开发，但不与其他 C++ 模块共享接口库。

注意：C++ B 只处理摄像头设备面和媒体网络的低层 IO；LLM、Webhook、SMTP、短信和浏览器业务网络全部由 Python 承载。

```bash
sudo apt install -y build-essential cmake ninja-build pkg-config \
  qt6-base-dev libssl-dev \
  libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libswresample-dev \
  ffmpeg
```

### 3.2 Ubuntu 系统 libav 与 FFmpeg CLI

```text
验证版本：FFmpeg 7:8.0.1-3ubuntu2
开发包：libavformat-dev、libavcodec-dev、libavutil-dev、libswscale-dev、libswresample-dev
系统库：libavformat 62.3.100、libavcodec 62.11.100、libavutil 60.8.100、libswscale 9.1.100、libswresample 6.1.100
```

`fg-media` 直接链接：`libavformat`、`libavcodec`、`libavutil`、`libswscale`、`libswresample`。

五个模块均通过 `pkg-config` 声明。当前二进制若未直接调用 swscale 符号，Linux 链接器的 `--as-needed` 可能省略 `libswscale.so`；这不代表开发包未解析，审核时以 `pkg-config` 和 `ldd` 两类证据分开记录。
CMake 使用 `find_package(PkgConfig REQUIRED)` 和以下声明从 Ubuntu 系统目录解析共享库：

```cmake
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
  libavformat libavcodec libavutil libswscale libswresample)
```

- 不使用 `FFMPEG_ROOT`、Windows FFmpeg ZIP、DLL 或 import library。
- 不创建 `cpp/fg-media/ffmpeg/` 私有依赖目录。
- `/usr/bin/ffmpeg` 只允许用于测试素材生成、模拟器和人工排障，不是业务媒体路径。

### 3.3 外部模拟器环境

- Python 使用仓库 Linux 虚拟环境 `/home/fgdev/workspace/FactoryGuard/.venv/bin/python`（当前为 Python 3.14.4）。
- 模拟器使用标准库优先；需要 RTSP 服务器时允许使用 MediaMTX 作为外部测试工具，但核心功能验收必须由外部 Python 脚本启动和控制。
- 需要生成测试视频时使用固定 FFmpeg CLI：

```bash
/usr/bin/ffmpeg -version
/usr/bin/ffprobe -version
```

- 测试端口建议：RTSP 8554、GB28181 5060/5061、媒体接收 20000-20100、ONVIF HTTP 8080。
- 以上端口只用于开发模拟器；正式部署由运维配置。

### 3.4 目录所有权

| 目录 | 归属 | 约束 |
| --- | --- | --- |
| `cpp/fg-device/` | C++ B | 独立 CMake、独立 pipe、协议端口 |
| `cpp/fg-media/` | C++ B | 独立 CMake、独立 pipe、FFmpeg 目录 |
| `simulators/` | C++ B | 外部 Python 协议模拟器，不编入 C++ 模块 |
| `cpp/fg-data/`、`cpp/fg-ops/` | C++ A | 不进入其源码目录 |
| `python/`、`contracts/` | 队长 | 按冻结契约调用 |
| `web/` | 前端成员 | 只接收 Python 转发媒体 |

## 4. 固定接口基线

### 4.1 Unix Domain Socket

IPC 目录 `<IPC_DIR>` 按顺序解析：`$FG_IPC_DIR`；未设置时 `$XDG_RUNTIME_DIR/factoryguard`；若 `XDG_RUNTIME_DIR` 也未设置则为 `/tmp/factoryguard-$UID`。

- `fg-device`：`<IPC_DIR>/factoryguard-device.sock`
- `fg-media`：`<IPC_DIR>/factoryguard-media.sock`
- 4 字节 little-endian 长度 + UTF-8 JSON 控制帧。
- 媒体/HLS 使用独立会话 ID 和二进制分片帧。

### 4.2 每个模块必须实现

- `ping`
- `version.get`
- `doctor.get`
- `shutdown`

`doctor.get` 至少返回模块名、版本、PID、状态、启动时间、检查项、依赖、最近错误和能力列表。
媒体模块额外返回：活动会话数、重连次数、磁盘可写状态、FFmpeg 加载版本、最近解码错误。

### 4.3 `fg-device` 最小命令

| 命令 | 说明 |
| --- | --- |
| `device.media_ticket` | 生成短期加密 `media_stream_ticket` |
| `device.control` | 模拟设备控制信令 |
| `event.candidate` | 输出标准化事件候选 |
| `event.ingest_external` | 接收 Python 转发的通用事件 |
| `agent.tool_schema` / `agent.tool_query` | 提供 `device.health` 只读工具 |
| `agent.context.install` / `agent.context.revoke` | 安装或撤销本模块 Agent Tool 上下文令牌 |

### 4.4 `fg-media` 最小命令

| 命令 | 说明 |
| --- | --- |
| `media.hls_open` | 用 `media_stream_ticket` 打开预览 |
| `media.hls_segment` | 返回 m3u8 或二进制分片 |
| `media.clip_enqueue` | 执行 MP4 证据切片 |
| `media.evidence_open` | 用 `evidence_ticket` 返回 MP4 流 |
| `media.status` | 返回当前频道、录像、HLS 和错误摘要 |
| `agent.tool_schema` / `agent.tool_query` | 提供 `recording.health` 只读工具 |
| `agent.context.install` / `agent.context.revoke` | 安装或撤销本模块 Agent Tool 上下文令牌 |

`fg-media` 不访问 SQLite，不直接调用 `fg-data`。录像索引和证据元数据通过 Python 回传 `fg-data`。

## 5. 媒体票据边界

- `media_stream_ticket` 由 `fg-device` 生成，Python 只转发。
- `evidence_ticket` 由 `fg-data` 生成，Python 只转发。
- `fg-media` 是唯一解密和读取媒体资源的模块。
- 票据包含：模块、频道/证据 ID、允许动作、会话 ID、过期时间、一次性 nonce。
- 票据默认有效期不超过 5 分钟；会话结束或错误后立即失效。
- 不允许把 RTSP 账号密码、绝对文件路径、SQLite 路径写入日志或返回浏览器。

## 6. 四日工作清单

### D1：FFmpeg 冒烟、两个模块骨架和本地文件链路

目标：先把 `fg-media` 用本地 MP4 跑通，再接触 RTSP，降低 FFmpeg 链接风险。

- [ ] 安装 Ubuntu libav 开发包，使用 `pkg-config --modversion` 验证五个系统库可被解析。
- [ ] 编写最小 C++ 程序直接调用 `avformat_open_input`、`avformat_find_stream_info` 等测试，证明 libav 链接成功。
- [ ] 建立 `cpp/fg-device/`、`cpp/fg-media/` 独立 CMake 工程。
- [ ] 两模块实现 Unix Domain Socket、JSON 帧、`ping/version.get/doctor.get/shutdown`。
- [ ] `fg-media` 支持从本地 MP4 生成 2 秒 HLS 分片，输出 m3u8 和分片。
- [ ] 建立 `simulators/rtsp_source.py`、`simulators/gb28181_sim.py`、`simulators/onvif_sim.py`、`simulators/event_control_sim.py` 骨架。
- [ ] 生成 10～30 秒测试视频和 4 路测试素材。
- [ ] 18:00 前 `fg-media` 独立启动并返回 READY doctor。

D1 验收：

- `fg-media` 直接链接 libav 成功，不依赖 FFmpeg CLI。
- 本地 MP4 可生成可播放 HLS。
- `fg-device` 和 `fg-media` 均可独立 CMake 配置、编译、启动、退出。

### D2：RTSP 到 HLS 第一闭环

目标：1 路外部模拟 RTSP 源通过 C++ 进入浏览器播放。

- [ ] `fg-device` 生成短期 `media_stream_ticket`，和 C++ A/队长对齐字段。
- [ ] `fg-media` 实现 `media.hls_open`，从 RTSP 拉流并生成 HLS。
- [ ] 实现 HLS 首片可用时间和端到端延迟测量。
- [ ] 实现断流检测、重连、会话关闭和错误回传。
- [ ] Python 通过 Unix Domain Socket 获取播放列表/分片字节，浏览器可播放。
- [ ] 录制基础：RTSP 输入持续写入录像分段，完成 60 秒分段冒烟。
- [ ] 12:00 前完成本地文件 HLS 测试，18:00 前完成模拟 RTSP HLS 测试。

D2 验收：

- 1 路模拟 RTSP 源可预览，延迟目标 ≤ 15 秒。
- Python 不接触 RTSP 地址、设备凭据或媒体文件路径。
- 断流后能自动重连，重连不导致 Python 业务进程崩溃。

### D3：证据切片和协议模拟

目标：模拟事件后 60 秒内生成可下载 MP4，并补齐最小协议测试。

- [ ] 实现录制分段索引元数据的回传：`fg-media` 写文件，Python 调 `fg-data` 写索引。
- [ ] 实现 `media.clip_enqueue`：前置 15 秒、后置 30 秒，输出 MP4。
- [ ] 实现 SHA-256、时长、文件大小和覆盖比例校验。
- [ ] 实现 `media.evidence_open(evidence_ticket)` 流式返回 MP4。
- [ ] `fg-device` 实现 `device.health`，`fg-media` 实现 `recording.health`；两模块都实现上下文令牌安装/撤销。
- [ ] 扩展 `simulators/rtsp_source.py` 支持 4 路并发。
- [ ] GB/T 28181 模拟器覆盖注册、心跳、目录、告警、媒体点播和控制信令最小路径。
- [ ] ONVIF 模拟器覆盖发现、能力、媒体配置、事件订阅和控制最小路径。
- [ ] 提供一键启动 4 路模拟源和协议信令的脚本。
- [ ] 完成 1 次事件触发证据切片并生成可下载文件。

D3 验收：

- 默认后置窗口下事件后 60 秒内可下载 MP4。
- 模拟器能注入事件并对频道执行控制信令。
- 切片失败不阻断险情状态流转。
- 同一幂等键重复提交不生成重复主证据。

### D4：四路稳定性和发布前加固

目标：4 路模拟源连续 2 小时，形成可演示媒体链路。

- [ ] 4 路 RTSP 同时接入，至少 1 路录像、1 路 HLS、1 次事件切片。
- [ ] 2 小时运行期间记录 CPU、内存、句柄、FFmpeg 错误、重连次数和磁盘写入。
- [ ] 修复媒体会话泄漏、错误句柄、线程退出和端口占用。
- [ ] 校验 `fg-device`/`fg-media` 的协议端口只绑定测试网卡，其余模块无监听端口。
- [ ] 模块独立重启后，正在运行的 HLS/录像会话能清理，新的会话可建立。
- [ ] 生成 `pkg-config`/`ldd` 系统 libav 依赖清单、许可证说明和模拟器启动说明。
- [ ] 12:00 功能冻结，14:00-16:00 执行 2 小时稳定性测试。

D4 通过条件：

- 4 路模拟源连续运行 2 小时无不可恢复错误。
- 至少 1 次事件切片成功并可播放。
- HLS 预览延迟 ≤ 15 秒。
- 进程退出后不残留媒体端口和媒体会话。

## 7. 与其他角色的交付接口

| 对方 | 你提供 | 最晚时间 | 备注 |
| --- | --- | --- | --- |
| 队长 | `fg-device/media` 启动参数、doctor、`media_stream_ticket` | D1 18:00 | 可先用本地 MP4 |
| 队长 | `media.hls_open`、分片字节接口 | D2 12:00 | Python 只代理字节 |
| C++ A | `evidence_ticket` 格式、分段回传字段 | D3 12:00 | 双方独立实现，不共享源码 |
| 前端 | m3u8/分片代理和 MP4 下载路径 | D2 18:00 | 前端只访问 Python |
| 全队 | 4 路模拟源一键启动脚本 | D3 18:00 | 测试专用，不进入产品运行路径 |

## 8. 交付物

- `cpp/fg-device/` 源码、CMake、公开接口、测试。
- `cpp/fg-media/` 源码、CMake、公开接口、测试。
- Ubuntu 系统 libav 依赖清单、版本、来源和许可证说明。
- `simulators/` 外部 Python 协议和媒体模拟器。
- HLS、录像、证据切片的测试样例。
- 4 路模拟源启动和两小时稳定性测试记录。

## 9. 个人验收命令

```bash
# FFmpeg 版本
/usr/bin/ffmpeg -version

# 生成测试素材（仅测试路径）
/usr/bin/ffmpeg -y -f lavfi -i testsrc=size=1280x720:rate=25 \
  -f lavfi -i sine=frequency=1000 -t 30 -c:v libx264 -pix_fmt yuv420p \
  -c:a aac simulators/media/sample.mp4

# 独立编译
cmake -S cpp/fg-device -B cpp/fg-device/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build cpp/fg-device/build
ctest --test-dir cpp/fg-device/build --output-on-failure

cmake -S cpp/fg-media -B cpp/fg-media/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build cpp/fg-media/build
ctest --test-dir cpp/fg-media/build --output-on-failure

# 验证最终二进制使用 Ubuntu shared libav
ldd cpp/fg-media/build/fg-media | rg 'libav(format|codec|util)|libsw(scale|resample)'
```

## 10. 四天纪律

- 不在 D2 引入未验证的 FFmpeg CLI 主链路。
- 不把 RTSP 地址、设备密码和文件路径交给 Python/浏览器。
- 不让 `fg-media` 打开 SQLite 或调用 `fg-data`。
- 协议模拟器只作为测试工具，不编入 C++ 产品模块。
- 4 天目标优先 RTSP + HLS + 录像 + 证据；GB/T 28181/ONVIF 只保证最小可演示闭环，完整兼容矩阵作为后续任务。
