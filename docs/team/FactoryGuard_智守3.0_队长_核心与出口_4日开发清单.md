# FactoryGuard 智守 3.0 四日开发任务书｜队长（supervisor / fg-core / fg-egress）

> 文档版本：V2.0
> 修订日期：2026-11-30
> 平台基线：Ubuntu 26.04.1 x64，原生 GCC/G++、Qt 6 和系统 libav
> 当前事实：七进程 C++ 主体已建立；fg-core 业务路由、权限化 WS 和正式生命周期为 PARTIAL

## 1. 结果定义

负责总分结构中的生命周期、浏览器入口、业务编排和外部网络出口：

```text
factoryguard-supervisor
├── fg-core
└── fg-egress
```

`fg-core` 只编排和代理，不打开 SQLite、不读取媒体文件、不接摄像头协议。`fg-egress` 只做受 allow-list 限制的外部请求，不读取业务数据库或媒体文件。

## 2. P0 范围

### supervisor

- 独立 CMake、进程入口、doctor、UDS 管理面和 CTest。
- 按 manifest 启动子进程，记录 PID、状态、日志和重启次数。
- 每个子进程独立进程组；停止顺序为 shutdown → TERM → KILL → 复核。
- 只提供生命周期方法，不代理业务请求。

### fg-core

- 唯一浏览器 HTTP/WebSocket 入口和业务编排中心。
- 实现 IPC v2 客户端、请求超时、取消和二进制 transfer。
- 代理 HLS 与证据字节，不拼接本地媒体路径。
- 维护会话、权限缓存、CSRF、WebSocket 鉴权。
- 构建 Agent 固定快照并调用 `fg-egress`，验证固定 JSON 报告。
- LLM 失败时规则降级，不进入 tool-call 或自主查询。

### fg-egress

- 独立 CMake、doctor 和 UDS v2 服务端。
- LLM、Webhook、SMTP、短信统一出口。
- 目标 URL 必须匹配部署时 allow-list，不接受任意代理。
- 限制超时、响应体大小、重定向和敏感错误回显。
- 不在日志中打印 Authorization、API key、邮件正文或完整 URL 查询参数。

## 3. 依赖和边界

| 依赖 | 允许 | 禁止 |
| --- | --- | --- |
| Qt 6 | Core、Network、HttpServer、WebSockets | 私有 Qt 二进制目录 |
| OpenSSL | 协议校验和必要加密 | 在 core/egress 保存长期密钥 |
| SQLite | 无 | `fg-core`/supervisor/`fg-egress` 链接或打开 |
| libav | 无 | `fg-core` 读取媒体文件或调用 FFmpeg CLI |
| Python | 仅模拟器、黑盒测试、开发工具 | 产品启动脚本、产品进程树和产品网络路径 |

## 4. 标准构建

```bash
for m in factoryguard-supervisor fg-core fg-data fg-ops fg-device fg-media fg-egress; do
  cmake -S "cpp/$m" -B "cpp/$m/build" -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build "cpp/$m/build"
  ctest --test-dir "cpp/$m/build" --output-on-failure
done
```

沙箱禁止回环监听时，只对 `fg-core`、supervisor 和需要回环的 CTest 在审批后执行。

## 5. Agent 边界

Agent 不是自主代理：

```text
固定时间窗 -> 固定事实集 -> 固定快照 -> 固定提示词
          -> 固定 JSON -> validator -> LLM 或规则降级
```

不存在 tool schema、tool-call loop、动态上下文令牌、多轮对话、SQL、文件访问、设备控制或自动处置。Agent 只能写自身任务、置顶、优先级、运行状态和报告。

## 6. 验收

- 未登录 401；无权限 403；越权对象不可见。
- WebSocket 拒绝无会话连接和跨站 Origin。
- HLS/证据代理支持取消、背压、Range 和 HEAD。
- `fg-egress` 拒绝 allow-list 外目标。
- Agent 非法输出全部规则降级。
- 停止后无遗留 PID、进程组、socket、端口和 PID 文件。
- 不执行两小时压测和真实摄像头认证。
