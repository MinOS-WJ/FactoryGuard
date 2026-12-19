# FactoryGuard 智守 3.1 Ubuntu 部署设计

> 文档版本：V1.0
> 修订日期：2026-12-18
> 文档职责：Ubuntu 26.04 八进程运行时、预编译 tar.gz、systemd、备份卸载和阶段边界
> 架构基线：见 [`FactoryGuard_智守3.1_多源安全接入与AI辅助设计基线.md`](FactoryGuard_智守3.1_多源安全接入与AI辅助设计基线.md)
> 状态边界：Phase 1–2 已实现；Phase 3–6 尚未实现，当前包是 `3.1.0-dev` 开发验证包，不是正式 3.1 发布包

FactoryGuard 3.1 的正式运行与预编译目标锁定为 **Ubuntu 26.04 LTS x86_64**。
Ubuntu 24.04 LTS x86_64 仅作为最低源码兼容构建基线；Ubuntu 22.04 及更早版本、
其他 Linux 发行版和非 x86_64 架构不在当前支持范围内。

当前交付路径是预编译 tar.gz，而不是 `.deb`。`.deb` 构建脚本只保留为内部原型和
历史迁移参考，不作为当前正式交付物。

## 1. 当前阶段与交付边界

当前 `develop` 分支已完成 3.1 Phase 1 和 Phase 2：

- Phase 1：SourceType/Source/Point、加密凭据、Source 健康、Ingress、HMAC、时间窗、
  Nonce 去重、messageId 幂等/冲突和按 Source 限流。
- Phase 2：遥测样本、标准事件暂存、确定性规则、状态恢复和触发去重。

当前开发包明确不包含以下能力，也不得把这些能力写成已实现：

- 统一 Incident、`incident_source`、多源证据和统一时间线（Phase 3）；
- 人工上报、AI 险情草稿及人工确认（Phase 4）；
- 无状态 IncidentAssistContext、AI 多源研判和 validator 降级（Phase 5）；
- 正式发布包、自动升级/回滚和 Phase 6 的完整生命周期验收。

当前开发包默认版本标签为 `3.1.0-dev`，包内 `BUILD-INFO.txt` 记录
`release_channel=development` 和 `stage=phase1-phase2-development`。只有后续阶段
门禁全部通过并完成发布验收后，才能生成正式 `3.1.x` 发布包。

## 2. 目标环境

| 项目 | 当前基线 |
| --- | --- |
| 操作系统 | Ubuntu 26.04 LTS x86_64（构建与部署目标） |
| 最低源码兼容 | Ubuntu 24.04 LTS x86_64（仅构建验证，不推荐部署） |
| 架构 | `x86_64` |
| C++ | C++20 |
| 编译器 | Ubuntu 原生 GCC/G++ 15.2 |
| Qt | 6.10.2 Core/Network/HttpServer/WebSockets |
| OpenSSL | 3.5.5 |
| libav/FFmpeg | 系统 FFmpeg 8.0.1，经 `pkg-config` 链接 |
| SQLite | 仓库内固定 amalgamation，只由 `fg-data` 编译 |
| Node/npm | 项目 `test/runtime/node/` 中便携运行时，仅构建 Vue，不进入安装包 |
| Python | 项目 `test/runtime/python/` 中便携运行时，仅用于模拟器和开发验证，不进入安装包 |

包内 ELF 动态链接目标机的 Qt、OpenSSL 和 libav，不在包内复制这些共享库。
`DEPENDENCIES.txt` 和 `runtime-packages.txt` 来自构建机实际 `ldd` 与
`dpkg-query` 结果，不能跨发行版或跨 CPU 架构复用。

## 3. 运行时拓扑与边界

标准安装始终由 `factoryguard-supervisor` 直接管理七个业务模块，共八个纯 C++
产品进程：

```text
factoryguard-supervisor
├── fg-data
├── fg-ops
├── fg-discovery
├── fg-media
├── fg-egress
├── fg-agent
└── fg-core
```

| 进程 | 职责 |
| --- | --- |
| `factoryguard-supervisor` | 启动顺序、进程组、信号、PID、日志、socket 回收和独立重启；不承载业务 |
| `fg-core` | 唯一浏览器/HTTP Ingress 入口、WebSocket、HLS/证据代理、会话和业务编排 |
| `fg-data` | 唯一 SQLite 归属；权限、Source/凭据、Ingress、遥测、规则、审计和密钥密文 |
| `fg-discovery` | 摄像头/传感器等数据源发现候选、改名和 `sourceId` 稳定性；不接业务 SQLite |
| `fg-media` | 唯一媒体/证据文件读取方；RTSP/RTP、系统 libav、录像、HLS 和 MP4 |
| `fg-ops` | `/proc` 主机指标、模块健康和阈值判断 |
| `fg-egress` | LLM、Webhook、SMTP、短信固定传输和 URL allow-list |
| `fg-agent` | 独立固定快照 Agent、报告和固定意图问答；不打开 SQLite、不读取媒体文件 |

业务模块通过受权限保护的 Linux Unix Domain Socket 与 `fg-core` 形成星型拓扑。
supervisor 不代理业务请求；除架构白名单直连外，模块之间不直接调用、不共享源码、
不共享内存或不共享编译接口库。Python 只用于模拟器、黑盒测试和开发验证，不进入
启动链、进程树或产品网络路径。

## 4. 构建与组装

在 Ubuntu 26.04 LTS x86_64 构建机执行：

```bash
cd /home/fgdev/workspace/FactoryGuard
source test/scripts/activate_toolchain.sh

./scripts/package_linux.sh --smoke
```

复用已构建的 C++ 和 Vue 产物：

