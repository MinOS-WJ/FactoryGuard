# Simulators

外部测试工具，不属于产品安装包或正式 supervisor 进程树。

## 工具


- `chemical_plant_sim.py`：外部 Demo 数据注入器与签名 Ingress 模拟器。声明式配置位于 `demo_profile.py`，只调用公开 HTTP API，依次创建 9 个 SourceType、16 个 Source/67 个测点、14 条 RiskRule，导入 4 路摄像机名称/区域与 20 条带备注的设备关系，批量注入 12 个历史时点（192 条签名消息），并建立一个与异常链一致的演示险情。它不打开 SQLite、不调用内部 IPC、不增加产品注入口，也不打印 Source Secret；命名空间非空时默认拒绝并提示使用干净数据目录，不自动轮换既有凭据。支持 `--setup-only`、`--verify-only`、`--scenario mixed|normal`、`--history-points`、`--history-step-seconds`、`--duration` 和 `--interval`。
- `rtsp_source.py`：MediaMTX/FFmpeg 推流运行时，默认读取 `test/fixtures/videos/` 下的 MP4/MOV/MKV，不足 4 路时循环复用；没有素材时退回 testsrc2 合成画面，可用 `--synthetic` 强制合成源。
- `rtsp_cli.py`：图形化启动入口。直接运行会打开控制窗口，可选择 1-4 路通道并启动/停止推流；加 `--headless` 时作为测试运行时。
- `stability_test.py`：创建 4 路 HLS、触发一次事件切片、每 30 秒记录健康/媒体/进程指标，输出 `logs/stability-*`。本轮未执行两小时压测。
- `event_control_sim.py`：向运行中的 fg-core 发送模拟设备事件。
- `phase1_blackbox.py`：八进程 Phase 1 黑盒验收，覆盖 SourceType/Source/凭据/健康、Ingress 正负向、合法重试、幂等冲突、并发同 `messageId`、批量部分成功、限流 429、Discovery 候选、Provider Secret 单次租约和 Secret/签名泄漏扫描。
- `full_flow_smoke.py`：八进程纯 C++ 短时全流程验收，启动 4 路合成 RTSP，验证登录、HLS 首分片 H.264+AAC 与 AAC 实际解码、事件、险情、视频 MP4 证据、权限、WebSocket、Agent、integrity/backup 和停止回收。

MediaMTX 是独立 Linux x86_64 可执行程序，不是 Python 库。FFmpeg 默认使用系统 `/usr/bin/ffmpeg`，可用 `FG_FFMPEG` 覆盖；FFmpeg CLI 只用于测试源，产品媒体路径由 `fg-media` 直接链接系统 libav。MediaMTX 可用 `FG_MEDIAMTX` 指定。

## 合成测试录像

没有真实摄像头或真实素材不能进入开发环境时，可生成不包含隐私和版权风险的合成监控录像：

```bash
./test/simulators/generate_test_videos.sh
```

脚本默认在已被 Git 忽略的 `test/fixtures/videos/` 下生成四种 40 秒测试素材：两组不同帧率的 1080p H.264+AAC、1440p H.265 无音频和 720p H.264+G.711 A-law 录像，并写入 `SHA256SUMS`。画面使用用户提供的《超高清晰度电视综合测试图》PDF 中提取的 GY/T 413 标准测试图：1080p 和 720p 使用 4K 图，1440p H.265 使用 8K 图。底图保留多波群、清晰度楔形、色块、肤色、彩条、亮度阶梯、斜波、圆和有效图像边框信号；脚本只做缩放，不叠加频谱、时间码或其他动态元素，编码使用固定 QP 抑制关键帧画面跳变，生成脚本执行冻结检测，音轨单独保留。可用 `--duration SECONDS` 和 `--output-dir DIR` 调整时长与输出位置。

AAC 与 G.711 音轨由 `test/simulators/generate_dongfanghong_audio.py` 在本地生成。按用户提供的印刷曲谱，东方红一号工程版本演奏前八小节：`5 5 6 | 2 - | 1 1 6̣ | 2 - | 5 5 | 6 1̇ 6 5 | 1 1 6̣ | 2 -`，共 16 拍；以 48 BPM 演奏时每遍 20 秒，连续播放两遍，只保留曲子部分，不添加末尾遥测或额外电音。旋律使用 5、6、1、2 四个音级及低音 6、高音 1 两个八度变化，恰好覆盖六路独立音源。中音 1 固定为 698.473 Hz，中音 2 约为 784.010 Hz，中音 6 约为 1174.688 Hz，低音 6 约为 587.343 Hz，高音 1 为 1396.946 Hz，颤音频率取资料给出的 3.5–3.9 Hz 区间。每个音符用六路谐波分量、金属泛音、二次谐波和轻微电路饱和模拟铝板琴式机器音色；这六路是软件合成分量，不冒充飞行硬件的六路独立音源振荡器。不包含现成录音或网络素材，是用于媒体测试的参数化模拟，不是原始卫星录音复刻。完整音轨保留为 `test/fixtures/videos/synthetic-dongfanghong-electronic.wav`，并生成 `test/fixtures/videos/previews/dongfanghong-uhd-chart-preview.mp4` 试听预览和 `test/fixtures/videos/previews/dongfanghong-uhd-chart-frame.png` 静帧。

