# Python Layer

Python 负责：

- FastAPI/Uvicorn 网关
- REST、WebSocket、HLS 代理
- 认证会话和权限流程
- 跨 C++ 模块编排
- LLM、Webhook、SMTP、短信
- Agent 独立进程

Python 不直接访问 SQLite、媒体文件、FFmpeg 或摄像头协议。

推荐目录：

```text
python/
  launcher.py
  app/
    main.py
    ipc/
    network/
    services/
    routes/
    agent/
```

D1 需建立最小可启动骨架。
