# FactoryGuard 前端 E2E 测试

前端浏览器测试使用 Playwright Chromium，驱动真实 Vue 生产构建和真实七进程运行时，不使用 mock 后端。Playwright、Node.js 和浏览器缓存只存在于项目开发环境，不进入 `.deb` 或产品进程树。

## 1. 工具链

- Node.js `26.14.0` Lithium LTS、npm `11.21.3`。
- `@playwright/test` `1.65.2`。
- Chromium 安装在 `.tools/playwright-browsers/`。
- Node 版本和 npm 依赖由 `toolchains.lock`、`.node-version`、`package-lock.json` 固定。
- 测试运行时使用临时数据目录、临时 UDS 目录和随机生成的 bootstrap key/root 口令；秘密不会写入报告、日志或提交。

如果 Chromium 启动时报告系统共享库缺失，在测试机执行 `cd web && ./node_modules/.bin/playwright install-deps chromium`；该命令需要系统包管理权限，只安装测试机浏览器依赖。

首次安装：

```bash
cd /home/fgdev/workspace/FactoryGuard
./scripts/setup_toolchain.sh
source scripts/activate_toolchain.sh
```

## 2. 执行方式

```bash
cd /home/fgdev/workspace/FactoryGuard
./scripts/test_web_e2e.sh
```

脚本会：

1. 使用项目内 Node.js 构建 Vue 生产资源。
2. 在 `127.0.0.2` 上选择空闲端口，启动隔离的 supervisor + 六个模块。
3. 使用临时 `FG_DATA_DIR`、`FG_RUN_DIR`、`FG_IPC_DIR` 和空环境文件。
4. 等待 `/health` 就绪。
5. 运行 Playwright Chromium。
6. 在退出时停止运行时并删除临时目录，不修改系统安装的 FactoryGuard 服务。

可以通过环境变量覆盖监听地址和起始端口：

```bash
FG_E2E_HOST=127.0.0.3 FG_E2E_PORT=20000 ./scripts/test_web_e2e.sh
```

## 3. 当前覆盖

`web/e2e/console.spec.ts` 当前覆盖一条完整桌面端用户旅程：

- 首次打开自动进入 root 初始化页；
- 使用 bootstrap key 创建 root 管理员；
- 登录后 Dashboard 显示实时 WebSocket 连接正常；
- 设置页确认七个独立 C++ 模块全部正常；
- 用户权限页确认 root 账号和权限展示；
- 实时预览页加载频道卡片和 HLS 播放器或占位状态；
- 设备、险情、Agent、运维和审计页面导航及核心内容；
- 退出登录；
- 使用新 root 账号重新登录；
- 页面 reload 后会话保持；
- 监听浏览器 `pageerror`、console error 和同源 HTTP 4xx/5xx。

HLS 首分片生成前的 `/api/hls/*` `409` 是 `fg-media` 的可重试启动状态，测试只忽略该路径的 409；其他接口的 409、任何同源 4xx/5xx 和未处理前端错误都会失败。

## 4. 2026-12-03 实测结果

在 Ubuntu 26.04.1 x86_64 工作区执行：

```text
./scripts/test_web_e2e.sh
  -> Vue production build passed
  -> isolated seven-process runtime healthy
  -> Playwright: 1 passed
  -> FactoryGuard Playwright E2E passed
```

该结果证明 Chromium 桌面视口下的初始化、鉴权、WebSocket、模块状态、核心页面导航、登出、重新登录和 reload 会话保持可用；不能据此宣称跨浏览器、移动端、无障碍或真实设备媒体播放已验收。

## 5. 尚未覆盖

- 仅运行 Chromium headless，未覆盖 Firefox、WebKit、移动端视口和不同 DPI。
- 未执行长时间页面保持、网络抖动、断线重连、慢客户端、浏览器音频播放或真实摄像头画面。
- 未覆盖企业 SMTP/短信/LLM 配置页的实际现场投递。
- 未执行可访问性扫描、性能预算和多用户并发浏览器测试。
