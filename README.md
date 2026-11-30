# FactoryGuard 智守 3.0

FactoryGuard 智守 3.0 是面向 Ubuntu x64 的 NVR、险情处置和安全态势平台。当前验收基线为 Ubuntu 26.04.1 LTS；Ubuntu 22.04/24.04 尚未独立回归。

```text
launcher / service manager
  -> root 初始化与登录
  -> 4 路模拟 RTSP / 频道
  -> HLS 实时预览
  -> 模拟事件 -> 险情
  -> MP4 证据
  -> 运维状态
  -> Agent 态势摘要
  -> root 逐用户、逐项权限配置
```

## 架构边界

- Python 负责浏览器 HTTP/WebSocket、HLS 代理、Webhook、SMTP、LLM 等全部应用层网络。
- C++ 只有四个独立进程：`fg-device`、`fg-media`、`fg-data`、`fg-ops`。
- Python 与 C++ 只通过本机 Unix Domain Socket 通信；控制帧为 4 字节小端长度前缀 + UTF-8 JSON，媒体字节使用独立二进制帧。
- 只有 `fg-data` 打开 SQLite，并独占 `factoryguard.db` 与 `agent_scheduler.db`。
- `fg-media` 直接链接系统 libav，不使用 FFmpeg CLI 作为产品媒体主链路。
- Agent 只调用六个白名单只读工具；仅能写自身任务、置顶、优先级、运行状态和报告。
- 系统只有一个应用 root；非 root 账号默认无权限，逐用户、逐项授权，无角色模板。
- Provider、Webhook、SMTP 和短信密钥由 `fg-data` 使用 AES-256-GCM 和权限为 `0600` 的本地主密钥加密保存。

## 目录

```text
contracts/       冻结的 IPC、HTTP、错误码与权限目录
cpp/fg-data/     唯一 SQLite 模块
cpp/fg-device/   设备票据、模拟事件、设备健康
cpp/fg-media/    RTSP、libav、HLS、录像缓存、MP4 证据
cpp/fg-ops/      主机指标、模块健康、阈值快照
python/          launcher、Gateway、Agent、网络适配
web/             Vue 3 + TypeScript + Vite 控制台
simulators/      外部 RTSP、事件与稳定性脚本
docs/            架构、团队任务、审核清单与测试说明
```

## 环境

- Ubuntu 26.04.1 LTS x64 已完成实机验证；22.04/24.04 仅作为后续兼容目标
- Python 3.12+；当前 Linux 验证环境为 Python 3.14.4
- GCC/G++ 15.2、CMake 4.2.3、Ninja 1.13.2、pkg-config 2.5.1
- 系统 Qt 6.10.2 Base/Network、FFmpeg/libav 8.0.1、OpenSSL 3.5.5
- Node/npm 使用 Ubuntu 或 Linux 原生安装；不得使用 Windows 便携目录

安装依赖：

```bash
sudo apt update
sudo apt install -y \
  build-essential cmake ninja-build pkg-config \
  qt6-base-dev \
  libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libswresample-dev \
  libssl-dev python3-venv python3-pip python3-dev \
  nodejs npm curl git ffmpeg xvfb patchelf binutils
```

开发环境启动前设置 operator 口令和初始化密钥：

```bash
export FG_OPERATOR_PASSWORD='<强口令>'
export FG_BOOTSTRAP_KEY_HASH='<32 位十六进制初始化密钥的 SHA-256>'
export FG_SIMULATOR_TOKEN='<本地随机测试令牌>'
```

root 不再预置，也不自动生成 root 密码。首次启动通过对应的一次性密钥手工创建一个 root；其他账号由该 root 逐项授权。

## 编译器与第三方库

本项目不使用 MinGW 或 Windows 交叉编译器。四个 C++ 模块均由 Ubuntu
`build-essential` 提供原生 GCC/G++ 15.2 编译；Qt、OpenSSL 和 libav 来自同一
Ubuntu 系统，分别通过 `find_package(Qt6)`、`find_package(OpenSSL)` 和
`pkg-config` 使用，避免 Windows DLL/import library ABI 混用。

`fg-data` 是唯一链接 SQLite 的模块，使用仓库内 SQLite amalgamation。
`fg-media` 的 CMake 直接执行：

