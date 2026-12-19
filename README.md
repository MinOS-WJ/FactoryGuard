# FactoryGuard 智守 3.1（开发中）

FactoryGuard 智守 3.1 面向 Linux x86_64，是 FactoryGuard 3.0 产品的下一阶段：在纯 C++ 八进程底座上，将系统从“视频监控中心”升级为“多源工业安全事件接入、关联研判和人工处置平台”。3.0 归档仍保留七进程/`fg-device` 历史基线；3.1 的八进程架构由 `fg-discovery`（数据源发现，原 `fg-device`）和独立 `fg-agent` 组成。

- **当前分支**：`develop`，FactoryGuard 3.1 活跃开发。
- **当前阶段**：Phase 0 已完成；Phase 1（Source 注册与 Ingress 接收）已实现并通过门禁（2026-12-16）；Phase 2（遥测、标准事件、确定性规则、状态恢复与触发去重）已实现并通过门禁（2026-12-17）；Phase 3 尚未开始。
- **3.0 归档**：`master:3.0/`，源提交 `735c90a6daa3a598f409e15e2176f448cb6e7001`；3.0 开发已结束。
- **当前代码基线**：Phase 1–2 的 8 进程架构、fg-data V2/V3 前向迁移、Source/SourceType/凭据/健康、Ingress 认证/幂等/原始消息箱/规范化、遥测样本、标准事件暂存、确定性规则、状态恢复、触发去重和 fg-core HTTP 编排已实现并验证；统一险情、多源证据、人工上报和 AI 辅助仍**尚未实现**。
- **正式运行与预编译基线**：Ubuntu 26.04 LTS x86_64；Ubuntu 24.04 LTS 仅保留为最低源码兼容构建基线。

详细边界见 [`3.1 设计基线`](docs/architecture/FactoryGuard_智守3.1_多源安全接入与AI辅助设计基线.md) 和 [`3.1 Linux 平台支持基线`](docs/architecture/FactoryGuard_智守3.1_Linux平台支持基线.md)。

## 当前状态

### 3.1 Phase 1（已完成，2026-12-16）

Phase 1 已按确认的 8 进程架构实现并通过门禁：

- `fg-data`：V2 前向迁移、SourceType/Source/Point/源码凭据加密、Source 健康、`ingress_message`/`ingress_nonce`、HMAC/时间窗/Nonce/幂等/冲突/限流和批量接收；旧表 `NOT NULL` 约束未修改（留待 Phase 3）。
- `fg-core`：SourceType/Source/凭据/健康/发现 HTTP 编排与 `/api/ingress/v1/*` 路由；不读取或解密已存 Source Secret。
- `fg-discovery`：发现摄像头/传感器等数据源候选，可改名，注册后 `sourceId` 稳定。
- `fg-agent`：独立固定快照 Agent、报告和问句服务；`fg-core` 只做转发和 WebSocket 通知。
- 验证：8/8 clean 构建、15/15 CTest、Phase 1 真实 8 进程黑盒、3.0 full-flow smoke、Playwright 1/1、Ruff/mypy/pytest（46 passed）和 Vue 生产构建通过。

详细实现、命令和未验证项见 [`docs/architecture/FactoryGuard_智守3.1_Phase1实现与验证.md`](docs/architecture/FactoryGuard_智守3.1_Phase1实现与验证.md)。

### 3.1 Phase 2（已完成，2026-12-17）

Phase 2 已在 Phase 1 基础上实现并通过门禁：

- `fg-data`：V3 前向迁移、迁移前双库备份/校验/失败回滚、`telemetry_sample`、`standard_event_v3`、`risk_rule`/`risk_rule_version`/`risk_rule_state`/`risk_trigger`；未修改 Phase 3 才处理的旧表 `NOT NULL` 约束。
- Ingress 规范化：原始消息先提交，再同步规范化并评估规则；成功为 `PROCESSED`，失败保留原始消息与 `FAILED`/`RETRYING`，合法重试不重复规范化或触发。
- 确定性规则：阈值、持续时间、变化率、`all`/`any` 和同 Site/Area 两源时间窗；重启恢复保守复位计时器，触发按 `(rule_id, dedup_key)` 并发去重。
- Phase 2 边界：`risk_trigger` 保持 `association_status='PENDING_PHASE3'`、`incident_id=NULL`；本阶段不创建/关联统一 Incident，不写 `incident_source`，不做严重度升级。
- `fg-core`：遥测查询/摘要/保留清理、RiskRule CRUD/启停/状态/评估和触发查询 HTTP 编排；全部经过会话、CSRF、权限和 Site 边界校验。
- 验证：8/8 clean 构建、16/16 CTest、Phase 1/2 真实 8 进程黑盒、3.0 full-flow smoke、Ruff/mypy/pytest（46 passed）和 Vue 生产构建通过。

