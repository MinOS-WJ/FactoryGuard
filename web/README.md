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

- `web/dist/` 由 `fg-core` 托管，支持 SPA fallback、HTTP keep-alive、Range 下载和 WebSocket。
- 前端只访问 `fg-core` 的 HTTP/WebSocket API，不访问 Python Gateway 或其他产品模块。
- 前端不直接访问任何 C++ 模块、Unix Domain Socket、SQLite、媒体目录或 RTSP 地址。
- Agent 页面只触发固定 `reportType + siteId` 报告，不提供 tool-call、自由数据源或自主查询控件。

菜单显示由 `/api/me` 的逐项权限决定，服务端仍做最终授权。当前 API 见 `contracts/http-api-v2-draft.md`。

## 界面与响应式

- 视觉采用工业化像素终端风格：浅色纸面、1px 硬边框、零圆角、方形状态灯、绿色高亮边和等宽数据；品牌、模块编码及关键数字使用随构建打包的 Silkscreen 像素字体，不依赖运行时外网字体。
- 桌面端（>1024px）使用固定侧栏；平板与手机（<=1024px）切换为抽屉导航，支持遮罩关闭、Escape 关闭和路由跳转后自动收起。
- 主要断点为 1320 / 1180 / 1024 / 768 / 560 / 380px；窄屏下统计卡、筛选区、表单、Agent 报告与预览频道自动重排，数据表在容器内部横向滚动，不产生页面级横向溢出。
