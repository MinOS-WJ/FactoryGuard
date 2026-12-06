# FactoryGuard 智守 3.0

FactoryGuard 智守 3.0 是面向 Linux x86_64 的 NVR、险情处置和安全态势平台。
正式运行与预编译交付基线为 **Ubuntu 26.04 LTS x86_64**；Ubuntu 24.04 LTS
仅保留为最低源码兼容构建基线。Ubuntu 22.04 及更早版本、其他发行版和非
x86_64 架构不在本阶段支持范围内。

详细边界见
[`Linux 平台支持基线`](docs/architecture/FactoryGuard_智守3.0_Linux平台支持基线.md)。

## 当前状态

产品后端为纯 C++ 七进程总分结构：

```text
factoryguard-supervisor
├── fg-core      浏览器 HTTP/WebSocket、HLS/证据代理、业务编排、Agent 快照
├── fg-data      唯一 SQLite、权限、险情、审计、Agent 持久化、密钥密文
├── fg-device    ONVIF、GB/T 28181、RTSP 控制、发现、媒体票据
├── fg-media     RTSP/RTP、系统 libav、录像、HLS、MP4、媒体文件
├── fg-ops       /proc 主机指标、模块健康、阈值判断
└── fg-egress    LLM、Webhook、SMTP、短信、URL allow-list
```

- `factoryguard-supervisor` 只负责启动顺序、进程组、信号、PID、日志、socket
  回收和独立重启，不代理业务请求。
- 业务模块只通过受权限保护的 Linux Unix Domain Socket 与 `fg-core` 通信。
- 只有 `fg-data` 打开 SQLite；只有 `fg-media` 读取媒体/证据并链接系统 libav；
  只有 `fg-device` 接摄像头协议；只有 `fg-egress` 发起外部应用网络请求。
- Agent 使用固定状态快照、固定提示词和固定 JSON 报告；不存在 tool-call、
  自主查询、历史会话、设备控制或自动处置。
- Python、Node.js、Playwright、MediaMTX 和合成媒体仅用于测试，不属于产品
  运行时、安装载荷或网络路径。

当前已验证合成 RTSP/HLS、AAC 解码、事件/险情、MP4 证据、权限、固定快照
Agent、固定意图 AI 问询、OpenAI-compatible Provider 正常/异常契约、四路
30 分钟稳定性，以及最终 clean tar.gz 的本机安装、监听配置、七进程启动、
卸载前备份、完整清理、重装恢复和恢复后启动。仍未经真实验收的项目包括两小时
稳定性、tar.gz 升级/回滚、真实摄像头和厂商协议矩阵、真实企业 AI/SMTP/短信
网关、另一台干净 Ubuntu 26.04 主机的安装/卸载恢复。

## 仓库目录

```text
contracts/                      当前 v2 契约与历史兼容契约
cpp/factoryguard-supervisor/    生命周期管理
cpp/fg-core/                    唯一浏览器 HTTP/WS 入口和业务编排
cpp/fg-data/                    唯一 SQLite 模块
cpp/fg-device/                  设备协议、发现与媒体票据
cpp/fg-media/                   libav、HLS、录像与 MP4 证据
cpp/fg-ops/                     主机指标与模块健康
cpp/fg-egress/                  LLM/Webhook/SMTP/短信 allow-list 出口
web/                            Vue 3 + TypeScript + Vite 控制台
packaging/linux/                tar.gz 安装器、卸载器和 systemd 载荷
scripts/                        产品启动、停止、预检和 tar.gz 打包入口
test/                           全部测试脚本、模拟器、E2E、素材和本地运行时
docs/                           架构、审核、测试和迁移文档
```

`test/` 的完整目录和命令见 [`test/README.md`](test/README.md)。其中
`test/runtime/`、`test/build/` 和 `test/artifacts/` 均被 Git 忽略；
`test/fixtures/videos/` 只提交说明和校验和，不提交生成视频。

## 原生构建依赖

C++ 产品使用目标机发行版的原生工具链和共享库，不携带独立 GCC/Clang、
Qt、OpenSSL 或 libav：