详细实现、命令和未验证项见 [`docs/architecture/FactoryGuard_智守3.1_Phase2实现与验证.md`](docs/architecture/FactoryGuard_智守3.1_Phase2实现与验证.md)。

### 3.1 Phase 0（已完成，历史记录）

Phase 0 只产出契约、迁移设计和架构基线，不写 3.1 业务代码：

- 统一 Ingress、SourceType/Source、Telemetry、RiskRule、Incident/AI Assist 目标契约；
- HTTP、IPC、权限目录和错误码目标增量；
- SQLite 迁移设计、备份/事务/回滚/保留策略；
- 3.1 架构设计基线和基线验证记录。

入口：

- [`docs/architecture/FactoryGuard_智守3.1_Phase0基线.md`](docs/architecture/FactoryGuard_智守3.1_Phase0基线.md)
- [`docs/architecture/FactoryGuard_智守3.1_多源安全接入与AI辅助设计基线.md`](docs/architecture/FactoryGuard_智守3.1_多源安全接入与AI辅助设计基线.md)
- [`docs/architecture/FactoryGuard_智守3.1_SQLite迁移设计.md`](docs/architecture/FactoryGuard_智守3.1_SQLite迁移设计.md)
- [`contracts/README.md`](contracts/README.md)

### 3.1 Phase 3+（未开始 / TARGET / NOT IMPLEMENTED）

Phase 3 的统一 Incident、`incident_source`、多源证据、统一时间线、旧表 `NOT NULL` 重建与旧险情区域回填，以及 Phase 4/5 的人工上报、无状态 AI 辅助均未开始；在对应门禁通过前不得进入或宣称完成。Phase 2 的遥测样本、标准事件暂存、确定性规则、状态恢复和触发去重已完成。

### 3.0 归档基线（历史事实）

3.0 已归档到 `master:3.0/`。其历史产品后端为纯 C++ 七进程总分结构（3.1 已演进为八进程，见上）：

```text
factoryguard-supervisor
├── fg-core      浏览器 HTTP/WebSocket、HLS/证据代理、业务编排、Agent 快照
├── fg-data      唯一 SQLite、权限、险情、审计、Agent 持久化、密钥密文
├── fg-device    ONVIF、GB/T 28181、RTSP 控制、发现、媒体票据
├── fg-media     RTSP/RTP、系统 libav、录像、HLS、MP4、媒体文件
├── fg-ops       /proc 主机指标、模块健康、阈值判断
└── fg-egress    LLM、Webhook、SMTP、短信、URL allow-list
```

- `factoryguard-supervisor` 只负责启动顺序、进程组、信号、PID、日志、socket 回收和独立重启，不代理业务请求。
- 业务模块只通过受权限保护的 Linux Unix Domain Socket 与 `fg-core` 通信。
- 只有 `fg-data` 打开 SQLite；只有 `fg-media` 读取媒体/证据并链接系统 libav；只有 `fg-device` 接摄像头协议；只有 `fg-egress` 发起外部应用网络请求。
- 3.0 固定快照 Agent 不提供 tool-call、自主查询、历史会话、设备控制或自动处置；3.1 AI 辅助继续保持无状态固定上下文，不引入对话记忆、工具循环或自动处置。
- Python、Node.js、Playwright、MediaMTX 和合成媒体仅用于测试，不属于产品运行时、安装载荷或网络路径。

