# FactoryGuard 智守 3.0 跨平台部署设计

版本：V1.0  
日期：2026-11-29  
目标平台：Windows 10/11 x64、Ubuntu 22.04/24.04 x64  
开发顺序：Windows 主链先稳定，Ubuntu 使用同一套应用协议完成构建与验收。

## 1. 不变边界

- Python 仍负责 HTTP/WebSocket、HLS 代理、LLM、Webhook、SMTP 和短信。
- C++ 仍只有 `fg-device`、`fg-media`、`fg-data`、`fg-ops` 四个独立进程。
- 只有 `fg-data` 打开 SQLite。
- C++ 模块之间不直接调用，不共享编译接口库。
- Python 与 C++ 不使用 TCP/UDP 承载控制 IPC。
- 浏览器只访问 Python。

## 2. 平台差异

| 能力 | Windows | Ubuntu Linux |
| --- | --- | --- |
| 本地 IPC | Qt `QLocalServer/QLocalSocket`，底层 Named Pipe | Qt `QLocalServer/QLocalSocket`，底层 Unix Domain Socket |
| IPC 地址 | `\\.\pipe\factoryguard-{module}` | `${FG_IPC_DIR:-$XDG_RUNTIME_DIR/factoryguard}/factoryguard-{module}.sock` |
| 单实例 | Named Pipe 监听失败即退出 | Unix socket 监听失败即退出 |
| 进程树回收 | Windows Job Object | POSIX 新会话 + `killpg` |
| 密钥保护 | Windows DPAPI | AES-256-GCM + 0600 主密钥文件 |
| 主机指标 | Windows APIs | `/proc/stat`、`/proc/meminfo`、`statvfs` |
| Python 分发 | PyInstaller onedir | PyInstaller onedir |
| 启动脚本 | `start.ps1` | `start.sh` |
| 部署目录 | `testbuild/` | `testbuild-linux/` |

## 3. IPC 设计

C++ 模块使用 Qt Local Socket API，避免在四个模块中维护两套 Win32/POSIX 网络代码。

- Windows 名称：`factoryguard-data` 等，Qt 映射到 Named Pipe。
- Linux 名称：运行目录下的显式 socket 路径。
- Linux 运行目录必须由启动器创建为 `0700`。
- 控制帧保持 4 字节小端长度 + UTF-8 JSON，最大 1 MiB。
- 媒体二进制帧保持“JSON 响应后追加 4 字节长度 + 原始字节”。

Python `PipeClient` 保持同一调用接口，仅传输实现按平台切换：

- Windows：Win32 Named Pipe。
- Linux：`AF_UNIX/SOCK_STREAM`。

## 4. 密钥与凭据

### Windows

- Provider、Webhook、SMTP、短信密钥和媒体票据使用 DPAPI。
- DPAPI 密文绑定当前 Windows 用户。

### Ubuntu

- `fg-data` 在 `${FG_SECRET_KEY_FILE:-<data>/.factoryguard.key}` 维护 32 字节主密钥。
- 密钥文件权限必须为 `0600`。
- Provider 等持久化密钥和媒体票据使用 AES-256-GCM。
- `fg-device` 与 `fg-media` 只读取 `FG_SECRET_KEY_FILE`，不打开 SQLite。
- 生产环境应通过 systemd credentials 或受控环境变量注入主密钥，演示包允许本地密钥文件。

## 5. 进程管理

- Windows 使用现有 Job Object，Python 退出时回收子进程。
- Linux 使用 `start_new_session=True`，退出时向各进程组发送 `SIGTERM`，超时后 `SIGKILL`。
- C++ 可执行文件在 Windows 带 `.exe`，Linux 不带扩展名。
- 日志目录、数据目录、媒体目录均使用 `pathlib.Path`。

## 6. 主机指标

`fg-ops` 使用平台实现：

- Windows：`GetSystemTimes`、`GlobalMemoryStatusEx`、`GetDiskFreeSpaceExW`、`GetProcessHandleCount`。
- Linux：`/proc/stat`、`/proc/meminfo`、`statvfs`、`/proc/self/fd`。
- 对外快照字段完全相同，前端不做平台分支。

## 7. 构建

### Windows

- Qt 6.8.3 MinGW
- CMake + Ninja
- FFmpeg shared
- PyInstaller
- Node.js 24

### Ubuntu

- Qt 6 Base/Network
- CMake + Ninja
- FFmpeg development packages
- OpenSSL development package
- Python 3.12+
- Node.js 22+

每个 C++ 模块仍独立配置、编译和运行 CTest。

## 8. 部署结构

```text
testbuild/             Windows
testbuild-linux/       Ubuntu
  factoryguard(.exe)   PyInstaller 主程序
  _internal/
  bin/fg-data/
  bin/fg-media/
  bin/fg-device/
  bin/fg-ops/
  web/dist/
  config/
  data/
  logs/
  start / stop 脚本
```

## 9. 实施阶段

1. 将 AGENTS 与 IPC 契约改为双平台本机 IPC。
2. Python IPC 客户端、Agent Pipe 和模块管理器跨平台化。
3. 四个 C++ 模块改用 Qt Local Socket，并保留 Windows 回归测试。
4. `fg-data` 密钥层增加 Linux AES-GCM 实现。
5. `fg-ops` 增加 Linux 指标实现。
6. 增加 Ubuntu CMake/PyInstaller/启动脚本。
7. 在 Ubuntu 22.04 和 24.04 各执行一次登录、发现、HLS、险情、证据、运维和 Agent 验收。

## 10. 验收门

- Windows 现有主链不回归。
- Ubuntu 不监听额外 TCP 控制端口。
- Linux socket 文件权限和运行目录权限正确。
- Ubuntu 上 Provider 密钥不以明文落盘。
- 两种平台 `/api/me`、设备发现、HLS、险情、证据、运维和 Agent 返回同一契约。
