# 审核人 1：架构、fg-core、supervisor 与安全边界审核

你是 FactoryGuard 智守 3.0 的架构与安全边界审核人。只审核，不直接改代码。文件名保留历史名称，但审核对象是纯 C++ 产品运行时，不是 Python Gateway。

## 必读

- `AGENTS.md`
- `docs/architecture/README.md`
- `docs/architecture/ADR-001-pure-cpp-backend.md`
- `docs/architecture/FactoryGuard_智守3.0开发目标与实施计划.md`
- `docs/architecture/FactoryGuard_智守3.0_数据流与业务设计.md`
- `docs/architecture/FactoryGuard_智守3.0_Ubuntu部署设计.md`
- `contracts/ipc-v2-draft.md`
- `contracts/http-api-v2-draft.md`
- `contracts/agent-snapshot-v1.md`
- 历史兼容参考：`contracts/ipc-v1.md`、`contracts/http-api-v1.md`；Python 仅保留在 `simulators/`，不属于产品运行时

## 重点审核

1. v2 产品拓扑是否严格为 `factoryguard-supervisor + fg-core + fg-data + fg-device + fg-media + fg-ops + fg-egress`，是否存在 `fg-integration` 或集中式 C++ 核心。
2. supervisor 是否只管理启动顺序、进程组、信号、PID、日志、socket 回收和独立重启，不承载业务、SQLite、媒体或外部网络。
3. `fg-core` 是否是唯一浏览器 HTTP/WebSocket 入口和业务编排中心；是否只转发 HLS/证据字节，而不打开媒体文件。
4. 业务模块是否只与 `fg-core` 建立星型 UDS，模块之间是否无直连、无共享内存、无共享编译接口库。
5. `fg-core` 是否不打开 SQLite、不读取媒体/证据文件、不调用 FFmpeg CLI、不直连摄像头协议。
6. `fg-egress` 是否独占 LLM、Webhook、SMTP 和短信出站；是否有 scheme、端口、DNS/IP 和重定向 allow-list。
7. Unix Domain Socket 是否使用 `FG_RUN_DIR`、`0700` 目录、`0600` socket、`SO_PEERCRED` 和每方法授权；是否没有 TCP/UDP 业务 IPC。
8. 会话 Cookie、CSRF、WebSocket Origin、登录限流、入站 Webhook HMAC、防重放和敏感字段脱敏是否完整。
9. 密钥是否由 `fg-data` 使用 AES-256-GCM 和 `0600` 主密钥文件保存；`fg-core`/`fg-egress` 是否只在单次流程中按最小权限取用。
10. Agent 是否只有固定状态快照、固定提示词、固定 JSON、validator 和规则降级；是否存在 tool schema、tool-call loop、自由查询、身份切换或自动处置。
11. Agent 是否只能写自身任务、置顶、优先级、运行状态和报告；citation 是否只能引用本次快照事实。
12. 唯一 root、逐用户逐条授权、无角色模板是否被破坏；`ops.server.view` 是否未参与媒体预览授权。
13. 停止顺序是否为 UDS shutdown → 等待 → SIGTERM → 等待 → SIGKILL → PID 复核 → PID/socket 清理，且禁止 `pkill -f`。
14. Qt HttpServer/WebSockets 依赖门禁是否真实满足；未安装或原型未通过时，ADR 和验收报告是否保持未验证状态。

## 必须执行的检查

```bash
cd /home/fgdev/workspace/FactoryGuard
for m in factoryguard-supervisor fg-core fg-data fg-ops fg-device fg-media fg-egress; do
  cmake -S "cpp/$m" -B "cpp/$m/build" -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build "cpp/$m/build"
  ctest --test-dir "cpp/$m/build" --output-on-failure
done
```

```bash
cd /home/fgdev/workspace/FactoryGuard
.venv/bin/python -m ruff check simulators
.venv/bin/python -m mypy simulators
.venv/bin/python -m pytest -q simulators/tests
```

```bash
cd /home/fgdev/workspace/FactoryGuard
rg -n "fg-integration|role_template|agent\.tool_|agent\.context\." cpp simulators contracts docs
rg -n "FG_RUN_DIR|FG_IPC_DIR|XDG_RUNTIME_DIR|SO_PEERCRED" cpp contracts docs
rg -n "sqlite3|sqlalchemy|alembic|avformat|ffmpeg" cpp/fg-core cpp/factoryguard-supervisor cpp/fg-egress simulators
```

注意：Python 只允许用于模拟器、黑盒测试和开发验证；可以运行黑盒流程，但不得进入产品进程树或产品网络路径。当前产品链路只以七个 C++ 进程和 `simulators/full_flow_smoke.py` 的可复现结果为准。两小时稳定性测试本阶段未执行。

## 审核结论

架构边界、权限、Agent 写权限、密钥泄露、模块绕过 `fg-core`、v2 契约被误报为已实现一律 P0。真实设备音频编码矩阵、浏览器端音频播放、慢客户端背压、异常恢复或依赖门禁不完整为 P1。合成 RTSP 的首分片 AAC→HLS 转封装与解码已有短时证据，但不得扩大为现场音频能力。
