# Third-Party Notices

本项目自有源码优先采用 MIT。以下组件按其自身许可证分发，不因根目录 MIT 许可证而改变。

## FFmpeg

- 当前 Ubuntu 26.04.1 验证版本：FFmpeg `7:8.0.1-3ubuntu2`。
- 系统库版本：libavformat `62.3.100`、libavcodec `62.11.100`、libavutil `60.8.100`、libswscale `9.1.100`、libswresample `6.1.100`。
- 当前 CMake/`pkg-config` 声明五个开发模块。`ldd` 当前显示 libavformat、libavcodec、libavutil、libswresample；`libswscale` 因当前代码尚未引用其符号，被 Linux 链接器 `--as-needed` 省略，不表示开发包未解析。
- 来源：Ubuntu 官方 `ffmpeg` 源包及 `libav*-dev` 系统开发包；上游为 https://ffmpeg.org。
- `fg-media` 通过 `pkg-config` 直接链接系统 shared libav，不下载或提交 Windows FFmpeg 包。
- Ubuntu 包的版权与构建说明记录：默认包包含 GPL 组件，结果二进制为 GPL v2+；链接 Apache-2.0 外部库的 libavcodec/libavfilter 变体为 GPL v3+。此条是技术性发行提示，不替代法务确认。
- `fg-media` 二进制分发时，发布方必须附带 FFmpeg 许可证、Ubuntu 源码包来源、版本、构建配置、修改说明和对应源码获取方式。
- FFmpeg CLI 仅在模拟器和排障时使用，不是产品媒体主路径。

## Qt

### Linux 当前依赖

- 当前 Ubuntu 26.04.1 验证版本：`qt6-base-dev` `6.10.2+dfsg-7`。
- 来源：Ubuntu 官方源包与系统开发包；上游为 https://www.qt.io/。
- C++ 模块通过 `find_package(Qt6 REQUIRED COMPONENTS Core Network)` 链接 Ubuntu 系统 shared Qt 库。
- Ubuntu 包版权文件列出 LGPL-3 或 GPL-2 等许可选项；不同 Qt 子模块可能采用不同条款。发布前必须按最终链接模块复核许可证和通知要求。

### v2 当前运行依赖

- `qt6-httpserver-dev`：Ubuntu 系统包版本 `6.10.2-4build1`，来源 Ubuntu `resolute/universe`。已用于 `fg-core` M1 HTTP 原型，内部夹具验证 keep-alive、SPA fallback、Range/HEAD 和分块流；真实 HLS/MP4、背压和慢客户端主链仍需验收。
- `qt6-websockets-dev`：Ubuntu 系统包版本 `6.10.2-1`，来源 Ubuntu `resolute/universe`。已用于 `fg-core` M1 WebSocket hello/ping/pong 原型；鉴权、撤销和慢客户端主链仍需验收。
- M1 夹具通过不等于真实产品主链通过。若后续主链无法满足流式、背压和取消要求，必须先通过 ADR 变更选择替代方案，不得静默恢复 Python 网络层。
- 发布前仍必须复核实际链接模块的版权文件、许可证和发行合规结论。

## OpenSSL

- 当前 Ubuntu 26.04.1 验证版本：`libssl-dev` `3.5.5-1ubuntu3.7`。
- 来源：Ubuntu 官方源包与系统开发包；上游为 https://www.openssl.org/。
- C++ 模块通过 `find_package(OpenSSL REQUIRED)` 链接 Ubuntu 系统 shared OpenSSL。
- Ubuntu 包版权文件标注 Apache-2.0；发布时仍需保留对应许可证和来源信息。

## SQLite

- 版本：3.54.1（3054001）
- 来源：https://www.sqlite.org/download.html
- 来源包：`sqlite-amalgamation-3540100.zip`
- 来源包 SHA-256：`0A9C8E34352DAD46006AA82836D5383BFF9DC6BC9CE5A60553C05AA30E6AD1F9`
- 许可证：SQLite public domain
- 源码目录：`cpp/fg-data/third_party/sqlite/`

## 其他依赖

新增任何第三方库时，必须更新本文件，记录名称、版本、许可证、来源和 SHA-256。
Linux 发行或重新打包前必须复核最终分发组合，并随附许可证、版本、来源和需要时的对应源码获取方式；当前记录不构成法务确认。

## Python 工具依赖（非产品运行时）

- FastAPI 0.165.0 — MIT
- Uvicorn 0.54.0 — BSD-3-Clause
- Pydantic 2.14.4 — MIT
- HTTPX 0.29.0 — BSD-3-Clause
- websockets 17.4 — BSD-3-Clause
- python-dotenv 1.2.4 — BSD-3-Clause
- pytest 9.1.1 — MIT
- pytest-asyncio 1.5.0 — Apache-2.0
- Ruff 0.17.6 — MIT

这些依赖只用于模拟器、黑盒测试和开发验证，不属于七个 C++ 产品进程；不得直接访问产品 SQLite、媒体/证据文件或设备协议。

## Frontend

- Vue 3.5.26 — MIT
- Vue Router 4.6.4 — MIT
- Pinia 3.0.4 — MIT
- Element Plus 2.13.2 — MIT
- hls.js 1.6.15 — Apache-2.0
- Axios 1.13.2 — MIT
- markdown-it 1.14.x — MIT
- Vite 7.3.1 — MIT
- Node.js 仅作为 Linux 构建工具；Ubuntu 26.04.1 系统包为 22.22.1，当前开发 shell 可使用 Linux fnm 版本。Node 便携目录不提交。

## Test-only tools

- MediaMTX 1.21.4（如使用）— MIT。仅作为外部 RTSP 测试服务器，不进入产品安装包，也不作为 FactoryGuard 运行依赖。
- FFmpeg CLI — 仅在模拟器生成测试画面或人工排障时调用；产品媒体主路径由 `fg-media` 直接链接 libav。
