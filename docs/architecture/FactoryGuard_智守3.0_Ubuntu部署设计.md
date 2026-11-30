# FactoryGuard 智守 3.0 Ubuntu 部署设计

目标平台：Ubuntu 22.04/24.04/26.04 x64。Ubuntu 26.04.1 LTS 为当前实机验收基线。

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

端点目录：

```text
${FG_IPC_DIR:-$XDG_RUNTIME_DIR/factoryguard}
```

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

## 6. 构建依赖

```bash
sudo apt install -y \
  build-essential cmake ninja-build pkg-config qt6-base-dev \
  libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libswresample-dev \
  libssl-dev python3-venv python3-pip python3-dev \
  nodejs npm curl git ffmpeg xvfb patchelf binutils
```

## 7. 测试目录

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

## 8. 验收检查

1. 四个 C++ 模块独立编译，CTest 全部通过。
2. Python ruff、mypy、pytest 通过。
3. Vue 生产构建通过。
4. root 初始化密钥流程、登录和 `/api/me` 通过。
5. 4 路 RTSP、HLS、事件、险情、MP4 证据完整通过。
6. Agent 报告、运维指标和逐用户权限通过。
7. SSH 断开后后台服务仍可运行，停止脚本可以回收全部进程和 socket。
