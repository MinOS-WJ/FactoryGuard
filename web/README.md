# FactoryGuard Web Console

Vue 3 + TypeScript + Vite 控制台。

## 构建

```powershell
$nodeDir='C:\Users\13871\Desktop\FG3.0\.tools\node\node-v24.22.3-win-x64'
$env:PATH="$nodeDir;$env:PATH"
npm ci
npm run build
```

`web/dist/` 由 FastAPI 托管。路由支持直接刷新 `/login`、`/preview` 等路径。

前端只访问 Python API；不直接访问 C++、Named Pipe、SQLite、媒体文件或 RTSP 地址。菜单显示由 `/api/me` 的逐项权限决定，服务端仍做最终授权。