```cmake
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
  libavformat libavcodec libavutil libswscale libswresample)
```

FFmpeg CLI (`/usr/bin/ffmpeg`) 只用于模拟器、测试素材生成和人工排障，不是产品媒体主路径。第三方版本、来源和许可证见 `THIRD_PARTY_NOTICES.md`。

## 构建 C++ 模块

四个模块均在各自目录下构建：`cpp/<module>/build`。

```bash
for m in fg-data fg-ops fg-device fg-media; do
  cmake -S "cpp/$m" -B "cpp/$m/build" -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build "cpp/$m/build"
  ctest --test-dir "cpp/$m/build" --output-on-failure
done
```

## Python 与前端

```bash
python3 -m venv .venv
.venv/bin/pip install -r python/requirements.txt
cd web
npm ci
npm run build
```

Python 检查：

```bash
cd python
../.venv/bin/python -m ruff check .
../.venv/bin/python -m mypy app launcher.py
../.venv/bin/python -m pytest -q
```

## Linux 测试包

安装并准备 MediaMTX Linux 可执行文件后：

```bash
export MEDIAMTX_BIN=/path/to/mediamtx
export FFMPEG_BIN=/usr/bin/ffmpeg
export PYTHON=/path/to/FactoryGuard/.venv/bin/python
# 可选：仅当需要测试 LLM Provider 时设置；不要把私有地址写入仓库。
export TEST_LLM_BASE_URL=http://127.0.0.1:9931/v1
export TEST_LLM_MODEL=<model-id>
export TEST_LLM_ALLOWED_HOSTS=127.0.0.1,localhost
bash scripts/build_test_bundle_linux.sh
```

产物位于：

```text
testbuild-linux/
  factoryguard
  bin/
  web/dist/
  tools/
  data/
  config/
  logs/
  INITIAL-ROOT-KEY.txt
```

启动与停止：

```bash
cd testbuild-linux
./start.sh
./stop.sh
```

`start.sh` 以无界面服务模式启动 Gateway、四个 C++ 模块、Agent 和模拟 RTSP 源。测试账号与 root 初始化密钥只在构建时随机生成到 `testbuild-linux/`，不得提交。需要图形启动器时，在 Linux 桌面或 Xvfb 会话中执行：

```bash
./factoryguard --launcher
```

## 远程开发

推荐从 Linux/macOS 终端通过 SSH 连接 Ubuntu；所有检查、修改、构建和测试都在服务器工作区完成。仓库中的 `.venv/bin/python` 为 Python 解释器。

```bash
ssh user@ubuntu-host
```

## 测试

```bash
# 单元测试
.venv/bin/python -m pytest python/tests -q

# 运行中的 Linux 主链测试
FG_RUN_LIVE=1 \
FG_ROOT_USERNAME=admin \
FG_ROOT_PASSWORD='<root 口令>' \
FG_BOOTSTRAP_KEY='<初始化密钥>' \
FG_OPERATOR_PASSWORD='<operator 口令>' \
FG_SIMULATOR_TOKEN='<模拟器令牌>' \
.venv/bin/python -m pytest python/tests/test_live_api.py -q
```

## 已验证主链

- root 初始化、唯一 root、root 登录与 `/api/me`
- 4 路模拟 RTSP、设备发现与频道列表
- HLS 实时预览
- 模拟事件 → 险情 → MP4 证据 → 下载
- Agent 只读上下文、态势报告和风险引用
- 运维 CPU/内存/磁盘/模块健康
- root 逐用户权限授权、撤销和场所范围
- 证据查看与导出权限分离
- Linux Unix Domain Socket IPC 与进程组回收

Ubuntu 26.04.1 实机完整主链测试结果：

```text
1 passed in 53.64s
```

详细结果见 `docs/testing/验收报告.md`，已知风险见 `docs/testing/已知问题.md`。

## 许可

项目自有源码使用根目录 MIT 许可。`fg-media` 链接 Ubuntu 系统 shared libav；FFmpeg/libav、Qt、OpenSSL 等第三方组件按各自许可证处理。正式发行或重新打包前必须复核最终分发组合，并随附许可证、版本、来源和需要时的对应源码获取方式；具体记录见 `THIRD_PARTY_NOTICES.md`。
