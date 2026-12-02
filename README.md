# FactoryGuard 智守 3.0

FactoryGuard 智守 3.0 是面向 Linux x86_64 的 NVR、险情处置和安全态势平台。当前实机运行基线为 Ubuntu 26.04.1 LTS；七个 C++ 模块已在 Ubuntu 26.04.1、Ubuntu 24.04、Debian 12、Fedora 43、Arch Linux、openSUSE Tumbleweed 和 AlmaLinux 10 的隔离环境中完成从零构建与 12/12 CTest。跨发行版结果只证明编译/API 兼容性，不替代实机运行和跨发行版安装包验收。

## 当前状态

产品后端主体为 **纯 C++ 七进程总分结构**：

- 运行时目标：`factoryguard-supervisor` + `fg-core` + `fg-data`、`fg-device`、`fg-media`、`fg-ops`、`fg-egress`。
- Python 只用于模拟器、黑盒测试和开发验证，不进入正式启动脚本、产品进程树或产品网络路径。
- 七进程 manifest、核心路由、七模块 IPC、SQLite、媒体字节代理、权限、固定快照 Agent 和邮件草稿→自审核→一次性确认→Outbox→SMTP 组件链已通过短时或夹具验证；4 路合成 RTSP 已完成短时全流程和 30 分钟稳定性观察，HLS 首分片验证 H.264 + AAC 且 AAC 可实际解码；DeepSeek 官方 `chat_completions` 基础路径已完成一次真实外部 Provider smoke。两小时稳定性、真实摄像头、真实设备音频编码矩阵、前端邮件操作页、其他企业 Provider/SMTP/短信网关和现场邮件投递仍未完成。
- Agent 是“固定状态快照 + 固定提示词 + 固定 JSON 报告 + validator + 规则降级”；不存在 tool-call、自由查询、历史会话或自动处置。

目标拓扑：

```text
factoryguard-supervisor
├── fg-core      浏览器 HTTP/WebSocket、HLS/证据字节代理、业务编排、Agent 快照
├── fg-data      唯一 SQLite、权限、险情、审计、Agent 持久化、密钥密文
├── fg-device    ONVIF、GB/T 28181、RTSP 控制、发现、媒体票据
├── fg-media     RTSP/RTP、系统 libav、录像、HLS、MP4、媒体文件
├── fg-ops       /proc 主机指标、模块健康、阈值判断
└── fg-egress    LLM、Webhook、SMTP、短信、URL allow-list
```

文档入口见 `docs/architecture/README.md`。详细决策见 `docs/architecture/ADR-001-pure-cpp-backend.md`，当前状态见 `docs/architecture/FactoryGuard_智守3.0_纯C++实现状态.md`，契约为 `contracts/ipc-v2-draft.md`、`contracts/http-api-v2-draft.md` 和 `contracts/agent-snapshot-v1.md`。

## 架构边界

- 星型 IPC：业务模块只与 `fg-core` 通过受权限保护的 Linux Unix Domain Socket 通信；supervisor 只管理生命周期，不代理业务。
- 只有 `fg-data` 打开 SQLite。
- 只有 `fg-media` 读取媒体/证据文件并直接链接 Ubuntu 系统 libav。
- 只有 `fg-device` 接摄像头设备协议和真实设备地址。
- 只有 `fg-egress` 发起 LLM、Webhook、SMTP 和短信出站请求。
- `fg-core` 不打开 SQLite、不读取媒体/证据文件、不调用 FFmpeg CLI、不直连摄像头协议。
- 不建立 `fg-integration`、集中式 C++ 核心、共享编译接口库或模块间直接调用。
- Agent 不拥有 tool-call、自主查询、数据源选择、身份切换、设备控制或自动处置能力。
- 系统只有一个应用 root；非 root 账号默认零权限，由 root 逐用户、逐项授权，无角色模板。

## 目录

```text
contracts/              当前 v2 契约与历史兼容契约
cpp/factoryguard-supervisor/  C++ 生命周期管理
cpp/fg-core/            唯一浏览器 HTTP/WS 入口和业务编排
cpp/fg-data/            唯一 SQLite 模块
cpp/fg-device/          设备协议、发现与媒体票据
cpp/fg-media/           libav、HLS、录像与 MP4 证据
cpp/fg-ops/             主机指标与模块健康
cpp/fg-egress/          LLM/Webhook/SMTP/短信 allow-list 出口
web/                    Vue 3 + TypeScript + Vite 控制台
simulators/             Python 模拟器、黑盒测试和开发验证工具（非产品运行时）
docs/                   架构、审核、测试和迁移文档
```