- C++20、CMake 3.22+、Qt 6.4+、OpenSSL 3、系统 libav/FFmpeg。
- Ubuntu 26.04.1 当前基线：GCC/G++ 15.2.0、CMake 4.2.3、Ninja 1.13.2、
  pkg-config 2.5.1、Qt 6.10.2、OpenSSL 3.5.5、FFmpeg 8.0.1。
- SQLite 使用仓库内固定 amalgamation，只编译进 `fg-data`。
- FFmpeg CLI 只用于测试素材生成和人工排障，不是产品媒体主链路。

安装并检查原生构建依赖：

```bash
cd /home/fgdev/workspace/FactoryGuard
./test/scripts/install_linux_build_deps.sh
./test/scripts/check_linux_build_deps.sh
```

## 固定测试工具链

Node.js、Python、Playwright 和前端依赖固定在 `test/runtime/`，版本事实来源为
`test/toolchains.lock`、`test/.node-version`、`test/.python-version`、
`test/requirements-test.lock` 和 `web/package-lock.json`。

```bash
cd /home/fgdev/workspace/FactoryGuard
./test/scripts/setup_toolchain.sh
source test/scripts/activate_toolchain.sh
node --version
python --version
```

`setup_toolchain.sh` 只支持 Linux x86_64；下载归档先校验 SHA-256，再安装到
`test/runtime/node/`、`test/runtime/python/`、`test/runtime/python-venv/`、
`test/runtime/web/node_modules/` 和 `test/runtime/playwright/`。

## 构建与基础门禁

七工程统一构建到 `test/build/linux/`，避免在各模块源码目录遗留构建垃圾：

```bash
cd /home/fgdev/workspace/FactoryGuard
source test/scripts/activate_toolchain.sh
./test/scripts/verify_linux.sh
```

门禁包括：

1. 七个独立 C++ 工程的 Release 构建和 14 项 CTest。
2. Ruff、mypy 和 pytest。
3. Vue/TypeScript 生产构建。

当前基线为 `14/14` CTest、Ruff/mypy 通过、`36 passed` Python 测试和 Vue
生产构建通过。

单独执行 Python 检查：

```bash
source test/scripts/activate_toolchain.sh
cd test
python -m ruff check simulators
python -m mypy simulators
python -m pytest -q simulators/tests
```

## 短时全流程与 Playwright

短时七进程黑盒流程：

```bash
source test/scripts/activate_toolchain.sh
test/runtime/python-venv/bin/python test/simulators/full_flow_smoke.py
```

前端 E2E 会构建 Vue，启动隔离的七个 C++ 进程、MediaMTX、合成 RTSP 和
loopback mock AI Provider，再由 Playwright Chromium 验证登录、实时预览、
Provider 保存、Agent 报告和规则降级：

```bash
./test/scripts/test_web_e2e.sh
```

mock Provider 使用测试内随机密钥，只验证确定性代码链路，不代表真实企业 AI
服务。E2E 截图、日志和 Playwright 临时结果不作为交付物；仓库整理后只保留
最终 tar.gz 和 `.sha256`。

重型质量门禁：

```bash
./test/scripts/verify_quality.sh --all
```

## 构建 Ubuntu 26.04 预编译 tar.gz

正式交付物是 Ubuntu 26.04 LTS x86_64 预编译 tar.gz，不是 `.deb`。最终包必须
从 clean commit 在 Ubuntu 26.04 原生构建机生成：

```bash
cd /home/fgdev/workspace/FactoryGuard
./scripts/package_linux.sh --smoke
```

最终目录只保留一版包和校验和：

```text
test/artifacts/FactoryGuard-3.0.0-ubuntu-26.04-x86_64.tar.gz
test/artifacts/FactoryGuard-3.0.0-ubuntu-26.04-x86_64.tar.gz.sha256
```

归档必须从最终 clean commit 生成。实际 commit、构建时间和工具链版本记录在包内
`BUILD-INFO.txt`；实际大小和 SHA-256 以同目录 `.sha256` 清单为准，文档不再
硬编码会随最终提交变化的历史哈希。

打包中间目录为 `test/build/package/`，成功或失败后由脚本清理。包内包含七个
C++ ELF、Vue 生产构建、预检/启停/smoke 脚本、安装器、卸载器、systemd unit、
构建信息和动态依赖清单；不包含 Python、Node.js、Playwright、MediaMTX、
数据库、密钥、日志、媒体、证据、FFmpeg CLI 或构建目录。

