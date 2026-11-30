# FactoryGuard 智守 3.0

FactoryGuard 智守 3.0 是面向 Windows 10/11 和 Ubuntu 22.04/24.04/26.04 的 NVR、险情处置和安全态势平台。当前仓库已建立可运行的 4 天演示主链：

```text
launcher
  -> root 登录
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
- Python 与 C++ 只通过独立本机 IPC 通信：Windows 使用 Named Pipe，Ubuntu 使用受权限保护的 Unix Domain Socket；控制帧为 4 字节小端长度前缀 + UTF-8 JSON，媒体字节使用独立二进制帧。
- 只有 `fg-data` 打开 SQLite，并独占 `factoryguard.db` 与 `agent_scheduler.db`。
- `fg-media` 直接链接固定版 FFmpeg n9.0 shared libav，不使用 FFmpeg CLI 作为产品媒体主链路。
- Agent 只调用六个白名单只读工具；仅能写自身任务、置顶、优先级、运行状态和报告。
- 系统只有一个应用 root；非 root 账号默认无权限，逐用户、逐项授权，无角色模板。

## 目录

```text
contracts/       冻结的 IPC、HTTP、错误码与权限目录
cpp/fg-data/     唯一 SQLite 模块
cpp/fg-device/   设备票据、模拟事件、设备健康
cpp/fg-media/    RTSP、libav、HLS、录像缓存、MP4 证据
cpp/fg-ops/      主机指标、模块健康、阈值快照
python/          launcher、Gateway、Agent、网络适配
web/             Vue 3 + TypeScript + Vite 控制台
simulators/      外部 RTSP、事件与两小时稳定性脚本
docs/            架构、团队任务、审核清单与测试说明
```

## 环境

- Windows 10/11 x64、Ubuntu 22.04/24.04/26.04 x64（26.04.1 已完成实机验证）
- Windows：Python 3.13、Qt 6.8.3 MinGW、CMake/Ninja、固定 FFmpeg 包
- Ubuntu：Python 3.12+、Qt 6 Base/Network、系统 FFmpeg/libav、OpenSSL 3、CMake/Ninja
- SQLite 3.54.1 amalgamation：`cpp/fg-data/third_party/sqlite/`
- 前端：Windows 使用仓库内便携 Node 24；Ubuntu 使用系统 Node/npm。

开发环境启动前设置 operator 口令和初始化密钥；root 账号不再自动创建：

```powershell
$env:FG_OPERATOR_PASSWORD = '<选择强口令>'
$env:FG_BOOTSTRAP_KEY = '<32 位十六进制初始化密钥>'
$env:FG_BOOTSTRAP_KEY_HASH = '<该密钥的 SHA-256 十六进制值>'
$env:FG_SIMULATOR_TOKEN = '<本地随机测试令牌>'
```

root 不再预置，也不自动生成 root 密码。首次启动需要通过 `FG_BOOTSTRAP_KEY_HASH` 对应的 128 位密钥手工创建一个 root；其他账号由该 root 逐项授权。

## 构建

```powershell
$env:PATH='C:\Qt\6.8.3\mingw_64\bin;C:\Qt\Tools\mingw1310_64\bin;C:\Qt\Tools\Ninja;' + $env:PATH
$cmake='C:\Qt\Tools\CMake_64\bin\cmake.exe'

& $cmake -S cpp/fg-data   -B cpp/fg-data/build   -G Ninja -DCMAKE_PREFIX_PATH=C:/Qt/6.8.3/mingw_64
& $cmake -S cpp/fg-ops    -B cpp/fg-ops/build    -G Ninja -DCMAKE_PREFIX_PATH=C:/Qt/6.8.3/mingw_64
& $cmake -S cpp/fg-device -B cpp/fg-device/build -G Ninja -DCMAKE_PREFIX_PATH=C:/Qt/6.8.3/mingw_64
& $cmake -S cpp/fg-media  -B cpp/fg-media/build  -G Ninja -DCMAKE_PREFIX_PATH=C:/Qt/6.8.3/mingw_64 -DFFMPEG_ROOT=C:/Users/13871/Desktop/FG3.0/cpp/fg-media/ffmpeg

foreach ($m in 'fg-data','fg-ops','fg-device','fg-media') {
  & $cmake --build "cpp/$m/build"
  & 'C:\Qt\Tools\CMake_64\bin\ctest.exe' --test-dir "cpp/$m/build" --output-on-failure
}
```

前端构建：

```powershell
$nodeDir='C:\Users\13871\Desktop\FG3.0\.tools\node\node-v24.22.3-win-x64'
$env:PATH="$nodeDir;$env:PATH"
Push-Location web
& "$nodeDir\npm.cmd" ci
& "$nodeDir\npm.cmd" run build
Pop-Location
```

## 独立 testbuild 测试包

四个 C++ 模块均在各自目录下构建：`cpp/<module>/build`。根目录不再生成 `build/`。

组装独立测试目录：

```powershell
pwsh -File scripts/build_test_bundle.ps1
```

产物位于 `C:\Users\13871\Desktop\FG3.0\testbuild`：

```text
testbuild/
  app/              FactoryGuard 主程序单目录
  rtsp-simulator/   自动推流测试工具单目录
  INITIAL-ROOT-KEY.txt
  VERSION.json
