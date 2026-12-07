# FactoryGuard 智守 3.0 Ubuntu 部署设计

> 文档版本：V3.4
> 修订日期：2026-12-05
> 文档职责：Ubuntu 26.04 工具链、预编译 tar.gz、systemd、备份卸载和部署边界
> 当前实现状态：见 [`FactoryGuard_智守3.0_纯C++实现状态.md`](FactoryGuard_智守3.0_纯C++实现状态.md)
> 架构决策：见 [`ADR-001-pure-cpp-backend.md`](ADR-001-pure-cpp-backend.md)

正式部署目标锁定为 **Ubuntu 26.04 LTS x86_64**，交付物为预编译 tar.gz；Ubuntu 24.04 LTS 仅作为最低源码兼容构建基线。Ubuntu 22.04 及更早版本、其他 Linux 发行版和非 x86_64 架构不在本阶段发布支持范围内。历史版本曾在 Debian 12、Fedora 43、Arch Linux、openSUSE Tumbleweed 和 AlmaLinux 10 的隔离环境完成七模块构建与 CTest，这些记录只作为历史兼容证据，不构成当前支持承诺。`.deb` 脚本只保留为内部迁移参考，不再作为正式交付方式。

## 1. 部署目标与边界

本轮部署目标：

- 在 Ubuntu 26.04.1 x86_64 上从源码独立构建七个 C++ 工程和 Vue。
- 将已编译二进制、Vue 生产构建、安装/卸载脚本和 systemd unit 组装为可安装 tar.gz。
- 目标机不安装编译器、Node 或 Python 产品运行时，也能执行预检、启动、访问健康状态并停止。
- 安装时支持配置监听地址、端口和浏览器 origin，并由 systemd 管理启停和开机自启。
- 卸载前把数据、日志和配置备份到调用安装的用户 home；备份成功后才清理安装内容。
- 包内不携带数据库、密钥、日志、媒体、证据、FFmpeg CLI 或 MediaMTX。
- 将部署成本作为可验证指标：记录解压到健康状态的耗时、动态依赖、包体积、空载/负载资源、模块重启时间和升级回滚人工步骤。

本轮不包含：

- 在 Ubuntu 26.04.x x86_64 之外验证运行库兼容性；当前预编译 tar.gz 不跨发行版便携。
- 自动升级、灰度回滚、HTTPS 证书自动签发和无人值守恢复。
- HTTPS 证书自动签发和反向代理配置。
- Qt、OpenSSL、libav 动态库捆绑或跨发行版 AppImage。
- 两小时稳定性、真实摄像头兼容性和异常故障注入验收。

## 2. 目标环境

| 项目 | 当前基线 |
| --- | --- |
| 操作系统 | Ubuntu 26.04 LTS x86_64（正式推荐） |
| 最低源码兼容 | Ubuntu 24.04 LTS x86_64（仅构建验证，不推荐部署） |
| 架构 | `x86_64` |
| C++ | C++20 |
| 编译器 | Ubuntu 原生 GCC/G++ 15.2 |
| CMake | 4.2.3 |
| Ninja | 1.13.2 |
| pkg-config | 2.5.1 |
| Qt | 6.10.2 Core/Network/HttpServer/WebSockets |
| OpenSSL | 3.5.5 |
| libav/FFmpeg | 系统 FFmpeg 8.0.1，经 `pkg-config` 链接 |
| SQLite | 3.54.1 amalgamation，仓库内固定，只由 `fg-data` 编译 |
| Node/npm | 项目 `test/runtime/node/` 中便携 Node.js 26.14.0 LTS/npm 11.21.3，仅构建 Vue，不进入部署包 |
| Python | 项目 `test/runtime/python/` 中便携 Python 3.14.10，仅用于模拟器和开发测试，不进入部署包 |

包内 ELF 是动态链接二进制，依赖目标机系统 Qt、OpenSSL 和 libav。`DEPENDENCIES.txt` 和 `runtime-packages.txt` 来自构建主机实际 `ldd` 与 `dpkg-query` 结果；不能用其他发行版或 Windows 动态库替代。

C++ + Linux 的目标是降低单位边缘节点的边际部署成本和运行不确定性，不等于“零依赖”或“开发成本更低”。在当前阶段，必须同时承认：目标机需要匹配 Ubuntu 26.04.x ABI 的 Qt、OpenSSL 和 libav；正式性能基准和长期运维数据仍需补齐。具体成本结构和验收门禁见 [`../defense/07_工业化工程能力与技术深度.md`](../defense/07_工业化工程能力与技术深度.md)。