## Linux 构建工具链与第三方库

C++ 产品构建使用宿主发行版的原生工具链，不携带独立 GCC/Clang：

- 编译基线：CMake 3.22+、C++20、Qt 6.4+、OpenSSL 3、系统 libav/FFmpeg；使用发行版原生 GCC 或 Clang 和系统开发库。
- Ubuntu 26.04.1 基线使用 GCC/G++ 15.2.0、CMake 4.2.3、Ninja 1.13.2、pkg-config 2.5.1。
- Ubuntu 24.04（GCC 13.2、Qt 6.4.2、libav 6.1）、Debian 12（GCC 12.2、Qt 6.4.2、libav 5.1.9）、Fedora 43（GCC 15.3.1、Qt 6.10.3、libav 61.7.103）、Arch Linux（GCC 16.2.1、CMake 4.5.1、Qt 6.12.1、libav 63.16.100）、openSUSE Tumbleweed（GCC 16.2.1、CMake 4.5.1、Qt 6.12.1、libav 63.16.100）和 AlmaLinux 10.3（GCC 14.4.1、CMake 3.31.8、Qt 6.10.1、libav 61.7.103）均已完成七模块从零 Release 构建和 12/12 CTest。该结果证明源码/API 兼容性，不等同于完整 sanitizer、Valgrind、clang-tidy、`.deb` 跨发行版部署或真实媒体/设备验收。
- Qt 6 Core/Network/HttpServer/WebSockets 通过 `find_package(Qt6)` 查找；OpenSSL 通过 `find_package(OpenSSL)` 查找；libav 通过 `pkg-config` 查找 `libavformat`、`libavcodec`、`libavutil`、`libswscale`、`libswresample`。
- SQLite 使用仓库内固定 amalgamation，只由 `fg-data` 编译和打开。
- CMake 不依赖发行版专属路径。`.github/workflows/linux-build-matrix.yml` 覆盖 Ubuntu 24.04、Debian 12、Fedora 43、Arch Linux、openSUSE Tumbleweed 和 AlmaLinux 10；这六个矩阵项已于 2026-12-03 在对应官方容器中实际执行通过。依赖安装脚本同时校验 `git` 与 `openssl` CLI，Fedora/AlmaLinux 安装时关闭弱依赖。
- Ubuntu 22.04 和 RHEL 9 及更早版本未提供满足要求的 Qt 6.4+ HttpServer 系统开发包；需要额外部署 Qt 6.4+，否则不在开箱构建支持范围内。
- Qt 6.4 没有升级前 WebSocket 校验 API。该版本下 `/ws/events` 在 HTTP upgrade 完成后立即校验路径、Origin/Host、会话 Cookie 和 `auth.validate`；失败连接直接关闭，不发送 hello，也不进入业务事件处理。新版 Qt 使用升级前校验并可在握手阶段拒绝。

安装并检查原生依赖：

```bash
./scripts/install_linux_build_deps.sh
./scripts/check_linux_build_deps.sh
```

在全新目录构建七个 C++ 工程并运行 CTest：

```bash
FG_JOBS=4 ./scripts/test_cpp_linux_matrix.sh
```

`test_cpp_linux_matrix.sh` 不依赖 Node.js、Python、Vue 或已有构建目录，会打印发行版、编译器、CMake、Qt 和 libav 版本；默认成功或失败后都清理临时构建目录，`--keep-build` 可保留现场。CI 的完整发行版矩阵见 `.github/workflows/linux-build-matrix.yml`。

Node.js 和 Python 不进入产品运行时，但开发环境固定到仓库内：

- Node.js `26.14.0`（Lithium LTS）和 npm `11.21.3`。
- Python `3.14.10`，依赖由 `requirements-test.lock` 完整锁定。
- 版本、官方 SHA-256 和下载来源记录在 `toolchains.lock`。
- 运行时和缓存放在 `.tools/`，`.venv/` 和 `web/node_modules/` 均由 `.gitignore` 排除，不进入产品包。

首次安装或重建：

```bash
./scripts/setup_toolchain.sh
source scripts/activate_toolchain.sh
node --version
python --version
```

`setup_toolchain.sh` 只支持当前 Linux x86_64 开发机，下载后先校验官方 SHA-256；已有同版本工具链时不会重复下载。

