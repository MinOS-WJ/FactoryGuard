# FactoryGuard 智守 3.0 四日开发任务书｜前端（Vue 3）

> 文档版本：V2.0
> 修订日期：2026-11-30
> 平台基线：Ubuntu 原生 Node/npm，使用 `package-lock.json`
> 当前事实：前端只访问 `fg-core` 的 v2 HTTP/WebSocket 接口；未实现的 C++ 路由保持显式错误，不回退 Python 入口

## 1. 边界

- 浏览器只访问 `fg-core` 的 HTTP/WebSocket。
- 不访问 Unix Domain Socket、SQLite、媒体目录、设备地址或 C++ 进程。
- 不用角色名判断权限，只使用 `/api/me` 返回的逐项权限和场所范围。
- 按钮隐藏不是授权；所有 401/403 必须正确处理。
- Agent 页面只展示固定报告和 citations，不提供工具调用、自动执行或确认处置入口。

## 2. P0 页面

1. root 首次初始化和登录。
2. 总览、频道/预览、WebSocket 事件刷新。
3. 险情列表、详情、动作时间线和证据下载。
4. Agent 当前态势、findings、recommendations 和 citations。
5. root 用户列表、逐条权限、场所范围。
6. 运维状态和脱敏主机指标。
7. 统一加载、空状态、错误和会话过期处理。

## 3. HLS 和下载

- 使用 `fg-core` 返回的 playlist URL，不自行拼接媒体路径。
- HLS 失败时显示错误并允许重试，不无限创建实例。
- 证据下载必须尊重 403 和 404，不显示内部路径。
- 大文件下载和 Range 由浏览器/`fg-core` 处理，前端不读取本地文件。

## 4. Agent UI

只展示：

```text
snapshotId / riskLevel / summary / findings / recommendations / citations / generatedBy
```

当 `generatedBy=rules` 时明确显示“规则降级”，不得伪装为模型结论。前端不得提供“自动处置”“执行动作”或工具查询按钮。

## 5. 构建和验收

```bash
cd /home/fgdev/workspace/FactoryGuard/web
npm ci
npm run build
```

- 生产构建由 `fg-core` 静态托管后验证一次。
- 登录、4 路预览、一次险情、一次证据下载、一次权限保存、一次 Agent 规则报告。
- 不执行两小时浏览器观察；只做短时全流程验证。
- 不提交 `node_modules/`、`dist/` 之外的构建缓存或测试账号。