现有 `rtsp_source.py` 会把输入统一转码成 720p H.264+AAC 后推流，因此这些素材首先用于验证输入解码、运动画面、HLS、事件切片和证据录像。H.265、G.711 是否被产品直接正确接入，需要后续增加保留原始编码的模拟推流模式后单独验证。

## 依赖

- Python 3.14.10，由 `test/.python-version`、`test/toolchains.lock` 和 `test/runtime/python/` 便携运行时固定。
- 测试依赖由 `test/requirements-test.lock` 完整固定；直接依赖清单为 `test/requirements-test.txt`。
- 系统 FFmpeg（需启用 libx264/libx265/AAC/PCM A-law 编码器）与 Linux MediaMTX 可执行文件。
- 八个 C++ 工程默认构建到 `test/build/linux/<module>/`，Vue 已生成 `web/dist/`。

## 八进程短时全流程

先完成构建与前端产物：

```bash
cd /home/fgdev/workspace/FactoryGuard
./test/scripts/verify_linux.sh
```

再执行黑盒流程：

```bash
cd /home/fgdev/workspace/FactoryGuard
./test/scripts/setup_toolchain.sh
source test/scripts/activate_toolchain.sh
test/runtime/python-venv/bin/python test/simulators/full_flow_smoke.py
```

Phase 1 Source/Ingress 黑盒（需先完成八工程构建）：

```bash
test/runtime/python-venv/bin/python test/simulators/phase1_blackbox.py --bin-root /tmp/fg31-bins
```

默认 full-flow 包含约 50 秒证据预录，通常需要约 1.5-3 分钟；成功输出包含 incident、evidence、Agent report 和 backup ID。可用 `--pre-roll-seconds`、`--hls-timeout-seconds`、`--evidence-timeout-seconds` 调整测试窗口，用 `--json` 输出机器可读摘要。

该脚本使用临时数据目录、随机端口和运行时生成的秘密，不会把数据库、密钥、媒体或证据写入仓库。它验证合成源短时音视频转封装、业务主链和正常停止回收，不覆盖两小时稳定性、真实摄像头、真实设备音频编码矩阵、浏览器实际播放、磁盘满、UDS 半关闭或慢客户端背压。

## 图形化使用

在 Linux 开发环境中运行：

```bash
test/runtime/python-venv/bin/python test/simulators/rtsp_cli.py
```

Linux 下需要 `python3-tk` 和 `xdg-utils`；日志目录通过 `xdg-open` 打开。

- 选择通道数。
- 点击“启动推流”后访问 `rtsp://127.0.0.1:8554/ch1` 至 `/ch4`。
- 点击“停止推流”或关闭窗口会回收 MediaMTX 与 FFmpeg。
- 主程序已经运行时，推流运行时以 `--headless` 启动；不要重复启动独立工具，否则会提示 `8554` 端口占用。

## 外部 Demo 注入

演示注入不是产品入口，只用于本地检查和演示。它必须运行在全新的测试数据目录上，且只通过 `fg-core` 的公开 HTTP 路由实施；不要为它增加内部 IPC、SQLite 直连或隐藏产品 API。

```bash
export FG_ROOT_PASSWORD=<演示 root 密码>
test/runtime/python-venv/bin/python test/simulators/chemical_plant_sim.py \
  --base-url http://127.0.0.1:9998 \
  --history-points 12 --history-step-seconds 20 \
  --scenario mixed --setup-only --json
```

注入完成后可只读复核：

```bash
export FG_ROOT_PASSWORD=<演示 root 密码>
test/runtime/python-venv/bin/python test/simulators/chemical_plant_sim.py \
  --base-url http://127.0.0.1:9998 --history-points 12 --verify-only --json
```

当前 `chemical-park-v1` 基线包含 9 类 SourceType、16 个信息源、67 个测点、4 路摄像机、20 个节点、20 条带备注关系、14 条规则；历史序列最后一个时点落入同一反应釜异常链，可稳定形成 H2S、釜温/釜压、管廊压力/pH 和压缩机振动的关联触发。演示源在 `mixed` 模式下还会周期出现恢复段和装卸区网关离线段，便于检查 Source 健康、Agent 推断与自然问询。
