# FactoryGuard 智守 3.0 Ubuntu 部署设计

> 文档版本：V3.1
> 修订日期：2026-12-03
> 文档职责：工具链、构建、启动停止、二进制测试包、`.deb` 安装包原型和部署边界
> 当前实现状态：见 [`FactoryGuard_智守3.0_纯C++实现状态.md`](FactoryGuard_智守3.0_纯C++实现状态.md)
> 架构决策：见 [`ADR-001-pure-cpp-backend.md`](ADR-001-pure-cpp-backend.md)

`.deb` 与完整实机目标平台为 Ubuntu 26.04.1 LTS x86_64。C++ 源码构建使用发行版原生 GCC/Clang、CMake 和系统开发库，不绑定 Ubuntu 专属编译路径；Ubuntu 24.04 和 Debian 12 已完成七模块从零构建与 12/12 CTest，Fedora 43、Arch Linux、openSUSE Tumbleweed 和 AlmaLinux 10 已提供 CI 构建矩阵但尚未首次实际运行。Ubuntu 22.04 和 RHEL 9 及更早版本缺少要求的 Qt 6.4+ HttpServer 系统包，不在默认开箱构建支持范围内。本轮同时提供**二进制部署测试包**和**可由 `dpkg` 安装的 `.deb` 原型**；后者用于冻结安装布局和 systemd 生命周期，不宣称已完成生产发布验收。

## 1. 部署目标与边界

本轮部署目标：

- 在 Ubuntu 26.04.1 x86_64 上从源码独立构建七个 C++ 工程和 Vue。
- 将已编译二进制、Vue 生产构建和运行脚本组装到单一目录。
- 将同一批产物组装为带 systemd unit、系统用户声明和 conffile 的 Debian 安装包原型。
- 目标机不安装编译器、Node 或 Python 产品运行时，也能执行预检、启动、访问健康状态并停止。
- 包内不携带数据库、密钥、日志、媒体、证据、FFmpeg CLI 或 MediaMTX。
- 将部署成本作为可验证指标：记录解压到健康状态的耗时、动态依赖、包体积、空载/负载资源、模块重启时间和升级回滚人工步骤。

本轮不包含：

- 在 Ubuntu 26.04.x x86_64 之外验证 `.deb` 运行库兼容性；当前 `.deb` 不跨发行版便携。
- 真实目标机上的 `.deb` 回滚、加固版 purge、重启后的 systemd 自启动和失败恢复验收；安装与覆盖升级已完成。
- HTTPS 证书自动签发和反向代理配置。
- Qt、OpenSSL、libav 动态库捆绑或跨发行版 AppImage。
- 两小时稳定性、真实摄像头兼容性和异常故障注入验收。

## 2. 目标环境

| 项目 | 当前基线 |
| --- | --- |
| 操作系统 | Ubuntu 26.04.1 LTS x86_64 |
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
| Node/npm | 项目 `.tools` 中便携 Node.js 26.14.0 LTS/npm 11.21.3，仅构建 Vue，不进入部署包 |
| Python | 项目 `.tools` 中便携 Python 3.14.10，仅用于模拟器和开发测试，不进入部署包 |

包内 ELF 是动态链接二进制，依赖目标机系统 Qt、OpenSSL 和 libav。二进制测试包的 `DEPENDENCIES.txt` 来自构建主机实际 `ldd` 结果，`.deb` 的 `Depends` 由 `dpkg-shlibdeps` 从实际 ELF 计算；不能用其他发行版或 Windows 动态库替代。

C++ + Linux 的目标是降低单位边缘节点的边际部署成本和运行不确定性，不等于“零依赖”或“开发成本更低”。在当前阶段，必须同时承认：目标机需要匹配 Ubuntu 26.04.x ABI 的 Qt、OpenSSL 和 libav；项目已有 systemd 安装包骨架，但仍缺少真实系统安装验收、正式性能基准和长期运维数据。具体成本结构和验收门禁见 [`../defense/07_工业化工程能力与技术深度.md`](../defense/07_工业化工程能力与技术深度.md)。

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
- 控制帧使用 `contracts/ipc-v2-draft.md` 冻结的 8 字节 typed v2 头。
- 媒体和证据使用 `BINARY_CHUNK` / `BINARY_END`，不得塞入 JSON 或 base64。
- 同一 UID 不是强沙箱；正式生产部署应为模块使用专用系统账号和逐 socket 文件权限/ACL。
- 浏览器不得连接任何 UDS。

详细身份和秘密规则见 [`FactoryGuard_智守3.0_可信模块身份与秘密边界.md`](FactoryGuard_智守3.0_可信模块身份与秘密边界.md)。

## 5. 源码构建

七个 C++ 工程统一使用 `cpp/<module>/build`：

