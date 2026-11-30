# FactoryGuard 智守 3.0 四日开发任务书｜队长（Python / Agent / 应用网络）

> 文档版本：V1.2
> 编写日期：2026-11-28
> 执行周期：2026-11-28 至 2026-12-01（D1～D4）
> 工作目录：`C:\Users\13871\Desktop\FG3.0`
> 上游依据：`FactoryGuard_智守3.0开发目标与实施计划.md` V3.3、`FactoryGuard_智守3.0_数据流与业务设计.md` V2.2
> 角色定位：Python 大头、应用层网络、接口冻结、跨模块集成和 Agent

## 1. 四天结果定义

四天不是完成全部产品和最终安装包，而是完成一条可演示、可重复启动的安全业务主链：

```text
launcher 启动
  → root 登录
  → 查看模拟频道
  → HLS 实时预览
  → 模拟事件生成险情
  → 生成并下载 MP4 证据
  → 值班端查看服务器状态
  → Agent 生成当前态势摘要
  → root 逐项调整用户权限
```

D2 12:00 前必须跑通最小链路：登录、频道、HLS、`/health`。
D4 结束前必须完成 4 路模拟源连续 2 小时稳定性测试和完整演示。

## 2. 优先级和冻结范围

### P0 必须完成

- launcher 手动启动 Python，开通 Linux 进程组 清理子进程。
- 模块管理器按清单启动 Agent 和 4 个 C++ 模块，读取 `doctor`，支持单模块重启。
- FastAPI 提供登录、当前用户、频道、HLS、险情、证据下载、Agent 摘要、运维状态 API。
- Python 与 C++ 全部走 Unix Domain Socket，不直接访问 SQLite、媒体文件和 FFmpeg。
- `fg-data` 是唯一数据库模块；Python 不引入 SQLite、SQLAlchemy 或 Alembic。
- Agent 只调用 6 个只读 C++ Tool API，自身任务/置顶可写但严格校验。
- Python 是全部应用层网络的唯一执行者：浏览器 HTTP/WebSocket、HLS 代理、LLM、Webhook、SMTP 和短信。
- 前端静态资源由 FastAPI 托管；开发期可用 Vite 代理。

### P1 应该完成

- WebSocket 业务事件推送。
- Agent 规则降级、引用、报告持久化。
- 告警确认、审计查询、权限勾选页面 API。
- OpenAI Responses 和 Chat Completions 兼容模式切换。

### P2 主动延期

- 复杂日报、班次长文、SOP 知识库。
- 多智能体、自动处置、动作确认单。
- 正式 NSIS 安装包、完整离线打包。
- 真实摄像头兼容认证。
- 额外数据库迁移工具。

## 3. 开发环境要求

### 3.1 Python 环境

```text
解释器：C:\Users\13871\miniconda3\envs\factoryguard\python.exe
版本：Python 3.13.16
```

当前环境已安装：pytest、PyInstaller、numpy、onnxruntime、scipy、scikit-learn、PySide6。
当前缺少：fastapi、uvicorn、pydantic、httpx、websockets、aiosmtplib、ruff、mypy、pywin32、pytest-asyncio。

建议安装：

```powershell
& 'C:\Users\13871\miniconda3\envs\factoryguard\python.exe' -m pip install fastapi "uvicorn[standard]" pydantic httpx websockets aiosmtplib pywin32 pytest-asyncio ruff mypy
```

安装后必须生成本地锁定文件：

```powershell
& 'C:\Users\13871\miniconda3\envs\factoryguard\python.exe' -m pip freeze | Set-Content -Encoding utf8 requirements.lock
```

环境检查：

```powershell
& 'C:\Users\13871\miniconda3\envs\factoryguard\python.exe' -c "import fastapi,uvicorn,pydantic,httpx,websockets,win32pipe; print('python-deps-ok')"
```

发布验证必须使用干净环境；PySide6、ONNX、SciPy、scikit-learn 不作为 3.0 运行时依赖，PyInstaller 打包时排除。

### 3.2 C++ 工具链（用于总集成和验证 C++ 模块）

