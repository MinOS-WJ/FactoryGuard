# FactoryGuard 智守 3.0

FactoryGuard 智守 3.0 是面向 Windows 的 NVR、险情处置和安全态势平台。

当前仓库处于开发初始化阶段，目标是在四天内跑通以下主链：

```text
launcher
  → root 登录
  → 模拟设备/频道
  → HLS 实时预览
  → 模拟事件 → 险情
  → MP4 证据
  → 服务器运维状态
  → Agent 安全态势摘要
  → root 逐用户权限配置
```

## 架构摘要

- Python：全部应用层网络、前端网关、业务编排、Agent、LLM、Webhook、SMTP 和短信。
- C++：4 个独立模块，负责重但边界清晰的 IO。
  - `fg-device`：摄像头设备面协议和控制
  - `fg-media`：RTSP/RTP、libav、录像、HLS、MP4 证据
  - `fg-data`：唯一 SQLite 模块
  - `fg-ops`：主机指标、模块健康和阈值判断
- Python 与 C++ 使用独立 Windows Named Pipe，不使用网络端口承载模块 IPC。
- C++ 模块之间不直接调用，跨模块流程由 Python 编排。
- SQLite 只允许 `fg-data` 打开。
- Agent 只读业务事实，只能写自身任务、置顶、优先级、运行状态和报告。

## 仓库结构

```text
docs/           设计文档、任务书、提示词和审核清单
contracts/      IPC、HTTP API、错误码等冻结契约
python/         Python Gateway、业务编排、Agent
cpp/fg-device/  设备协议模块
cpp/fg-media/   媒体、libav、HLS、证据模块
cpp/fg-data/    唯一 SQLite 模块
cpp/fg-ops/     运维观测模块
web/            Vue 3 控制台
simulators/     外部 Python 设备/媒体/事件模拟器
config/         非敏感配置样例
data/           运行时数据库目录，不提交 DB 文件
logs/           运行日志目录
reference/      2.0 旧资料，不提交 Git
vendor/         外部依赖下载目录，不提交大包
```

## 开始开发

1. 阅读根目录 [AGENTS.md](AGENTS.md)。
2. 阅读 `docs/architecture/` 中的开发计划和数据设计。
3. 检查 Python 依赖：

```powershell
& 'C:\Users\13871\miniconda3\envs\factoryguard\python.exe' -c "import fastapi,uvicorn,pydantic,httpx,websockets,win32pipe; print('python-deps-ok')"
```

4. FFmpeg 已解压在 `cpp/fg-media/ffmpeg/`，SQLite 源码已放在 `cpp/fg-data/third_party/sqlite/`。
5. 使用 `docs/prompts/00_CODEX总任务.md` 作为 Codex 开发入口。
6. 四个审核人按照 `docs/reviews/` 下的清单审核 PR。

## Git 分支

- `master`：稳定演示版本。
- `develop`：日常集成分支。
- `feat/<scope>`、`fix/<scope>`、`docs/<scope>`：短分支。
- 禁止直接向 `master` 推送。
- D4 从 `develop` 创建 `release/4day-demo`，验收后合入 `master`。

## 重要约束

- 不提交 FFmpeg 压缩包、解压目录、数据库、录像、证据、日志或任何密钥。
- 不提交 `reference/` 和 `vendor/downloads/` 内容。
- 所有 LLM/Webhook/SMTP 密钥由 `fg-data` 加密保存，Python 只能单次临时取用。
- 所有权限由唯一应用 root 逐用户、逐条授权，不建立角色模板。
- 四天目标是可运行主链，不包含真实摄像头全兼容认证和正式 NSIS 安装包。