## 3. 运行模型

```text
factoryguard-supervisor
├── fg-core
├── fg-data
├── fg-device
├── fg-media
├── fg-ops
└── fg-egress
```

| 进程 | 职责 |
| --- | --- |
| `factoryguard-supervisor` | 生命周期、进程组、信号、PID、日志、socket 回收；不承载业务 |
| `fg-core` | 浏览器 HTTP/WebSocket、HLS/证据字节代理、会话、业务编排、Agent 快照 |
| `fg-data` | 唯一 SQLite、权限、险情、审计、证据索引、Agent 持久化、秘密密文 |
| `fg-device` | ONVIF、GB/T 28181、RTSP 控制、发现、媒体票据 |
| `fg-media` | RTSP/RTP、系统 libav、录像、HLS、MP4、媒体文件 |
| `fg-ops` | Linux `/proc` 主机指标、模块健康、阈值判断 |
| `fg-egress` | LLM、Webhook、SMTP、短信、URL allow-list |

业务模块只与 `fg-core` 通过受权限保护的 Unix Domain Socket 通信。supervisor 只提供生命周期管理，不代理业务请求。模块之间不直接调用、不共享源码、不共享内存或编译接口库。

Python 只用于模拟器、黑盒测试和开发验证，不属于产品进程树、部署包或产品网络路径。

## 4. 本机 IPC 与权限

运行目录解析顺序：

1. 显式 `FG_RUN_DIR`。
2. `$XDG_RUNTIME_DIR/factoryguard`。
3. `/tmp/factoryguard-$UID`。

当前启动脚本为每次启动生成 runtime-only manifest，socket 位于 `FG_RUN_DIR`：

```text
factoryguard-supervisor.sock  management only
factoryguard-core.sock        core internal management/doctor
factoryguard-data.sock
factoryguard-device.sock
factoryguard-media.sock
factoryguard-ops.sock
factoryguard-egress.sock
```

要求：

- 运行目录权限 `0700`，socket 权限 `0600`。
- 服务端使用 `SO_PEERCRED` 读取对端 PID/UID/GID，并通过 `/proc/<pid>/exe` 校验 allow-list 来源。
- 业务模块 socket 只接受 `fg-core` 的业务调用和 supervisor 的固定生命周期方法；supervisor socket 只接受 supervisor 自身或 `fg-core` 的四个只读/固定管理方法。
- `fg-core` 不能调用 `supervisor.shutdown`、`start` 或 `stop`。
- 控制帧使用 `contracts/ipc-v2-draft.md` 冻结的 8 字节 typed v2 头。
- 媒体和证据使用 `BINARY_CHUNK` / `BINARY_END`，不得塞入 JSON 或 base64。
- 同一 UID 不是强沙箱；正式生产部署应为模块使用专用系统账号和逐 socket 文件权限/ACL。
- 浏览器不得连接任何 UDS。

详细身份和秘密规则见 [`FactoryGuard_智守3.0_可信模块身份与秘密边界.md`](FactoryGuard_智守3.0_可信模块身份与秘密边界.md)。

## 5. 源码构建

七个 C++ 工程统一输出到 `test/build/linux/<module>`：

本阶段在 Ubuntu 26.04.1 x86_64 的全新构建目录完成七模块编译和 CTest：

```bash
cd /home/fgdev/workspace/FactoryGuard
FG_JOBS=4 ./test/scripts/test_cpp_linux_matrix.sh --keep-build
```

2026-12-07 当前工作树结果为 `modules=7/7`、`ctest=14/14`、Ruff/mypy 通过、
`pytest 36 passed` 和 Vue 生产构建通过。Ubuntu 24.04 当前工作树只保留纯编译
结果，不能把 Ubuntu 26.04 的 CTest 和质量门禁结果外推到 Ubuntu 24.04。

Vue：

```bash
cd /home/fgdev/workspace/FactoryGuard/web
npm ci
npm run build
```

libav 必须通过系统 `pkg-config` 发现：

```cmake
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
  libavformat libavcodec libavutil libswscale libswresample)
```

检查实际动态链接：