```text
CMake：C:\Qt\Tools\CMake_64\bin\cmake.exe，3.30.5
Ninja：C:\Qt\Tools\Ninja\ninja.exe，1.12.1
GCC：C:\Qt\Tools\mingw1310_64\bin\g++.exe，13.1.0
Qt：C:\Qt\6.8.3\mingw_64，Qt 6.8.3
标准：C++20
```

建议使用 Qt Core/Network 加快 JSON、Unix Domain Socket 和 HTTP 开发，但不创建共享封装库。
环境变量：

```powershell
$env:CMAKE_PREFIX_PATH='C:\Qt\6.8.3\mingw_64'
$env:PATH='C:\Qt\6.8.3\mingw_64\bin;C:\Qt\Tools\mingw1310_64\bin;C:\Qt\Tools\Ninja;' + $env:PATH
```

### 3.3 目录所有权

| 目录 | 归属 | 说明 |
| --- | --- | --- |
| `python/` | 队长 | 业务网关、模块管理、Agent、任务调度 |
| `python/app/network/` | 队长 | LLM、Webhook、SMTP/短信和重试调度 |
| `contracts/` | 队长 | IPC、HTTP、错误码和 doctor 契约 |
| `cpp/fg-data/`、`cpp/fg-ops/` | C++ A | 不得由队长直接改写实现 |
| `cpp/fg-device/`、`cpp/fg-media/` | C++ B | 不得由队长直接改写实现 |
| `web/` | 前端成员 | 队长只提供 API 契约 |

## 4. 固定接口基线（D1 10:00 冻结）

### 4.1 Unix Domain Socket

| 模块 | Unix Domain Socket |
| --- | --- |
| `fg-device` | `${FG_IPC_DIR:-$XDG_RUNTIME_DIR/factoryguard}/factoryguard-device.sock` |
| `fg-media` | `${FG_IPC_DIR:-$XDG_RUNTIME_DIR/factoryguard}/factoryguard-media.sock` |
| `fg-data` | `${FG_IPC_DIR:-$XDG_RUNTIME_DIR/factoryguard}/factoryguard-data.sock` |
| `fg-ops` | `${FG_IPC_DIR:-$XDG_RUNTIME_DIR/factoryguard}/factoryguard-ops.sock` |

### 4.2 消息帧

```text
4 字节 little-endian 无符号长度 + UTF-8 JSON
控制消息最大 1 MiB；媒体字节走独立二进制帧
```

请求：

```json
{
  "jsonrpc": "2.0",
  "id": "uuid",
  "method": "doctor.get",
  "params": {},
  "meta": {
    "trace_id": "uuid",
    "schema_version": "1.0",
    "idempotency_key": "optional",
    "authz_version": 0
  }
}
```

成功响应：

```json
{"jsonrpc":"2.0","id":"uuid","result":{},"error":null}
```

错误响应：

```json
{"jsonrpc":"2.0","id":"uuid","result":null,"error":{"code":"FORBIDDEN","message":"...","retryable":false,"details":{}}}
```

### 4.3 每个模块必须实现

- `ping`
- `version.get`
- `doctor.get`
- `shutdown`

`doctor.get` 至少返回：

```json
{
  "module": "fg-data",
  "version": "0.1.0",
  "pid": 1234,
  "status": "READY",
  "started_at": "2026-11-28T09:00:00Z",
  "checks": [{"name":"sqlite","status":"OK","message":""}],
  "dependencies": [],
  "last_error": null,
  "capabilities": ["auth.login", "incident.list"]
}
```

状态枚举：`STARTING / READY / DEGRADED / FAILED / STOPPING`。
错误码：`BAD_REQUEST / UNAUTHORIZED / FORBIDDEN / NOT_FOUND / CONFLICT / TIMEOUT / UNAVAILABLE / INTERNAL`。

## 5. 四日工作清单

### D1：接口冻结与最小骨架

目标：中午前冻结契约，晚上前 launcher 能启动 Python、一个 C++ 模块并通过 `doctor`，Python 网络客户端骨架可测试。

