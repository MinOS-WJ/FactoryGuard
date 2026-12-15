# FactoryGuard 前端 E2E 测试

前端浏览器测试使用 Playwright Chromium，驱动真实 Vue 生产构建和真实七进程运行时，业务后端不使用 mock 服务。唯一 mock 是仅绑定 loopback、只用于测试的外部 AI Provider fixture，用来确定性地验证浏览器到 `fg-core -> fg-egress -> Provider` 的完整链路。Playwright、Node.js、浏览器缓存和 mock Provider 只存在于项目开发环境，不进入产品进程树或安装包。

## 1. 工具链

- Node.js `26.14.0` Lithium LTS、npm `11.21.3`。
- `@playwright/test` `1.65.2`。
- Chromium 安装在 `test/runtime/playwright/`。
- Node 版本和 npm 依赖由 `test/toolchains.lock`、`test/.node-version`、`web/package-lock.json` 固定。
- 测试运行时使用临时数据目录、临时 UDS 目录和随机生成的 bootstrap key/root 口令；秘密不会写入报告、日志或提交。
- RTSP/ONVIF 模拟器使用仓库外部的 MediaMTX 和系统 FFmpeg；`FG_MEDIAMTX` 可覆盖 MediaMTX 路径，默认是 `test/runtime/mediamtx/mediamtx`。
- 默认测试素材是 `test/fixtures/videos/synthetic-uhd-chart-h264-aac-1080p25.mp4`，可通过 `FG_E2E_VIDEO` 覆盖。
- AI Provider fixture 为 `test/simulators/mock_llm_provider.py`，支持 OpenAI-compatible `chat_completions` 和 `responses`，每次测试随机生成密钥并校验 Bearer 凭据。

如果 Chromium 启动时报告系统共享库缺失，在测试机执行 `cd web && ./node_modules/.bin/playwright install-deps chromium`；该命令需要系统包管理权限，只安装测试机浏览器依赖。

首次安装：

```bash
cd /home/fgdev/workspace/FactoryGuard
./test/scripts/setup_toolchain.sh
source test/scripts/activate_toolchain.sh
```

## 2. 执行方式

```bash
cd /home/fgdev/workspace/FactoryGuard
FG_MEDIAMTX=/home/fgdev/workspace/deps/mediamtx \
  ./test/scripts/test_web_e2e.sh
```

测试会临时占用 TCP `8554` 和 ONVIF UDP `3702`。开始前必须停止手工推流和已有的 MediaMTX 实例。

脚本会：

1. 使用项目内 Node.js 构建 Vue 生产资源。
2. 启动单路 RTSP/ONVIF 模拟器，推送 1080p25 H.264+AAC 测试卡，并由 FFmpeg `-stream_loop -1` 循环。
3. 用 `ffprobe` 确认 RTSP 已转码为 1280x720 H.264 后可继续。
4. 启动仅绑定 `127.0.0.1` 的 mock AI Provider，生成随机 Provider key，并把 loopback origin 精确加入 `FG_EGRESS_ALLOWED_ORIGINS`。
5. 在 `127.0.0.2` 上选择空闲端口，启动隔离的 supervisor + 六个模块。
6. 使用临时 `FG_DATA_DIR`、`FG_RUN_DIR`、`FG_IPC_DIR` 和空环境文件。
7. 等待 `/health` 就绪。
8. 运行 Playwright Chromium。
9. 扫描临时 data/run 文件，确认 Provider key 未以明文泄漏。
10. 在退出时停止 Provider、模拟器和运行时，回收端口并删除临时目录，不修改系统安装的 FactoryGuard 服务。

可以通过环境变量覆盖监听地址和起始端口：

```bash
FG_E2E_HOST=127.0.0.3 FG_E2E_PORT=20000 ./test/scripts/test_web_e2e.sh
```

## 3. 当前覆盖

`test/e2e/console.spec.ts` 当前覆盖一条完整桌面端用户旅程，并使用真实测试流：