```bash
pkg-config --modversion libavformat libavcodec libavutil libswscale libswresample
ldd test/build/linux/fg-media/fg-media | rg 'libav(format|codec|util)|libsw(scale|resample)'
```

FFmpeg CLI 只用于模拟器、测试素材生成和人工排障，不是产品媒体主链路。`libswscale` 可能因 `--as-needed` 未出现在最终 `ldd` 中，报告必须按实际结果记录。

## 6. 构建与组装 Ubuntu 26.04 预编译 tar.gz

完整构建并组装：

```bash
cd /home/fgdev/workspace/FactoryGuard
./scripts/package_linux.sh
```

复用已有 C++ 和 Vue 构建产物：

```bash
./scripts/package_linux.sh --skip-build
```

工作区含尚未提交的文档或脚本时，显式允许：

```bash
./scripts/package_linux.sh --skip-build --allow-dirty
```

组装后执行包内 smoke：

```bash
cd test/artifacts
sha256sum -c FactoryGuard-3.0.0-ubuntu-26.04-x86_64.tar.gz.sha256
tar -xzf FactoryGuard-3.0.0-ubuntu-26.04-x86_64.tar.gz
cd FactoryGuard-3.0.0-ubuntu-26.04-x86_64
./scripts/preflight_linux.sh
./scripts/smoke_test_linux.sh
```

也可以一步完成组装和包内 smoke：

```bash
./scripts/package_linux.sh --skip-build --smoke
```

最终输出结构只保留一版安装包和校验和：

```text
test/artifacts/
├── FactoryGuard-3.0.0-ubuntu-26.04-x86_64.tar.gz
└── FactoryGuard-3.0.0-ubuntu-26.04-x86_64.tar.gz.sha256
```

`test/build/package/` 中的七模块构建输出、Vue 产物和 staging 只是打包中间状态，
脚本成功或失败退出时都会清理。tar.gz 解压后的载荷包含七个 ELF、Vue 生产构建、
预检/启停/smoke 脚本、安装/卸载器、systemd unit、构建信息和依赖清单。

约束：

- `bin/` 只能包含七个 C++ 产品进程。
- 包内不得包含 Python 产品运行时、`.env`、SQLite 数据库、密钥、日志、媒体、证据、FFmpeg CLI、MediaMTX 或构建目录。
- 数据库、密钥、日志、媒体和运行状态在安装后的系统目录中生成，不随包分发。
- `SHA256SUMS` 覆盖除自身外的包内文件；tar.gz 另生成 `.sha256`。
- `BUILD-INFO.txt` 记录构建时间、commit、worktree 状态和实际工具链版本。
- 当前包不是跨发行版便携包；目标机必须兼容 Ubuntu 26.04.x x86_64 ABI。

### 6.1 安装布局

安装布局：

```text
/opt/factoryguard/                         七个 ELF、Web、脚本和包内卸载器
/etc/factoryguard/factoryguard.env         非敏感运行配置
/etc/factoryguard/.install-state           安装来源和卸载账号归属
/etc/systemd/system/factoryguard.service   systemd unit
/usr/local/bin/factoryguardctl             运维入口
/usr/local/sbin/factoryguard-uninstall     稳定卸载入口
/var/lib/factoryguard/                     数据、秘密、媒体和证据
/var/log/factoryguard/                     日志
/run/factoryguard/                         PID、UDS 和 runtime manifest
```

`factoryguardctl` 的 start/stop/restart/status 统一委托给 systemd，禁止在 systemd 管理之外再启动一套后台 supervisor。安装器和卸载器的完整边界见 [`packaging/linux/README.md`](../../packaging/linux/README.md)。

## 7. 启动、停止与配置

解压并安装：

```bash
tar -xzf FactoryGuard-3.0.0-ubuntu-26.04-x86_64.tar.gz
cd FactoryGuard-3.0.0-ubuntu-26.04-x86_64
sudo ./install.sh --install-runtime-deps
```

默认浏览器地址：

```text
http://127.0.0.1:9995
```

监听配置：

默认只监听 `127.0.0.1:9995`。绑定全部网卡时必须给出浏览器可访问的 origin：

```bash
sudo ./install.sh \
  --install-runtime-deps \
  --host 0.0.0.0 \
  --port 9995 \
  --public-origin http://192.168.1.20:9995
```