```

直接双击 `testbuild\app\factoryguard.exe`。启动控制器会自动启动应用服务和推流工具，并提供“启动服务”“停止服务”“打开控制台”按钮。启动器可配置监听地址与端口；默认 `127.0.0.1:9995`，选择 `0.0.0.0` 后同一网络内的其他电脑可访问。首次启动需要在浏览器中输入 `INITIAL-ROOT-KEY.txt` 中的 128 位密钥，并创建唯一的 root 管理员；账号名称可自定义。

测试账号写入 `testbuild\app\data\test-credentials.txt`，不进入 Git。测试 LLM 非敏感配置在 `testbuild\app\config\test-provider.json`；API Key 通过系统设置保存到 `fg-data`：Windows 使用 DPAPI，Ubuntu 使用 AES-256-GCM 与 0600 主密钥文件。

## 启动

推荐演示入口：

```powershell
pwsh -File scripts/start_demo.ps1
```

脚本在缺少口令时交互式读取，不会把口令写入文件；随后启动 4 路模拟源和 launcher。模拟源依赖位于 `.tools/mediamtx/`，仅用于外部测试，不属于产品依赖。若存在 `videos-for-test/`，模拟器会优先使用其中的真实监控录像，并循环补齐 4 路。

独立图形化推流工具：

```powershell
# 先停止 testbuild/app/factoryguard.exe，再双击
testbuild/rtsp-simulator/rtsp-simulator.exe
```

界面可选择 1-4 路通道并控制启动/停止。主程序启动器会自动以 `--headless` 方式启动推流工具，因此主程序运行时不要重复双击独立工具；独立工具会提示 `8554` 端口占用。

root 登录后可从“系统设置”页面配置 LLM Provider、重启独立模块、检查数据库完整性并执行在线备份；“Agent 对话”页面提供带权限裁剪的只读聊天。

```powershell
# 终端 1：4 路 RTSP 模拟源
& 'C:\Users\13871\miniconda3\envs\factoryguard\python.exe' simulators/rtsp_source.py --channels 4 --duration 8100

# 终端 2：launcher + Python Gateway + Agent + 4 个 C++ 模块
& 'C:\Users\13871\miniconda3\envs\factoryguard\python.exe' python/launcher.py
```

打开 `http://127.0.0.1:9995/`。前端生产资源由 FastAPI 托管，不依赖 Vite dev server。`

## 测试

全量非实时验证：

```powershell
pwsh -File scripts/verify.ps1
```

分项命令：

```powershell
$env:FG_ROOT_USERNAME='admin'
$env:FG_ROOT_PASSWORD='<本地 root 口令>'
$env:FG_BOOTSTRAP_KEY='<32 位十六进制初始化密钥>'
$env:FG_OPERATOR_PASSWORD='<本地 operator 口令>'
$env:FG_SIMULATOR_TOKEN='<本地测试令牌>'

# 单元测试
& 'C:\Users\13871\miniconda3\envs\factoryguard\python.exe' -m pytest python/tests -q

# 运行中主链测试
$env:FG_RUN_LIVE='1'
& 'C:\Users\13871\miniconda3\envs\factoryguard\python.exe' -m pytest python/tests -q

# 两小时稳定性，输出 logs/stability-*.jsonl 与报告 JSON
& 'C:\Users\13871\miniconda3\envs\factoryguard\python.exe' simulators/stability_test.py --hours 2 --interval 30
```

## 已验证主链

- root 登录与 `/api/me`。
- 未登录返回 401；无权限访问返回 403。
- 设备发现与 4 路频道列表、HLS 预览。
- 模拟事件 → 险情 → SQLite Outbox → MP4 证据 → 下载。
- SHA-256 与证据文件大小返回。
- Agent 自动巡检、只读上下文令牌、报告、风险发现与态势摘要发布。
- 运维 CPU/内存/磁盘/模块健康。
- root 逐用户权限授权、撤销和场所范围；root 只能通过首次初始化密钥创建。
- 证据查看与导出权限分离。
- `fg-data` 两个数据库的 `integrity_check` 和在线备份。

详细结果见 `docs/testing/验收报告.md`，已知风险见 `docs/testing/已知问题.md`。

## Ubuntu 构建与测试包

安装基础依赖：

```bash
sudo apt update
sudo apt install -y build-essential cmake ninja-build pkg-config \
  qt6-base-dev libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libswresample-dev \
  libssl-dev python3 python3-pip nodejs npm curl ffmpeg
```

构建 Ubuntu 测试目录：

```bash
export MEDIAMTX_BIN=/path/to/mediamtx-linux-x86_64
export FFMPEG_BIN=/usr/bin/ffmpeg
bash scripts/build_test_bundle_linux.sh
```

产物位于 `testbuild-linux/`：

```bash
cd testbuild-linux
./start.sh
./stop.sh
```

Linux 本地 IPC 使用 `$XDG_RUNTIME_DIR/factoryguard/` 或 `/tmp/factoryguard-$UID/` 下的 Unix Domain Socket。Ubuntu 26.04.1 已完成四模块编译、Python/前端构建、root 初始化、设备发现、HLS、险情/MP4 取证、Agent 和运维接口主链验证。跨平台设计细节见 `docs/architecture/FactoryGuard_智守3.0_跨平台部署设计.md`。

## 许可

项目自有源码使用根目录 MIT 许可。`fg-media` 直接链接并随二进制分发 GPL shared FFmpeg 时，相关分发部分按 GPL/version3 合规；第三方清单见 `THIRD_PARTY_NOTICES.md`。
