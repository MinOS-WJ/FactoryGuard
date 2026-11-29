# Python Layer

Python 负责全部应用层网络：FastAPI/Uvicorn、WebSocket、HLS 代理、LLM、Webhook、SMTP、通知和跨模块编排。

```text
python/
  launcher.py
  app/
    main.py          Gateway、认证、HLS、险情、权限、Agent API
    ipc/client.py    Windows Named Pipe 客户端与二进制媒体帧
    services/manager.py  子进程、Job Object、doctor、独立重启
    network/security.py  HMAC 与 LLM 适配
    network/notify.py    Webhook / SMTP
    agent/runner.py      独立只读 Agent 进程
```

Python 不导入 SQLite、不读取媒体/证据文件、不调用 FFmpeg CLI 或设备协议。

启动：

```powershell
$env:FG_OPERATOR_PASSWORD='<local strong password>'
$env:FG_BOOTSTRAP_KEY_HASH='<SHA-256 of the 128-bit initialization key>'
$env:FG_SIMULATOR_TOKEN='<local test token>'
python launcher.py --launcher
```
