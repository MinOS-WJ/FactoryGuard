# Python Layer

## 当前定位：v1 过渡实现

Python 当前承载 v1 FastAPI/Uvicorn、WebSocket、HLS 代理、LLM、Webhook、SMTP 和模块编排。Agent 已使用固定快照、固定提示词、固定 JSON 报告、validator 和规则降级，不再提供 tool-call 或自主查询入口。

```text
python/
  launcher.py
  app/
    main.py          v1 Gateway、认证、HLS、险情、权限、Agent API
    ipc/client.py    Unix Domain Socket 客户端与媒体帧
    services/manager.py  v1 子进程、Linux 进程组、doctor、独立重启
    network/security.py  HMAC 与 LLM 适配
    network/notify.py    v1 Webhook / SMTP
    agent/runner.py      v1 固定快照 Agent、validator 和规则降级
```

v1 边界仍然有效：Python 不导入 SQLite、不读取媒体/证据文件、不调用 FFmpeg CLI、不直接接摄像头协议。但 v1 不符合 v2 纯 C++ 目标，不能作为最终产品运行时。

## v2 目标：测试工具

迁移完成后，Python 只保留：

- RTSP/ONVIF/GB28181/事件模拟器。
- HTTP/WebSocket/HLS/证据黑盒测试。
- 负载和安全测试工具。
- 开发期数据构造和诊断脚本。

Python 不得由 `factoryguard-supervisor` 启动，不得出现在 v2 正式进程树、启动脚本或产品网络路径中。

## v1 检查命令

```bash
cd /home/fgdev/workspace/FactoryGuard/python
../.venv/bin/python -m ruff check .
../.venv/bin/python -m mypy app launcher.py
../.venv/bin/python -m pytest -q
```

依赖版本与许可证见 `THIRD_PARTY_NOTICES.md`。这些 Python 依赖属于 v1 过渡依赖，不是 v2 产品依赖。