Qt HttpServer/WebSockets 由原生系统包提供。`fg-core-selftest` 覆盖 HTTP/WS、Range/HEAD 和分块流夹具；七进程短时流程已验证 HLS 视频与可解码 AAC、视频 MP4 证据、权限化 WS、Agent、integrity/backup 和正常停止回收。慢客户端背压、浏览器端音频播放、真实设备音频编码矩阵、长期稳定性和真实摄像头仍以最新验收报告为准，不得回退到 Python 网络层。

## 构建当前 C++ 模块

```bash
cd /home/fgdev/workspace/FactoryGuard
for m in factoryguard-supervisor fg-core fg-data fg-ops fg-device fg-media fg-egress; do
  cmake -S "cpp/$m" -B "cpp/$m/build" -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build "cpp/$m/build"
  ctest --test-dir "cpp/$m/build" --output-on-failure
done
```

`fg-media` 的 libav 发现方式：

```cmake
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
  libavformat libavcodec libavutil libswscale libswresample)
```

FFmpeg CLI 只用于模拟器、测试素材生成和人工排障，不是产品媒体主路径。

## Linux 二进制部署测试包

使用当前源码构建产物和 Vue 生产构建组装单一目录测试包：

```bash
cd /home/fgdev/workspace/FactoryGuard
./scripts/package_linux.sh
```

复用已有构建：

```bash
./scripts/package_linux.sh --skip-build
```

输出：

```text
testbuild-linux/current/                                 最新包目录
testbuild-linux/FactoryGuard-*-linux-x86_64.tar.gz       分发归档
testbuild-linux/FactoryGuard-*-linux-x86_64.tar.gz.sha256
```

包内包含七个 C++ ELF、`web/dist`、启停/预检/smoke 脚本、`BUILD-INFO.txt`、`DEPENDENCIES.txt` 和校验清单；不包含 Python 运行时、数据库、密钥、日志、媒体、证据、FFmpeg CLI、MediaMTX 或构建目录。它是 Ubuntu 26.04.x x86_64 部署测试包，不是正式安装包；Qt、OpenSSL 和 libav 由目标机系统提供。

```bash
./testbuild-linux/current/preflight.sh
./testbuild-linux/current/smoke-test.sh
```

完整说明见 `docs/architecture/FactoryGuard_智守3.0_Ubuntu部署设计.md` 和 `packaging/linux/README.md`。

## Ubuntu `.deb` 安装包原型

仓库同时提供由当前 C++/Vue 构建产物直接组装的 Debian 安装包原型：

```bash
cd /home/fgdev/workspace/FactoryGuard
FG_DEB_REVISION=5 ./scripts/package_deb.sh
FG_DEB_REVISION=5 ./scripts/package_deb.sh --skip-build --smoke
```

本轮验收输出：

```text
testbuild-linux/deb/factoryguard_3.0.0-5_amd64.deb
testbuild-linux/deb/factoryguard_3.0.0-5_amd64.deb.sha256
```

安装包把七个 C++ ELF、Vue 生产资源、启停脚本、`factoryguardctl`、systemd unit 和无敏感信息的 conffile 安装到 FHS 目录；数据库、密钥、日志、媒体和证据只在首次运行时生成，不进入 `.deb`。运行库依赖由 `dpkg-shlibdeps` 从实际 ELF 计算，Qt/OpenSSL/libav 继续使用 Ubuntu 系统包，不捆绑 Windows DLL 或自定义 FFmpeg。

```bash
sudo dpkg -i testbuild-linux/deb/factoryguard_3.0.0-5_amd64.deb
sudo systemctl status factoryguard.service
sudo factoryguardctl preflight
```

当前 `3.0.0-5` 包已在 Ubuntu 26.04.1 主机完成真实 `dpkg -i` 安装和 `3.0.0-4 → 3.0.0-5` 覆盖升级：systemd enabled/active，七个产品进程全部 READY，监听 `127.0.0.1:9995`，`/health` 返回 HTTP 200，`/api/bootstrap/status` 返回 `initialized=false`、`keyRequired=true`；可配置监听、包内七进程 smoke、systemd unit 静态校验和维护脚本临时目录回归均已通过。维护脚本会把数据备份到安装用户家目录，只有备份成功后才会清理安装内容。此前 `3.0.0-2 → 3.0.0-3` 的真实安装证据仍保留在验收报告中。真实重启、回滚和加固版 purge 仍未完成；Ubuntu 24.04 已完成源码构建回归，Ubuntu 22.04 因缺少 Qt 6.4+ HttpServer 系统包不在默认支持范围。当前 UDS 来源白名单与密钥域分离两个 P0 仍未关闭，因此该包只是可审查的安装包原型，不是生产安全发布包。完整设计见 `docs/architecture/FactoryGuard_智守3.0_Debian打包设计.md`，操作说明见 `packaging/deb/README.md`。