3.0 基线已验证合成 RTSP/HLS、AAC 解码、事件/险情、MP4 证据、权限、固定快照 Agent、固定意图 AI 问询、OpenAI-compatible Provider 正常/异常契约、四路 30 分钟稳定性，以及历史 clean tar.gz 的本机安装、监听配置、七进程启动、卸载前备份、完整清理、重装恢复和恢复后启动。仍未经真实验收的项目包括两小时稳定性、tar.gz 升级/回滚、真实摄像头和厂商协议矩阵、真实企业 AI/SMTP/短信网关、另一台干净 Ubuntu 26.04 主机的安装/卸载恢复；这些结论只属于 3.0 基线，不能用于宣称 3.1 已完成。

## 仓库目录

```text
contracts/                      3.0 历史/当前契约、历史 v1 与 3.1 阶段契约
cpp/factoryguard-supervisor/    生命周期管理
cpp/fg-core/                    唯一外部 HTTP/WS 入口和业务编排
cpp/fg-data/                    唯一 SQLite 模块
cpp/fg-discovery/               数据源发现、ONVIF/RTSP 控制与媒体票据
cpp/fg-media/                   libav、HLS、录像与 MP4 证据
cpp/fg-ops/                     主机指标与模块健康
cpp/fg-egress/                  LLM/Webhook/SMTP/短信 allow-list 出口
cpp/fg-agent/                   独立固定快照 Agent、报告和问句服务
web/                            Vue 3 + TypeScript + Vite 控制台
packaging/linux/                tar.gz 安装器、卸载器和 systemd 载荷
scripts/                        产品启动、停止、预检和 tar.gz 打包入口
test/                           全部测试脚本、模拟器、E2E、素材和本地运行时
docs/                           架构、审核、测试和迁移文档
```

`test/` 的完整目录和命令见 [`test/README.md`](test/README.md)。其中 `test/runtime/`、`test/build/` 和 `test/artifacts/` 均被 Git 忽略；`dist/` 只保存本机交付包，`ScShoot/` 只保存本机验收截图，两者同样不提交 Git。`test/fixtures/videos/` 只提交说明和校验和，不提交生成视频。

## 原生构建依赖

C++ 产品使用目标机发行版的原生工具链和共享库，不携带独立 GCC/Clang、Qt、OpenSSL 或 libav：

- C++20、CMake 3.22+、Qt 6.4+、OpenSSL 3、系统 libav/FFmpeg。
- Ubuntu 26.04.1 当前基线：GCC/G++ 15.2.0、CMake 4.2.3、Ninja 1.13.2、pkg-config 2.5.1、Qt 6.10.2、OpenSSL 3.5.5、FFmpeg 8.0.1。
- SQLite 使用仓库内固定 amalgamation，只编译进 `fg-data`。
- FFmpeg CLI 只用于测试素材生成和人工排障，不是产品媒体主链路。

安装并检查原生构建依赖：

```bash
cd /home/fgdev/workspace/FactoryGuard
./test/scripts/install_linux_build_deps.sh
./test/scripts/check_linux_build_deps.sh
```

## 固定测试工具链

Node.js、Python、Playwright 和前端依赖固定在 `test/runtime/`，版本事实来源为 `test/toolchains.lock`、`test/.node-version`、`test/.python-version`、`test/requirements-test.lock` 和 `web/package-lock.json`。

```bash
cd /home/fgdev/workspace/FactoryGuard
./test/scripts/setup_toolchain.sh
source test/scripts/activate_toolchain.sh
node --version
python --version
```

`setup_toolchain.sh` 只支持 Linux x86_64；下载归档先校验 SHA-256，再安装到 `test/runtime/node/`、`test/runtime/python/`、`test/runtime/python-venv/`、`test/runtime/web/node_modules/` 和 `test/runtime/playwright/`。

## 构建与基础门禁

八工程统一构建到 `test/build/linux/`，避免在各模块源码目录遗留构建垃圾：

```bash
cd /home/fgdev/workspace/FactoryGuard
source test/scripts/activate_toolchain.sh
./test/scripts/verify_linux.sh
```

门禁包括：

1. 八个独立 C++ 工程的 Release 构建和 16/16 CTest（Phase 2 clean 构建已验证 8/8 工程）。
2. Ruff、mypy 和 pytest（当前 46 passed）。
3. Vue/TypeScript 生产构建。

