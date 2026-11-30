# Python Layer

## 当前定位：非产品测试工具层

产品后端主体为纯 C++ 七进程。Python 不属于正式启动脚本、产品进程树、浏览器 HTTP/WebSocket 入口或应用网络路径，只保留模拟器、黑盒测试和开发验证工具。旧 Gateway/launcher 文件仅作为历史回归材料，不得被文档描述为当前产品入口。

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

工具边界同样有效：Python 测试工具不得打开产品 SQLite、读取产品媒体/证据目录、调用产品 FFmpeg CLI 主路径或直接接摄像头协议；需要造数时应通过 `fg-core` 黑盒 API 或独立模拟器完成。

## Python 保留范围

Python 只保留：

- RTSP/ONVIF/GB28181/事件模拟器。
- HTTP/WebSocket/HLS/证据黑盒测试。
- 负载和安全测试工具。
- 开发期数据构造和诊断脚本。

Python 不得由 `factoryguard-supervisor` 启动，不得出现在 v2 正式进程树、启动脚本或产品网络路径中。

## Python 工具检查命令

```bash
cd /home/fgdev/workspace/FactoryGuard/python
../.venv/bin/python -m ruff check .
../.venv/bin/python -m mypy app launcher.py
../.venv/bin/python -m pytest -q
```

依赖版本与许可证见 `THIRD_PARTY_NOTICES.md`。这些 Python 依赖属于测试和工具依赖，不是产品运行时依赖。