```bash
cd /home/fgdev/workspace/FactoryGuard
for m in factoryguard-supervisor fg-core fg-data fg-ops fg-device fg-media fg-egress; do
  cmake -S "cpp/$m" -B "cpp/$m/build" -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build "cpp/$m/build"
  ctest --test-dir "cpp/$m/build" --output-on-failure
done
```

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
ldd cpp/fg-media/build/fg-media | rg 'libav(format|codec|util)|libsw(scale|resample)'
```

FFmpeg CLI 只用于模拟器、测试素材生成和人工排障，不是产品媒体主链路。`libswscale` 可能因 `--as-needed` 未出现在最终 `ldd` 中，报告必须按实际结果记录。

## 6. 组装二进制部署测试包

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

组装后执行：

```bash
./testbuild-linux/current/preflight.sh
./testbuild-linux/current/smoke-test.sh
```

也可以一步完成组装和包内 smoke：

```bash
./scripts/package_linux.sh --skip-build --smoke
```

输出结构：

```text
testbuild-linux/
├── current -> FactoryGuard-<version>-<commit>-<timestamp>-linux-x86_64
├── FactoryGuard-<version>-<commit>-<timestamp>-linux-x86_64/
│   ├── bin/
│   │   ├── factoryguard-supervisor
│   │   ├── fg-core
│   │   ├── fg-data
│   │   ├── fg-device
│   │   ├── fg-media
│   │   ├── fg-ops
│   │   └── fg-egress
│   ├── web/dist/
│   ├── scripts/
│   ├── config/runtime.env.example
│   ├── docs/Ubuntu部署设计.md
│   ├── manifest/cpp-stack.json
│   ├── BUILD-INFO.txt
│   ├── DEPENDENCIES.txt
│   ├── SHA256SUMS
│   ├── README.md
│   ├── THIRD_PARTY_NOTICES.md
│   ├── LICENSE
│   ├── start.sh
│   ├── stop.sh
│   ├── preflight.sh
│   └── smoke-test.sh
└── FactoryGuard-<version>-linux-x86_64.tar.gz
```

约束：

- `bin/` 只能包含七个 C++ 产品进程。
- 包内不得包含 Python 产品运行时、`.env`、SQLite 数据库、密钥、日志、媒体、证据、FFmpeg CLI、MediaMTX 或构建目录。
- `data/` 和 `.run/` 在首次启动时生成，不随包分发。
- `SHA256SUMS` 覆盖除自身外的包内文件；tar.gz 另生成 `.sha256`。
- 压缩包名中的时间戳和 commit 来自实际构建。
- 当前包不是跨发行版便携包；目标机必须兼容 Ubuntu 26.04.x x86_64 ABI。

### 6.1 Debian 安装包原型

构建并执行包内 smoke：

```bash
cd /home/fgdev/workspace/FactoryGuard
./scripts/package_deb.sh
FG_DEB_REVISION=5 ./scripts/package_deb.sh --skip-build --smoke
```

本轮输出 `testbuild-linux/deb/factoryguard_3.0.0-5_amd64.deb` 及 `.sha256`。安装布局为：

```text
/usr/lib/factoryguard/bin/                 七个 C++ 产品进程
/usr/lib/factoryguard/web/dist/            Vue 生产构建
/usr/lib/factoryguard/scripts/             启停、预检和包内 smoke
/etc/factoryguard/factoryguard.env         systemd 环境文件，conffile
/lib/systemd/system/factoryguard.service   systemd unit
/usr/lib/sysusers.d/factoryguard.conf      factoryguard 系统用户
/usr/bin/factoryguardctl                   运维入口
/var/lib/factoryguard/                     首次运行时生成的数据和秘密
/run/factoryguard/                         PID、UDS 和 runtime manifest
```

安装包由 `dpkg-deb` 直接组装，不引入 debhelper/sbuild；正式发布前应迁移到隔离构建、`lintian` 和签名流程。`factoryguardctl` 的 start/stop/restart/status 统一委托给 systemd，禁止在 systemd 管理之外再启动一套后台 supervisor。详细设计、维护脚本和未验收边界见 [`FactoryGuard_智守3.0_Debian打包设计.md`](FactoryGuard_智守3.0_Debian打包设计.md)。

## 7. 启动、停止与配置

在包根目录启动：

```bash
./preflight.sh
./start.sh
```

默认浏览器地址：

```text
http://127.0.0.1:9995
```

启动入口解析规则：

1. `FG_ENV_FILE` 指定的环境文件。
2. 包根目录 `.env`。
3. 二进制目录 `FG_BIN_DIR`，否则包根 `bin/`，否则源码构建目录。
4. Web 根目录 `FG_WEB_ROOT`，否则包根 `web/dist/`。

配置样例：

```bash
cp config/runtime.env.example .env
chmod 600 .env
```

`.env` 只允许非敏感运行参数；真实 Provider、Webhook、SMTP、短信秘密和设备凭据不得写入 `.env` 或提交。

停止：

```bash
./stop.sh
```

停止路径按目标模块 UDS shutdown → 等待 → SIGTERM → 等待 → SIGKILL → PID 复核 → PID/socket 清理执行。禁止使用 `pkill -f`、按进程名模糊匹配或未确认 PID 的产品停机手段。

包内 smoke：

```bash
./smoke-test.sh
```

smoke 使用临时数据/运行目录和随机本地端口，不污染正式 `data/`。它验证动态依赖、七进程启动、`/health`、`/api/bootstrap/status` 和停止后的 PID/socket 回收；它不是完整媒体业务验收。

## 8. 密钥、票据与数据库

- 只有 `fg-data` 打开 SQLite。
- `factoryguard.db` 保存业务数据；`agent_scheduler.db` 保存 Agent 调度和运行数据。
- Provider、Webhook、SMTP、短信秘密使用 AES-256-GCM。
- 主密钥文件默认 `data/.factoryguard.key`，权限必须为 `0600`。
- 媒体访问票据由 `fg-device` 使用本地密钥签发，由 `fg-media` 解密校验。
- 证据票据由 `fg-data` 签发，由 `fg-media` 解密校验。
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

已记录执行：

- 七工程独立构建和 CTest。
- 七进程短时音视频全流程。
- 四路合成源 30 分钟稳定性采样；健康/HLS 失败采样均为 0，证据、完整性、备份和资源回收通过。
- 二进制测试包预检、启动、health、bootstrap status 和停止回收；最终包源提交 `8ed7063`，当前包直接 smoke 连续 6 次、解压包 smoke 连续 3 次通过，归档 SHA-256 以最新验收报告为准。
- `.deb` 安装包原型构建、解包布局、可配置监听 preflight、包内七进程 smoke、systemd unit 静态校验、维护脚本临时目录回归和最终包 SHA-256 校验；最终原型由 clean worktree `0c26b3c` 构建，SHA-256 为 `1c421eb5924852f53767013ae8f11af5dccea7533ebc928cd08c7c94367f8e51`。
- 当前 `3.0.0-5` 最终重打包由 clean worktree `d7d159e` 构建，SHA-256 为 `e5a1734f12e18279eddd1b6e1c137b2755f7a9c9e4d433da618b0826126e9663`；包内 smoke、维护脚本回归、覆盖重装、systemd enabled/active、七进程 READY、health 和 bootstrap 状态均已复核。
- supervisor 控制端发送后立即断连的 `SIGPIPE` + 连接缓冲 use-after-free 回归；32 个断连连接 × CTest 重复 10 轮通过。
- `install_linux_build_deps.sh`、`test_cpp_linux_matrix.sh` 和 CI 构建矩阵入口；Ubuntu 26.04.1 最终脚本复跑完成 7/7 模块构建和 12/12 CTest，Ubuntu 24.04、Debian 12 已完成同口径七模块从零构建记录；Fedora 43、Arch Linux、openSUSE Tumbleweed 和 AlmaLinux 10 为 `NOT RUN`。

未执行或未完成：

- 两小时稳定性压测；当前只完成 30 分钟观察。
- `.deb 3.0.0-5` 的回滚、加固版 purge 和重启后的 systemd 自启动；`3.0.0-4 → 3.0.0-5` 覆盖升级已通过。
- 真实 ONVIF/GB/T 28181/RTSP 摄像头兼容矩阵。
- 真实摄像头 HLS AAC/非 AAC 编码矩阵、浏览器端音频播放和长时音画同步。
- 慢客户端背压、数据/媒体模块特定崩溃、模块服务端半关闭、二进制传输中断恢复、整机磁盘满/WAL 写满和 supervisor 自身故障；通用子模块连续两次 SIGKILL 后独立重启、控制客户端发送后立即断连、fg-core 对端响应帧中途断开、备份目标不可创建/在线备份失败及 HTTP 503 传播已有 CTest 证据。
- 其他企业 Provider、企业代理、SMTP/短信网关联调、SMTP STARTTLS 过程夹具、AUTH LOGIN/OAuth2、前端邮件操作页和现场投递回执；DeepSeek 官方基础路径已验证。
- Fedora 43、Arch Linux、openSUSE Tumbleweed 和 AlmaLinux 10 的首次 CI 实际运行；Ubuntu 24.04 与 Debian 12 已完成源码构建和 CTest，但未重复完整质量门禁与实机部署；Ubuntu 22.04 和 RHEL 9 及更早版本不在默认开箱构建支持范围内。
- `.deb` 回滚、加固版 purge、重启后的开机自启和故障恢复；安装与 `3.0.0-4 → 3.0.0-5` 升级已完成，HTTPS 终止和自动升级仍未完成。

验收事实、已知问题和未执行项必须同时参考 [`../testing/验收报告.md`](../testing/验收报告.md) 和 [`../testing/已知问题.md`](../testing/已知问题.md)。