Phase 0 基线在 3.0 提交 `735c90a6daa3a598f409e15e2176f448cb6e7001` 上为 `14/14` CTest、Ruff/mypy 通过、`46 passed` Python 测试和 Vue 生产构建通过；Phase 1 已于 2026-12-16 在 8 进程构型上通过 15/15 CTest、真实黑盒、3.0 回归和 Playwright E2E；Phase 2 已于 2026-12-17 通过 16/16 CTest、Phase 1/2 真实黑盒、3.0 full-flow smoke、Ruff/mypy/pytest（46 passed）和 Vue 生产构建。详见 [`3.1 Phase 1 实现与验证`](docs/architecture/FactoryGuard_智守3.1_Phase1实现与验证.md) 与 [`3.1 Phase 2 实现与验证`](docs/architecture/FactoryGuard_智守3.1_Phase2实现与验证.md)。

单独执行 Python 检查：

```bash
source test/scripts/activate_toolchain.sh
cd test
python -m ruff check simulators
python -m mypy simulators
python -m pytest -q simulators/tests
```

## 短时全流程与 Playwright

短时八进程黑盒流程：

```bash
source test/scripts/activate_toolchain.sh
test/runtime/python-venv/bin/python test/simulators/full_flow_smoke.py
test/runtime/python-venv/bin/python test/simulators/phase1_blackbox.py --bin-root /tmp/fg31-bins
```

前端 E2E 会构建 Vue，启动隔离的八个 C++ 进程、MediaMTX、合成 RTSP 和 loopback mock AI Provider，再由 Playwright Chromium 验证登录、实时预览、Provider 保存、Agent 报告和规则降级：

```bash
./test/scripts/test_web_e2e.sh
```

mock Provider 使用测试内随机密钥，只验证确定性代码链路，不代表真实企业 AI 服务。E2E 截图、日志和 Playwright 临时结果不作为交付物；仓库整理后只保留最终 tar.gz 和 `.sha256`。

重型质量门禁：

```bash
./test/scripts/verify_quality.sh --all
```

## 3.1 Phase 1–2 开发验证 tar.gz

正式交付路径是 Ubuntu 26.04 LTS x86_64 预编译 tar.gz，不是 `.deb`。当前 `develop`
已经切换到八进程 3.1 打包链，默认生成 `3.1.0-dev` 开发验证包；它是阶段验证工件，
不是正式 3.1 发布包。正式发布仍须等待 Phase 3–6 门禁和发布验收：

```bash
cd /home/fgdev/workspace/FactoryGuard
./scripts/package_linux.sh --smoke
```

打包输出目录只保留当前一版开发包和校验和：

```text
dist/FactoryGuard-3.1.0-dev-ubuntu-26.04-x86_64.tar.gz
dist/FactoryGuard-3.1.0-dev-ubuntu-26.04-x86_64.tar.gz.sha256
```

实际 commit、构建时间、工具链版本、开发通道和阶段记录在包内 `BUILD-INFO.txt`；
实际大小和 SHA-256 以同目录 `.sha256` 清单为准。正式发布包必须从最终 clean
commit 构建。

打包中间目录为 `test/build/package/`，成功或失败后由脚本清理。包内包含八个 C++
ELF（`factoryguard-supervisor`、`fg-core`、`fg-data`、`fg-ops`、`fg-discovery`、
`fg-media`、`fg-egress`、`fg-agent`）、Vue 生产构建、预检/启停/smoke 脚本、安装器、
卸载器、systemd unit、构建信息、八进程 manifest 和动态依赖清单；不包含 Python、
Node.js、Playwright、MediaMTX、数据库、密钥、日志、媒体、证据、FFmpeg CLI 或
构建目录。

## 3.1 开发包安装与卸载说明

```bash
cd dist
sha256sum -c FactoryGuard-3.1.0-dev-ubuntu-26.04-x86_64.tar.gz.sha256
tar -xzf FactoryGuard-3.1.0-dev-ubuntu-26.04-x86_64.tar.gz
cd FactoryGuard-3.1.0-dev-ubuntu-26.04-x86_64
sudo ./install.sh --install-runtime-deps
```

默认只监听 `127.0.0.1:9995`。安装时可设置监听地址、端口、浏览器 origin 和卸载备份根：

```bash
sudo ./install.sh \
  --install-runtime-deps \
  --host 0.0.0.0 \
  --port 9995 \
  --public-origin http://192.168.1.20:9995 \
  --backup-root /home/example/factoryguard-backups
```

