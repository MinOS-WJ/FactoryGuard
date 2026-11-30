# FactoryGuard 智守 3.0 Ubuntu 部署设计

> 文档版本：V1.1
> 修订日期：2026-11-30
> 修订说明：补充 Ubuntu 原生编译器、系统依赖发现、四模块统一构建和兼容性边界。

首版目标平台：Ubuntu 26.04.1 LTS x64（当前唯一实机验收基线）。Ubuntu 22.04/24.04 仅作为后续兼容目标，尚未独立回归。

## 1. 运行模型

```text
factoryguard --launcher
  -> factoryguard --service
       -> fg-data
       -> fg-ops
       -> fg-device
       -> fg-media
       -> factoryguard --agent
  -> factoryguard --simulator
```

- Python 承载全部应用层网络：HTTP、WebSocket、HLS 代理、LLM、Webhook、SMTP 和短信。
- 四个 C++ 模块各自独立编译、独立进程、独立 doctor、独立重启。
- Python 与 C++ 之间只有一个本机 Unix Domain Socket 通道，不使用 TCP/UDP 控制端口。
- 产品媒体路径由 `fg-media` 直接链接系统 libav；FFmpeg CLI 只用于外部测试推流。

## 2. 本机 IPC

端点目录 `<IPC_DIR>` 按以下顺序解析：

1. `$FG_IPC_DIR`（显式覆盖）。
2. 未设置时使用 `$XDG_RUNTIME_DIR/factoryguard`。
3. `XDG_RUNTIME_DIR` 也未设置时使用 `/tmp/factoryguard-$UID`。

默认端点：

```text
factoryguard-data.sock
factoryguard-ops.sock
factoryguard-device.sock
factoryguard-media.sock
factoryguard-agent.sock
```

要求：

- 运行目录权限为 `0700`。
- socket 文件权限为 `0600`。
- Python 和 C++ 均通过 Qt Local Socket/AF_UNIX 连接。
- 控制帧为 4 字节小端长度 + UTF-8 JSON；媒体二进制使用独立帧。

## 3. 进程管理

- Python 启动每个子进程时使用 `start_new_session=True`。
- 停止服务时先发送 `SIGTERM`，超时后向对应进程组发送 `SIGKILL`。
- Agent 和四个 C++ 模块不共享会话，不产生孤儿进程。
- launcher 的单实例保护使用 `/tmp/factoryguard-launcher-$UID.lock` 和 `flock`。
- 同一时间只运行一套 Linux integration 环境，避免端口、数据库和媒体目录冲突。

## 4. 密钥和数据库

- 只有 `fg-data` 打开 SQLite。
- Provider、Webhook、SMTP、短信密钥使用 AES-256-GCM。
- 主密钥文件默认位于 `data/.factoryguard.key`，权限必须为 `0600`。
- 媒体访问票据由 `fg-device` 使用本地主密钥签发，由 `fg-media` 解密校验。
- root 密码使用 PBKDF2-HMAC-SHA256 保存；初始化密钥只保存 SHA-256 摘要。

## 5. 主机指标

`fg-ops` 从 Linux 主机读取：

- `/proc/stat`：CPU
- `/proc/meminfo`：内存
- `statvfs`：磁盘
- `/proc/self/fd`：句柄数

## 6. 原生工具链与依赖发现

当前验证组合：

| 组件 | Ubuntu 26.04.1 验证值 | 解析方式 |
| --- | --- | --- |
| GCC/G++ | 15.2 | Ubuntu `build-essential`，不交叉编译 |
| CMake | 4.2.3 | Ubuntu 系统包 |
| Ninja | 1.13.2 | Ubuntu 系统包 |
| pkg-config | 2.5.1 | Ubuntu 系统包 |
| Qt | 6.10.2 | `find_package(Qt6 REQUIRED COMPONENTS ...)` |
| OpenSSL | 3.5.5 | `find_package(OpenSSL REQUIRED)` |
| FFmpeg/libav | 8.0.1；libavformat 62.3.100 等 | `pkg-config` + imported target |

约束：

- 四个 C++ 模块均由 Ubuntu 原生 GCC/G++ 编译，不使用 MinGW、Windows 交叉编译器、Windows DLL 或 import library。
- Qt、OpenSSL、libav 均来自同一 Ubuntu 系统的开发包，不提交私有二进制依赖目录。
- `fg-media` 直接链接 Ubuntu shared libav，不使用 FFmpeg CLI 作为产品媒体主路径。
- `/usr/bin/ffmpeg` 仅用于模拟器、测试素材和人工排障。
- SQLite 使用仓库内固定 amalgamation，只有 `fg-data` 编译并打开它。

```bash
sudo apt install -y \
  build-essential cmake ninja-build pkg-config qt6-base-dev \
  libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libswresample-dev \
  libssl-dev python3-venv python3-pip python3-dev \
  nodejs npm curl git ffmpeg xvfb patchelf binutils
```

## 7. 统一构建命令

```bash
cd /home/fgdev/workspace/FactoryGuard
for m in fg-data fg-ops fg-device fg-media; do
  cmake -S "cpp/$m" -B "cpp/$m/build" -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build "cpp/$m/build"
  ctest --test-dir "cpp/$m/build" --output-on-failure
done
```

`fg-media` 的 libav 声明必须保持为：

```cmake
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
  libavformat libavcodec libavutil libswscale libswresample)
```

运行时可用以下命令确认二进制没有链接私有 FFmpeg 目录：

```bash
pkg-config --modversion libavformat libavcodec libavutil libswscale libswresample
ldd cpp/fg-media/build/fg-media | rg 'libav(format|codec|util)|libsw(scale|resample)'
```

说明：`pkg-config` 已解析五个 libav 模块；当前二进制 `ldd` 未出现 `libswscale`，是因为当前代码未直接引用其符号，Ubuntu 链接器默认 `--as-needed` 将其省略。后续代码实际使用 swscale 后应重新确认 `ldd` 结果。

## 8. 测试目录

```text
testbuild-linux/
  factoryguard
  bin/{fg-data,fg-ops,fg-device,fg-media}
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

`start.sh` 启动无界面服务和模拟推流；桌面环境可使用 `./factoryguard --launcher`。

## 9. 验收检查

以下项目必须在对应环境中实际执行后记录结果，不能只凭设计声明通过：

1. 四个 C++ 模块独立编译，4 个 CTest 全部通过。
2. Python ruff、mypy、pytest 通过。
3. Vue `npm ci` 与生产构建通过。
4. root 初始化密钥流程、登录和 `/api/me` 在目标测试包中通过。
5. 4 路 RTSP、HLS、事件、险情、MP4 证据在目标网络和模拟源下通过。
6. Agent 报告、运维指标和逐用户权限通过。
7. SSH 断开后后台服务仍可运行，停止脚本可以回收全部进程和 socket。

兼容性边界：

- Ubuntu 26.04.1 x64 是当前唯一完成本阶段实机验证的版本。
- Ubuntu 22.04/24.04 仅作为后续兼容目标，本阶段未独立回归。
- 真实摄像头兼容性未完成；当前设备协议结论只覆盖外部模拟器。
- 两小时稳定性测试、正式 Linux 安装包和 systemd 服务化未在本阶段执行。