## 安装

```bash
cd test/artifacts
sha256sum -c FactoryGuard-3.0.0-ubuntu-26.04-x86_64.tar.gz.sha256
tar -xzf FactoryGuard-3.0.0-ubuntu-26.04-x86_64.tar.gz
cd FactoryGuard-3.0.0-ubuntu-26.04-x86_64
sudo ./install.sh --install-runtime-deps
```

默认只监听 `127.0.0.1:9995`。安装时可设置监听地址、端口、浏览器 origin 和
卸载备份根：

```bash
sudo ./install.sh \
  --install-runtime-deps \
  --host 0.0.0.0 \
  --port 9995 \
  --public-origin http://192.168.1.20:9995 \
  --backup-root /home/example/factoryguard-backups
```

绑定 `0.0.0.0` 或 `::` 时必须提供 `--public-origin`。生产环境应由反向代理终止
HTTPS，并设置 `FG_COOKIE_SECURE=true`。LLM、SMTP、短信、Provider、设备密码
和令牌不得写入 `/etc/factoryguard/factoryguard.env`。

主要安装布局：

```text
/opt/factoryguard/                         七个 ELF、Web、脚本和卸载器
/etc/factoryguard/factoryguard.env         非敏感运行配置
/var/lib/factoryguard/                     数据、密钥、媒体和证据
/var/log/factoryguard/                     日志
/etc/systemd/system/factoryguard.service   systemd unit
/usr/local/bin/factoryguardctl             运维入口
```

常用运维：

```bash
sudo factoryguardctl status
sudo factoryguardctl preflight
sudo factoryguardctl start
sudo factoryguardctl stop
sudo factoryguardctl restart
sudo factoryguardctl logs
```

## 卸载、备份与恢复

```bash
sudo factoryguard-uninstall
```

卸载器先停止并禁用服务、确认七个产品进程退出，再把
`/var/lib/factoryguard/`、`/var/log/factoryguard/` 和
`/etc/factoryguard/` 备份到安装用户 HOME：

```text
/home/<安装用户>/factoryguard-backups/factoryguard-backup-<UTC时间>.XXXXXX/
```

root 安装时默认使用 `/root/factoryguard-backups/`；也可以通过安装参数
`--backup-root` 指定其他绝对路径。只有复制、权限/元数据摘要、文件 SHA-256、
`fsync` 和原子改名全部成功后，卸载器才删除原安装内容。失败时保留原数据和
安装，便于重试。

备份目录为 `0700`，可能包含数据库、主密钥、bootstrap token、媒体和证据，
不得上传到 Git、聊天工具、工单或共享目录。`RESTORE.txt` 和 `SHA256SUMS`
位于每个备份目录内。卸载器会清理 `/opt/factoryguard/`、`/etc/factoryguard/`、
`/var/lib/factoryguard/`、`/var/log/factoryguard/`、`/run/factoryguard/`、
systemd unit、`factoryguardctl` 和卸载 helper；只删除由本安装器创建的
`factoryguard` 用户和组。

详细说明见 [`packaging/linux/README.md`](packaging/linux/README.md) 和
[`Ubuntu 部署设计`](docs/architecture/FactoryGuard_智守3.0_Ubuntu部署设计.md)。

## 文档

- [`docs/architecture/README.md`](docs/architecture/README.md)：架构文档索引。
- [`FactoryGuard_智守3.0_纯C++实现状态.md`](docs/architecture/FactoryGuard_智守3.0_纯C++实现状态.md)：实现与未验证边界。
- [`docs/testing/验收报告.md`](docs/testing/验收报告.md)：已执行验证记录。
- [`docs/testing/C++质量门禁.md`](docs/testing/C++质量门禁.md)：C++ 质量门禁。
- [`docs/testing/前端E2E测试.md`](docs/testing/前端E2E测试.md)：Playwright E2E。
- [`test/README.md`](test/README.md)：测试目录、运行时和测试命令。

## 许可

项目自有源码使用根目录 MIT 许可。Qt、OpenSSL、系统 libav、SQLite 和前端
依赖按各自许可证处理；最终 Linux 分发组合必须在发布前复核，并记录在
`THIRD_PARTY_NOTICES.md`。