绑定 `0.0.0.0` 或 `::` 时必须提供 `--public-origin`。生产环境应由反向代理终止 HTTPS，并设置 `FG_COOKIE_SECURE=true`。LLM、SMTP、短信、Provider、设备密码和令牌不得写入 `/etc/factoryguard/factoryguard.env`。

主要安装布局：

```text
/opt/factoryguard/                         八个 ELF、Web、脚本和卸载器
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

卸载器先停止并禁用服务、确认八个产品进程退出，再把 `/var/lib/factoryguard/`、`/var/log/factoryguard/` 和 `/etc/factoryguard/` 备份到安装用户 HOME：

```text
/home/<安装用户>/factoryguard-backups/factoryguard-backup-<UTC时间>.XXXXXX/
```

root 安装时默认使用 `/root/factoryguard-backups/`；也可以通过安装参数 `--backup-root` 指定其他绝对路径。只有复制、权限/元数据摘要、文件 SHA-256、`fsync` 和原子改名全部成功后，卸载器才删除原安装内容。失败时保留原数据和安装，便于重试。

备份目录为 `0700`，可能包含数据库、主密钥、bootstrap token、媒体和证据，不得上传到 Git、聊天工具、工单或共享目录。`RESTORE.txt` 和 `SHA256SUMS` 位于每个备份目录内。卸载器会清理 `/opt/factoryguard/`、`/etc/factoryguard/`、`/var/lib/factoryguard/`、`/var/log/factoryguard/`、`/run/factoryguard/`、systemd unit、`factoryguardctl` 和卸载 helper；只删除由本安装器创建的 `factoryguard` 用户和组。

详细说明见 [`packaging/linux/README.md`](packaging/linux/README.md) 和
[`3.1 Ubuntu 部署设计`](docs/architecture/FactoryGuard_智守3.1_Ubuntu部署设计.md)。
3.0 七进程历史归档说明保留在
[`3.0 Ubuntu 部署设计`](docs/architecture/FactoryGuard_智守3.0_Ubuntu部署设计.md)，
不用于宣称当前 3.1 开发包已完成正式发布验收。

## 文档

- [`docs/architecture/README.md`](docs/architecture/README.md)：架构文档索引与 3.1/3.0 状态边界。
- [`docs/architecture/FactoryGuard_智守3.1_Phase0基线.md`](docs/architecture/FactoryGuard_智守3.1_Phase0基线.md)：3.1 Phase 0 产出与验证记录。
- [`docs/architecture/FactoryGuard_智守3.1_多源安全接入与AI辅助设计基线.md`](docs/architecture/FactoryGuard_智守3.1_多源安全接入与AI辅助设计基线.md)：3.1 架构设计基线。
- [`docs/architecture/FactoryGuard_智守3.1_SQLite迁移设计.md`](docs/architecture/FactoryGuard_智守3.1_SQLite迁移设计.md)：3.1 数据库迁移设计。
- [`docs/architecture/FactoryGuard_智守3.1_Ubuntu部署设计.md`](docs/architecture/FactoryGuard_智守3.1_Ubuntu部署设计.md)：3.1 八进程 tar.gz、systemd、备份卸载和阶段边界。
- [`docs/architecture/FactoryGuard_智守3.1_Linux平台支持基线.md`](docs/architecture/FactoryGuard_智守3.1_Linux平台支持基线.md)：3.1 Linux 目标、构建门禁和二进制兼容边界。
- [`FactoryGuard_智守3.0_纯C++实现状态.md`](docs/architecture/FactoryGuard_智守3.0_纯C++实现状态.md)：3.0 历史实现与未验证边界。
- [`docs/testing/验收报告.md`](docs/testing/验收报告.md)：3.0 已执行验证记录。
- [`docs/testing/C++质量门禁.md`](docs/testing/C++质量门禁.md)：C++ 质量门禁。
- [`docs/testing/前端E2E测试.md`](docs/testing/前端E2E测试.md)：Playwright E2E。
- [`test/README.md`](test/README.md)：测试目录、运行时和测试命令。

## 许可

项目自有源码使用根目录 MIT 许可。Qt、OpenSSL、系统 libav、SQLite 和前端依赖按各自许可证处理；最终 Linux 分发组合必须在发布前复核，并记录在 `THIRD_PARTY_NOTICES.md`。