- [ ] 09:00-10:00 与 C++ A/B、前端完成接口冻结会议。
- [ ] 建立 `contracts/ipc-v1.md`、`contracts/http-api-v1.md`、`contracts/error-codes.md`。
- [ ] 建立 `python/launcher.py`：手动启动 Python，不注册开机自启。
- [ ] Python 创建 Linux process groups，纳入 Agent 和全部 C++ 子进程。
- [ ] 建立 `python/app/main.py`、配置、日志、异常中间件和 `/health`。
- [ ] 实现 Python Unix Domain Socket 客户端：长度前缀、超时、重连、请求 ID。
- [ ] 建立模块管理器：启动、停止、重启、doctor 轮询、状态缓存。
- [ ] 建立 `python/app/network/`：httpx 客户端、重试/超时封装、Webhook HMAC 校验、通知渠道接口。
- [ ] 建立 LLM Provider 接口：Responses 和 Chat Completions 两种适配器，先用本地 mock 端点测试。
- [ ] 准备前端 API 契约和 mock JSON；D1 不等待所有 C++ 接口。
- [ ] 18:00 联调：launcher 启动，Python 读取两个模块 doctor，`/health` 返回 READY。

D1 验收：

- `python -m pytest` 基础 IPC 测试通过。
- Python 网络客户端可以对 mock HTTP 服务完成请求、超时、重试和 HMAC 验签测试。
- Python 崩溃或被终止后 Linux 进程组 清理测试通过。

### D2：登录、频道和 HLS 第一闭环

目标：12:00 前登录可用，18:00 前 1 个模拟频道 HLS 在浏览器可播放。

- [ ] 对接 `fg-data` 的 `auth.login / auth.validate / auth.logout`。
- [ ] 实现 HttpOnly Cookie、CSRF、登录失败限流。
- [ ] 实现 `/api/me`，返回用户、权限点、场所范围和 `authz_version`。
- [ ] 实现模块启动清单和 4 个模块的 doctor 汇总。
- [ ] 实现 `/api/channels`，只返回授权场所频道。
- [ ] 实现 `/api/channels/{id}/hls-session`、m3u8 和分片代理。
- [ ] 向 `fg-device` 请求 `media_stream_ticket`，再转交 `fg-media`。
- [ ] 实现浏览器 WebSocket `/ws/events` 骨架。
- [ ] Python LLM 适配器完成 Responses/Chat Completions 请求、响应归一化和错误分类。
- [ ] 从 `fg-data` 取用 Provider 配置和密钥；密钥只在请求调用栈内存在。
- [ ] 提供前端可用的 mock 数据兜底，但生产路径必须调用真实 IPC。

D2 验收：

- root 登录成功，未登录请求返回 401。
- 非授权频道返回 403。
- 1 路模拟频道 HLS 可播放，目标延迟 ≤ 15 秒。
- 4 个模块 doctor 可在 `/api/ops/status` 或管理接口中看到。

### D3：险情、证据、权限和 Agent

目标：完成“事件 → 险情 → 证据 → Agent 摘要”的业务闭环。

- [ ] 对接 `fg-data` 险情查询、创建、状态转换接口。
- [ ] 对接 `fg-media` 证据切片任务和 `fg-data` 证据状态更新。
- [ ] 实现证据下载接口：先取 `evidence_ticket`，再向 `fg-media` 流式读取。
- [ ] 实现 root 用户列表、权限目录、逐用户授权和场所范围 API。
- [ ] 实现权限缓存与 `authz_version` 失效。
- [ ] 实现 outbox 领取与 Python 派发器。
- [ ] 启动 Agent 子进程，实现 6 个只读工具的注册、调用和结果引用。
- [ ] 向每个 Tool 提供模块安装短期 `agent_context_token`，任务结束或权限变化时撤销。
- [ ] 实现 Agent 定时巡检、规则降级摘要、任务置顶写入和报告入库。
- [ ] 实现 `/api/agent/situation`、`/api/agent/reports`、`/api/agent/findings`。
- [ ] 实现 `/api/ops/status`、告警列表和告警确认。
- [ ] 实现 WebSocket 险情、证据、运维告警事件推送。

D3 验收：