`/etc/factoryguard/factoryguard.env` 只允许非敏感运行参数；真实 Provider、Webhook、SMTP、短信秘密和设备凭据不得写入该文件或提交。

日常运维：

```bash
sudo factoryguardctl status
sudo factoryguardctl preflight
sudo factoryguardctl restart
sudo factoryguardctl logs
```

停止路径按目标模块 UDS shutdown → 等待 → SIGTERM → 等待 → SIGKILL → PID 复核 → PID/socket 清理执行。禁止使用 `pkill -f`、按进程名模糊匹配或未确认 PID 的产品停机手段。

卸载：

```bash
sudo factoryguard-uninstall
```

卸载器先停止并禁用 systemd，确认七个产品进程退出，再把
`data/`、`logs/` 和完整 `config/` 复制到安装用户 home 下新建的
`factoryguard-backups/factoryguard-backup-<UTC时间>.XXXXXX/`。只有复制、
文件/目录/符号链接元数据摘要、SHA-256、`fsync` 和原子改名全部成功后，
才删除原安装内容；失败时保留原数据并返回非零。

## 8. 密钥、票据与数据库

- 只有 `fg-data` 打开 SQLite。
- `factoryguard.db` 保存业务数据；`agent_scheduler.db` 保存 Agent 调度和运行数据。
- Provider、Webhook、SMTP、短信秘密使用 AES-256-GCM。
- 秘密主密钥由 `FG_SECRET_KEY_FILE` 指定，默认 `data/.factoryguard.key`，使用 `FGA1` 信封，权限必须为 `0600`。
- 票据密钥由 `FG_TICKET_KEY_FILE` 指定，默认 `data/.factoryguard-ticket.key`，使用 `FGT1` 信封。
- 两把密钥必须为 32 字节普通文件、当前服务账号所有、精确 `0600`、拒绝符号链接，且内容不同。
- 媒体访问票据由 `fg-device` 使用票据密钥签发，由 `fg-media` 使用同一票据密钥解密校验。
- 证据票据由 `fg-data` 使用票据密钥签发，由 `fg-media` 使用票据密钥解密校验。
- root 密码使用 PBKDF2-HMAC-SHA256；初始化密钥只保存 SHA-256 摘要。
- 首次启动在 `data/.bootstrap-key` 生成一次性 root 初始化密钥，应用不向终端、日志或前端打印明文。
- 测试账号和初始化密钥只在运行时生成，不写入文档、报告或提交。
- 只有 `fg-core` 能临时请求 `fg-egress` 使用秘密；日志和 IPC 事件不得回传明文秘密。

## 9. 主机指标

`fg-ops` 只读取 Linux 主机事实：

- `/proc/stat`：CPU。
- `/proc/meminfo`：内存。
- `statvfs`：磁盘。
- `/proc/self/fd`：句柄数。
- 模块 doctor 和进程状态。

`fg-ops` 不读取 SQLite、媒体文件或应用业务数据。非 root 的 ops 响应必须裁剪主机名、绝对路径、命令行和其他敏感字段。

## 10. 验收边界

以下内容包含历史已记录执行结果和当前待执行项。历史 `.deb` 安装、覆盖升级和质量门禁结果不能替代当前 Ubuntu 26.04 tar.gz 交付验收；当前 clean tar.gz 已完成本机构建、包内 smoke、本机全新安装、监听配置、七进程启动、卸载前备份、完整清理、重装恢复和恢复后启动。

历史已记录执行：

