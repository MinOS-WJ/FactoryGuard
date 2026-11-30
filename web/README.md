# FactoryGuard Web Console

Vue 3 + TypeScript + Vite 控制台，包含安全总览、HLS 预览、险情与证据、固定 Agent 报告、运维、逐用户权限和 root 设置页面。

## 构建

```bash
node --version
npm --version
npm ci
npm run build
```

## 服务归属

- v1：`web/dist/` 由 Python FastAPI 托管。
- v2 目标：`web/dist/` 由 `fg-core` 托管，支持 SPA fallback、HTTP keep-alive、Range 下载和 WebSocket。
- 前端只访问 `fg-core` 的 HTTP/WebSocket API。
- 前端不直接访问任何 C++ 模块、Unix Domain Socket、SQLite、媒体目录或 RTSP 地址。
- Agent 页面只触发固定 `reportType + siteId` 报告，不提供 tool-call、自由数据源或自主查询控件。

菜单显示由 `/api/me` 的逐项权限决定，服务端仍做最终授权。v2 API 见 `contracts/http-api-v2-draft.md`。