- 模拟事件 60 秒内生成可下载 MP4。
- 低权限账号无法查看未授权险情、证据和服务器状态。
- Agent 能无人提问生成当前态势摘要，且无法调用任何业务写工具。
- Agent 只可更新自身任务、置顶、优先级和运行状态。

### D4：联调、加固和两小时测试

目标：10:00 功能冻结，12:00 开始全链路测试，14:00-16:00 执行 2 小时稳定性测试，17:00 演示。

- [ ] 修复跨模块接口、超时、重连、错误码和日志追踪问题。
- [ ] 校验 root 唯一、普通账号默认无权限、一般管理员不可授权。
- [ ] 校验 `ops.server.view` 不能替代 `media.preview.view`。
- [ ] 校验证据下载需要 `evidence.view + evidence.export`。
- [ ] 校验 Webhook HMAC、WebSocket 认证和 SQL 参数化边界。
- [ ] 执行 4 路模拟频道、1 路录像、1 路 HLS、1 次事件切片。
- [ ] 执行连续 2 小时稳定性测试，记录 CPU、内存、句柄、IPC 错误和重连次数。
- [ ] 准备演示脚本、测试报告、接口清单和已知问题清单。
- [ ] 只做基础 PyInstaller 冒烟，不在四天内投入正式 NSIS 打包。

D4 通过条件：

- 无进程崩溃、无数据库损坏、无不可恢复的 Unix Domain Socket 断链。
- 4 路模拟频道连续运行 2 小时。
- 险情、证据、权限、Agent、运维页面至少各完成一次真实操作。
- launcher 退出后子进程全部清理；再次人工启动可恢复。

## 6. 与其他角色的交付接口

| 依赖方 | 需要对方提供 | 最晚时间 | 阻塞处理 |
| --- | --- | --- | --- |
| C++ A | `auth.login/validate`、`/api/me` 数据、频道查询、险情、证据、权限、Agent 持久化、ops 数据 | D2 12:00 | 先用契约 mock，保持 IPC 客户端不改 |
| C++ A | `doctor.get` 和模块启动命令 | D1 18:00 | 模块管理器允许单模块失败并标记 DEGRADED |
| C++ B | `media_stream_ticket`、HLS session、MP4 证据流 | D2 18:00 | 先用本地 MP4 做前端联调 |
| C++ B | 模拟事件和控制信令 | D3 12:00 | 事件先用 Python 模拟器注入 `fg-data` |
| 前端 | 登录、频道、HLS、险情、权限、运维、Agent 页面 | D3 18:00 | 先用最小页面，不做像素级美化 |

## 7. 交付物

- `python/` 完整可启动源码。
- `python/app/network/` 网络客户端、LLM 适配器、Webhook 验签和通知渠道实现。
- launcher 启停脚本与模块清单。
- Agent 独立进程、6 个只读 Tool API 客户端、任务/报告持久化调用。
- OpenAPI JSON 或等价接口清单。
- 两小时稳定性测试记录。
- 已知问题与未完成项清单。

## 8. 个人验收命令

```powershell
# 1. 启动 Python 及子模块
& 'C:\Users\13871\miniconda3\envs\factoryguard\python.exe' -m python.launcher

# 2. 健康检查
Invoke-RestMethod http://127.0.0.1:9995/health

# 3. 登录
Invoke-RestMethod -Method Post http://127.0.0.1:9995/api/auth/login -Body '{"username":"root","password":"..."}' -ContentType 'application/json'

# 4. 查看频道
Invoke-RestMethod http://127.0.0.1:9995/api/channels

# 5. 运行 Python 测试
& 'C:\Users\13871\miniconda3\envs\factoryguard\python.exe' -m pytest
```

## 9. 四天纪律

- 不在 D3 之后增加新页面和新业务对象。
- 不把真实摄像头、复杂日报、正式安装包带入四天关键路径。
- 代码生成后必须接入真实接口并做一次错误路径测试。
- 所有接口变更必须在群内发布并更新 `contracts/`，否则视为未完成。
- 每天 18:00 前提交可启动版本；不可启动的代码不能进入集成目录。