```bash
./scripts/package_linux.sh --skip-build --smoke
```

当前默认输出：

```text
test/artifacts/FactoryGuard-3.1.0-dev-ubuntu-26.04-x86_64.tar.gz
test/artifacts/FactoryGuard-3.1.0-dev-ubuntu-26.04-x86_64.tar.gz.sha256
```

打包脚本会构建或复用八个 C++ 模块和 Vue 生产构建，检查动态依赖，组装 staging，
运行包内 smoke，检查包内不得包含数据库、密钥、日志、媒体、证据、Python/Node
产品运行时、FFmpeg CLI、MediaMTX 或构建目录，最后只保留一个版本的 tar.gz 和
校验和。成功或失败后清理 staging 和中间构建输出。

包内固定包含：

```text
bin/                       八个 C++ ELF
web/dist/                  Vue 生产构建
scripts/                   preflight / start / stop / smoke
install.sh                 安装器
uninstall.sh               卸载器
factoryguardctl            systemd 运维入口
factoryguard.service       systemd unit
factoryguard.env           非敏感运行配置模板
BUILD-INFO.txt             产品、阶段、commit、worktree、工具链和构建时间
manifest/cpp-stack.json    包版本、拓扑、模块和协议清单
DEPENDENCIES.txt           实际动态依赖
runtime-packages.txt       构建机推导的 Ubuntu 运行时包提示
SHA256SUMS                 包内文件校验
docs/                      3.1 Ubuntu 部署设计与 Linux 平台支持基线
```

`BUILD-INFO.txt` 至少记录：

```text
product=FactoryGuard 智守 3.1
release_channel=development
stage=phase1-phase2-development
package_type=precompiled-installable-tarball
version=3.1.0-dev
commit=<clean commit>
worktree=<clean|dirty>
product_processes=8
```

## 5. 安装、运行和卸载

目标机安装：

```bash
cd test/artifacts
sha256sum -c FactoryGuard-3.1.0-dev-ubuntu-26.04-x86_64.tar.gz.sha256
tar -xzf FactoryGuard-3.1.0-dev-ubuntu-26.04-x86_64.tar.gz
cd FactoryGuard-3.1.0-dev-ubuntu-26.04-x86_64
sudo ./install.sh --install-runtime-deps
```

安装器拒绝非 Ubuntu 26.04 LTS、非 x86_64 或 systemd 不可用的主机，创建受控的
`factoryguard` 系统用户和组，并安装到以下位置：

```text
/opt/factoryguard/                         八个 ELF、Web、脚本、文档和卸载器
/etc/factoryguard/factoryguard.env         非敏感运行配置
/etc/factoryguard/.install-state           安装来源、版本和卸载账号归属
/etc/systemd/system/factoryguard.service   systemd unit
/usr/local/bin/factoryguardctl             运维入口
/usr/local/sbin/factoryguard-uninstall     稳定卸载入口
/var/lib/factoryguard/                     数据、密钥、媒体和证据
/var/log/factoryguard/                     日志
/run/factoryguard/                         PID、UDS 和 runtime manifest
```

默认只监听：

```text
http://127.0.0.1:9995
```

绑定局域网或全部网卡时必须提供浏览器可访问的 `--public-origin`：

```bash
sudo ./install.sh \
  --install-runtime-deps \
  --host 0.0.0.0 \
  --port 9995 \
  --public-origin http://192.168.1.20:9995
```

生产环境应由反向代理终止 HTTPS，并设置 `FG_COOKIE_SECURE=true`。
Provider、Webhook、SMTP、短信、Source Secret 和设备凭据不得写入
`/etc/factoryguard/factoryguard.env`。

常用运维：

```bash
sudo factoryguardctl status
sudo factoryguardctl preflight
sudo factoryguardctl start
sudo factoryguardctl stop
sudo factoryguardctl restart
sudo factoryguardctl logs
```

卸载：

```bash
sudo factoryguard-uninstall
```

卸载器先停止并禁用 systemd，确认八个产品进程退出，把数据、日志和配置备份到调用
安装用户家目录（或安装时指定的 `--backup-root`），完成权限/元数据摘要、SHA-256、
`fsync` 和原子改名后才删除安装内容。备份可能包含数据库、主密钥、bootstrap token、
媒体和证据，不得上传到 Git、聊天工具或共享目录。完整操作说明见
[`packaging/linux/README.md`](../../packaging/linux/README.md)。

## 6. 构建宿主与验证入口

构建和验证入口：

```bash
test/scripts/verify_linux.sh
test/runtime/python-venv/bin/python test/simulators/phase1_blackbox.py --bin-root <flat-bin-dir>
test/runtime/python-venv/bin/python test/simulators/phase2_blackbox.py --bin-root <flat-bin-dir>
test/runtime/python-venv/bin/python test/simulators/full_flow_smoke.py --bin-dir <flat-bin-dir>
FG_BIN_DIR=<flat-bin-dir> test/scripts/test_web_e2e.sh
./scripts/package_linux.sh --smoke
```

包内 smoke 只验证解包后的八进程运行时可以启动、通过 `/health` 并停止回收；它不是
两小时稳定性、真实摄像头矩阵、真实企业网关或另一台干净主机的完整验收。正式 3.1
发布前仍需完成 Phase 3–6 门禁、安装/卸载生命周期、升级/回滚和对应阶段文档记录。

## 7. 历史基线

3.0 七进程/`fg-device` 的历史部署和验收记录保留在
[`FactoryGuard_智守3.0_Ubuntu部署设计.md`](FactoryGuard_智守3.0_Ubuntu部署设计.md)
及 `master:3.0/` 归档中；这些历史结论不能用于宣称 3.1 或当前开发包已完成验收。