- 首次打开自动进入 root 初始化页；
- 初始化页逐项验证非法 root 账号、空显示名、非法 bootstrap key、短密码和确认密码不一致提示；
- 使用 bootstrap key 创建 root 管理员；
- 登录后 Dashboard 显示实时 WebSocket 连接正常；
- 设置页确认七个独立 C++ 模块全部正常；
- 设置页配置 loopback AI Provider，保存并测试连接，确认 `密钥已加密保存`、密钥输入框清空且 `/api/agent/provider` 响应不含密钥；
- 验证 Provider 关闭后恢复规则报告、再次启用、保存配置测试，以及凭据失效后仍自动规则降级；
- 安全态势页生成 AI 增强报告，确认固定快照模式、摘要、finding 和 citation 来自 Provider 响应；
- 使用同一 `Idempotency-Key` 顺序重放和并发请求，确认只调用一次 Provider、并发只产生一个执行结果，冲突请求可重试并最终重放原报告；
- 断言 mock Provider 的 completion 调用计数，分别验证顺序重放和同键并发均未重复计费式调用；
- 保存 AI 报告截图到 `test/artifacts/e2e/factoryguard-playwright-agent.png`；
- 关闭 AI Provider 后再次生成报告，确认自动使用规则降级报告；
- 用户权限页确认 root 账号和权限展示；
- 实时预览页选择东门 01 频道，经真实 `fg-core -> fg-media -> RTSP` 链路打开 HLS；
- 断言浏览器解码画面为 1280x720、H.264、`readyState >= 2` 且时间持续增长；
- 连续观察 50 秒，跨越源文件 40 秒循环边界，确认推流循环后播放不中断；
- 保存播放器截图到 `test/artifacts/e2e/factoryguard-playwright-live.png`；
- 设备页执行 ONVIF 发现，确认模拟设备 `东门网络摄像机 01` 可见且为已纳管状态；
- Provider 凭据失效期间继续完成实时预览、页面导航、退出和重新登录，确认 AI 故障不阻断其他主链；
- 设备、险情、Agent、运维和审计页面导航及核心内容；
- 退出登录；
- 使用新 root 账号重新登录；
- 页面 reload 后会话保持；
- 监听浏览器 `pageerror`、console error 和同源 HTTP 4xx/5xx。

HLS 首分片生成前的 `/api/hls/*` `409` 是 `fg-media` 的可重试启动状态，真实 E2E 旅程只容忍该路径的启动期 409；其他接口的 409、任何意外同源 4xx/5xx 和未处理前端错误都会失败。409 响应结构、`CONFLICT`、`retryable=true` 以及随后同会话恢复 200 已由 `CoreSelftest::hlsProxyFlow` 用确定性 IPC 夹具验证，不再依赖 E2E 时序碰巧命中。

AI Provider 只用于确定性自动测试，不代表真实厂商联调。真实 Provider 的超时、非法输出、不可用和 tool 字段拒绝由 `fg-core`、`fg-egress` CTest 覆盖；浏览器 E2E 覆盖启用 AI、成功报告、密钥边界和关闭 AI 后的规则降级。

## 4. 实测结果

2026-12-07 在 Ubuntu 26.04.1 x86_64 工作区执行幂等、安全校验和 AI 交互扩展后的完整旅程：

```bash
FG_MEDIAMTX=/home/fgdev/workspace/deps/mediamtx \
  ./test/scripts/test_web_e2e.sh
```

结果为 Playwright `1 passed (约 1.0m)`。运行期间确认：

- 单路 RTSP 模拟器持续输出 1280x720 H.264+AAC 测试流；
- 浏览器经真实 `fg-core -> fg-media -> RTSP/HLS` 链路解码 1280x720 画面；
- 连续 50 秒采样中每个 5 秒窗口都向前播放，累计媒体时间增长超过 40 秒并跨过测试素材循环边界；
- ONVIF 发现模拟设备 `东门网络摄像机 01`，状态为已纳管；
- AI Provider 保存、连接测试、加密密钥不泄露到 API/页面/临时 data/run 文件；
- 初始化字段校验、错误口令、Provider 关闭/再启用、凭据失效和规则降级均符合页面提示；
- 同键顺序重放与同键并发只产生一个 Agent run，Provider completion 调用计数只增加一次；
- AI 固定快照报告包含摘要、finding 和 citation，关闭 Provider 后规则报告自动接替；
- 初始化、七进程健康、鉴权、页面导航、登出、重新登录和 reload 会话保持全部通过；
- 浏览器未记录未处理异常、console error 或意外同源 4xx/5xx。

实测播放器和 AI 报告截图分别保存在 `test/artifacts/e2e/factoryguard-playwright-live.png` 与 `test/artifacts/e2e/factoryguard-playwright-agent.png`，这些文件属于测试产物，不提交仓库。

## 5. 尚未覆盖

- 仅运行 Chromium headless，未覆盖 Firefox、WebKit、移动端视口和不同 DPI。
- 真实媒体项仅覆盖单路合成 RTSP 和 Chromium 桌面视口；未覆盖真实摄像头、多路并发、网络抖动、断线重连、慢客户端和浏览器音频播放。
- 未覆盖真实企业 Provider、企业代理、限流和现场网络；loopback mock Provider 不能替代厂商联调。
- 未覆盖企业 SMTP/短信配置页的实际现场投递。
- 未执行可访问性扫描、性能预算和多用户并发浏览器测试。