## Python 测试工具与前端

```bash
cd /home/fgdev/workspace/FactoryGuard
./scripts/setup_toolchain.sh
source scripts/activate_toolchain.sh
cd web && npm run build
```

```bash
cd /home/fgdev/workspace/FactoryGuard
source scripts/activate_toolchain.sh
.venv/bin/python -m ruff check simulators
.venv/bin/python -m mypy simulators
.venv/bin/python -m pytest -q simulators/tests
```

## 自动化质量门禁

C++ 服务端使用宿主编译器并启用警告即错误、ASan/UBSan/LSan、Valgrind Memcheck 和 clang-tidy；前端使用 Playwright Chromium 驱动真实七进程运行时。Node.js、Python、Playwright、Valgrind 和 clang-tidy 只属于开发/测试环境，不进入产品包。

```bash
cd /home/fgdev/workspace/FactoryGuard
./scripts/check_linux_build_deps.sh
./scripts/setup_toolchain.sh
source scripts/activate_toolchain.sh

FG_JOBS=4 ./scripts/test_cpp_sanitizers.sh
FG_JOBS=4 ./scripts/test_cpp_valgrind.sh
FG_JOBS=4 ./scripts/test_cpp_tidy.sh
./scripts/test_web_e2e.sh
```

一键运行全部质量门禁：

```bash
./scripts/verify_quality.sh --all
```

2026-12-03 已在 Ubuntu 26.04.1 x86_64 实际通过：七模块编译警告即错误与 sanitizer 12/12 CTest、Valgrind Memcheck 12/12 CTest、clang-tidy 全部启用规则零发现、Playwright 真实七进程浏览器测试 1/1。Valgrind 下关闭 Qt 内嵌 PCRE2 JIT 以避开其 JIT 代码与 Memcheck 的兼容性假阳性，不使用 suppression。详细命令、修复记录和边界见 `docs/testing/C++质量门禁.md` 与 `docs/testing/前端E2E测试.md`。

## 纯 C++ 运行与短时全流程

正式入口只允许启动 `factoryguard-supervisor`；supervisor manifest 拉起六个直接子模块（`fg-data → fg-ops → fg-device → fg-media → fg-egress → fg-core`），总计七个产品进程，停止顺序相反。启动/停止脚本以仓库 `scripts/start_linux.sh`、`scripts/stop_linux.sh` 和验收报告为准。

模拟 RTSP、事件和黑盒 HTTP/WS 测试可以由 Python 工具独立启动，但 Python 不得成为 supervisor 的子进程或产品网络依赖。测试账号、root 初始化密钥和模拟器令牌只在运行时生成，禁止提交或打印秘密。当前已完成 30 分钟四路稳定性观察；两小时稳定性压测仍未执行。

完整短时黑盒流程：

```bash
cd /home/fgdev/workspace/FactoryGuard
.venv/bin/python simulators/full_flow_smoke.py
```

## 标准验收

```bash
cd /home/fgdev/workspace/FactoryGuard
git diff --check
bash -n scripts/verify_linux.sh
./scripts/verify_linux.sh
.venv/bin/python simulators/stability_test.py --help
.venv/bin/python simulators/provider_smoke.py --help
.venv/bin/python simulators/full_flow_smoke.py --help
.venv/bin/python -m ruff check simulators
.venv/bin/python -m mypy simulators
.venv/bin/python -m pytest -q simulators/tests
./scripts/verify_quality.sh --all
```

验收事实、已知缺陷和未执行项见 `docs/testing/验收报告.md`、`docs/testing/已知问题.md`、`docs/testing/C++质量门禁.md` 和 `docs/testing/前端E2E测试.md`。

## 许可

项目自有源码使用根目录 MIT 许可。Qt、OpenSSL、系统 libav、SQLite 和前端依赖按各自许可证处理；最终 Linux 分发组合必须在发布前复核，并记录在 `THIRD_PARTY_NOTICES.md`。