- 七工程独立构建和 CTest。
- 2026-12-05 由 clean commit `0159c2e81a31` 在 Ubuntu 26.04 LTS x86_64 重新构建并组装最终 tar.gz，大小为 2,558,399 字节，SHA-256 为 `b29a4f541d54459f62e0cb427fd2dbf788f79be00be4b0301981916e1e60d5ff`；归档、包内 `SHA256SUMS`、preflight、独立解压后的七进程 smoke 通过，包内恰好 7 个产品 ELF 且无符号链接。随后覆盖安装到现有 `/opt/factoryguard`，保留 `/var/lib/factoryguard` 数据，将监听设置为 `0.0.0.0:9995`、浏览器 origin 设置为 `http://192.168.110.130:9995`；systemd enabled/active、本机与局域网 `/health`、bootstrap status 和重启后 7/7 READY 均通过，覆盖安装及重启前后 bootstrap 密钥摘要不变。
- 历史记录：2026-12-03 工作树在 Ubuntu 26.04.1 x86_64 完成 `modules=7/7`、`ctest=13/13`；新增 `fg-data-crypto-selftest`，覆盖双密钥校验、信封隔离和错误密钥拒绝。当前门禁已更新为 `14/14`。
- 七进程短时音视频全流程。
- 四路合成源 30 分钟稳定性采样；健康/HLS 失败采样均为 0，证据、完整性、备份和资源回收通过。
- 2026-12-03 由 clean commit `20e62ab04bcf` 构建最终 Ubuntu 26.04 x86_64 tar.gz，SHA-256 为 `8bc6888fde887145446005ef0ef9bb99fb1c662491967e5e3a79eb6c8c2acbdf`；包内 `SHA256SUMS`、preflight、七进程 smoke、覆盖安装、systemd enabled/active、重启、health、bootstrap status 和密钥持久性通过。
- 二进制测试包预检、启动、health、bootstrap status 和停止回收；最终包源提交 `8ed7063`，当前包直接 smoke 连续 6 次、解压包 smoke 连续 3 次通过，归档 SHA-256 以最新验收报告为准。
- `.deb` 安装包原型构建、解包布局、可配置监听 preflight、包内七进程 smoke、systemd unit 静态校验、维护脚本临时目录回归和最终包 SHA-256 校验；最终原型由 clean worktree `0c26b3c` 构建，SHA-256 为 `1c421eb5924852f53767013ae8f11af5dccea7533ebc928cd08c7c94367f8e51`。
- 历史 `3.0.0-5` 最终重打包由 clean worktree `d7d159e` 构建，SHA-256 为 `e5a1734f12e18279eddd1b6e1c137b2755f7a9c9e4d433da618b0826126e9663`；包内 smoke、维护脚本回归、覆盖重装、systemd enabled/active、七进程 READY、health 和 bootstrap 状态均已复核。该结果不替代 `3.0.0-6`。
- supervisor 控制端发送后立即断连的 `SIGPIPE` + 连接缓冲 use-after-free 回归；32 个断连连接 × CTest 重复 10 轮通过。
- `install_linux_build_deps.sh`、`test_cpp_linux_matrix.sh` 和 CI 构建矩阵入口已收窄到 Ubuntu 24.04/26.04 编译门禁。历史上 Ubuntu 26.04.1、Ubuntu 24.04、Debian 12、Fedora 43、Arch Linux、openSUSE Tumbleweed 和 AlmaLinux 10.3 的构建/CTest 记录只作为兼容性证据保留。

未执行或未完成：

- 两小时稳定性压测；当前只完成 30 分钟观察。
- 最终 clean tar.gz 在另一台干净 Ubuntu 26.04 主机的安装、卸载恢复和开机自启动复验；当前主机已完成覆盖安装和重启验证。
- 真实 ONVIF/GB/T 28181/RTSP 摄像头兼容矩阵。
- 真实摄像头 HLS AAC/非 AAC 编码矩阵、浏览器端音频播放和长时音画同步。
- 慢客户端背压、数据/媒体模块特定崩溃、模块服务端半关闭、二进制传输中断恢复、整机磁盘满/WAL 写满和 supervisor 自身故障；通用子模块连续两次 SIGKILL 后独立重启、控制客户端发送后立即断连、fg-core 对端响应帧中途断开、备份目标不可创建/在线备份失败及 HTTP 503 传播已有 CTest 证据。
- 其他企业 Provider、企业代理、SMTP/短信网关联调、SMTP STARTTLS 过程夹具、AUTH LOGIN/OAuth2、前端邮件操作页和现场投递回执；DeepSeek 官方 `deepseek-flash` 的 `chat_completions` 与 `responses` 已验证；余额和 429 限流未测。
- Ubuntu 24.04 当前工作树的完整 CTest/质量门禁结果；其他 Linux 发行版、Ubuntu 22.04 及更早版本和非 x86_64 架构不进入当前发布矩阵。历史跨发行版结果不构成支持承诺。
- tar.gz 升级/回滚、HTTPS 终止、自动升级和异常故障恢复仍未完成；历史 `.deb` 安装与升级不能替代这些结论。

验收事实、已知问题和未执行项必须同时参考 [`../testing/验收报告.md`](../testing/验收报告.md) 和 [`../testing/已知问题.md`](../testing/已知问题.md)。
