# FactoryGuard 智守 3.0

FactoryGuard 智守 3.0 是面向 Ubuntu x64 的 NVR、险情处置和安全态势平台。当前唯一实机基线为 Ubuntu 26.04.1 LTS；Ubuntu 22.04/24.04 尚未独立回归。

## 当前状态

仓库正处于 **v1 过渡实现到 v2 纯 C++ 后端** 的迁移期：

- v1 当前可运行：Python FastAPI Gateway/Agent + `fg-data`、`fg-ops`、`fg-device`、`fg-media` 四个独立 C++ 进程。
- v2 已冻结目标：`factoryguard-supervisor` + `fg-core` + `fg-data`、`fg-device`、`fg-media`、`fg-ops`、`fg-egress`。
- v2 尚未完成，不能宣称“纯 C++ 产品运行时已可运行”。
- Agent 的新流程已改为“固定状态快照 + 固定提示词 + 固定 JSON 报告 + 规则降级”；旧 `agent.tool_*` / `agent.context.*` 方法在新流程中禁用。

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

详细决策见 `docs/architecture/ADR-001-pure-cpp-backend.md`，v2 契约见 `contracts/ipc-v2-draft.md`、`contracts/http-api-v2-draft.md` 和 `contracts/agent-snapshot-v1.md`。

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
contracts/              v1 当前契约与 v2 目标契约
cpp/factoryguard-supervisor/  v2 生命周期管理（M2 骨架，集成待完成）
cpp/fg-core/            v2 浏览器入口和业务编排（M1 原型，主链待迁移）
cpp/fg-data/            唯一 SQLite 模块
cpp/fg-device/          设备协议、发现与媒体票据
cpp/fg-media/           libav、HLS、录像与 MP4 证据
cpp/fg-ops/             主机指标与模块健康
cpp/fg-egress/          v2 外部网络出口（M2 骨架，发送实现待完成）
python/                 v1 Gateway/Agent；迁移后只保留测试工具
web/                    Vue 3 + TypeScript + Vite 控制台
simulators/             外部 RTSP、事件与稳定性测试工具
docs/                   架构、审核、测试和迁移文档
```

## Ubuntu 编译器与第三方库

当前 Ubuntu 26.04.1 工作区使用原生工具链：

- GCC/G++ 15.2.0，来自 Ubuntu `build-essential`，不交叉编译。
- CMake 4.2.3、Ninja 1.13.2、pkg-config 2.5.1。
- Qt 6.10.2 Core/Network，通过 `find_package(Qt6)`。
- OpenSSL 3.5.5，通过 `find_package(OpenSSL)`。
- 系统 libav/FFmpeg 8.0.1，通过 `pkg-config` 链接。
- SQLite 3.54.1 amalgamation 位于仓库内，只由 `fg-data` 编译和打开。
- Python 3.14.4 仅用于 v1 运行、模拟器和测试。
- Node/npm 仅作为 Linux 构建工具。

Qt HttpServer `6.10.2-4build1` 和 Qt WebSockets `6.10.2-1` 已作为 Ubuntu 系统包安装。`fg-core-selftest` 已通过 M1 HTTP/WS、Range/HEAD 和分块流夹具；真实 HLS/MP4 主链迁移仍需后续黑盒验收。不得把 M1 夹具结果写成完整主链通过，也不得静默回退到 Python 网络层。

安装基础依赖：

```bash
sudo apt update
sudo apt install -y \
  build-essential cmake ninja-build pkg-config \
  qt6-base-dev qt6-httpserver-dev qt6-websockets-dev \
  libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libswresample-dev \
  libssl-dev python3-venv python3-pip python3-dev \
  nodejs npm curl git ffmpeg xvfb patchelf binutils
```

M1 原型还需要：

```bash
sudo apt install -y qt6-httpserver-dev qt6-websockets-dev
```

安装后必须用 `dpkg-query`、`CMake` 和最小 HTTP/WS 测试记录实际可用性，不能只依据包名。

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

## Python 与前端（v1 验证）

```bash
python3 -m venv .venv
.venv/bin/pip install -r python/requirements.txt
cd web && npm ci && npm run build
```

```bash
cd /home/fgdev/workspace/FactoryGuard/python
../.venv/bin/python -m ruff check .
../.venv/bin/python -m mypy app launcher.py
../.venv/bin/python -m pytest -q
```

## Linux 测试包与全流程

```bash
export MEDIAMTX_BIN=/path/to/mediamtx
export FFMPEG_BIN=/usr/bin/ffmpeg
export PYTHON=/home/fgdev/workspace/FactoryGuard/.venv/bin/python
bash scripts/build_test_bundle_linux.sh
cd testbuild-linux
./start.sh
```

停止：

```bash
./stop.sh
```

当前 `start.sh` 启动 v1 Python 服务、四个 v1 C++ 业务模块、Agent 和模拟 RTSP 源；这是迁移期测试包，不是 v2 纯 C++ 进程树。v2 完成后才由 supervisor 启动七个 C++ 进程并移除 Python 产品运行时。测试账号与 root 初始化密钥只在运行时生成到 `testbuild-linux/`，不得提交或打印秘密。完整 live 测试使用 `python/tests/test_live_api.py`，本轮只跑短时全流程，不执行两小时稳定性压测。

## 标准验收

```bash
cd /home/fgdev/workspace/FactoryGuard
git diff --check
bash -n scripts/verify_linux.sh
./scripts/verify_linux.sh
.venv/bin/python simulators/stability_test.py --help
.venv/bin/python -m pytest simulators/tests/test_stability_test.py -q
.venv/bin/python -m ruff check simulators
```

验收事实、已知缺陷和未执行项见 `docs/testing/验收报告.md` 与 `docs/testing/已知问题.md`。

## 许可

项目自有源码使用根目录 MIT 许可。Qt、OpenSSL、系统 libav、SQLite 和前端依赖按各自许可证处理；最终 Linux 分发组合必须在发布前复核，并记录在 `THIRD_PARTY_NOTICES.md`。
