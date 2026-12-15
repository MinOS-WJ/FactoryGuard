# FactoryGuard 智守 3.0 纯 C++ 实现状态

> 文档状态：Ubuntu 短时全流程、30 分钟稳定性、自动化质量门禁与二进制部署测试包基线
> 快照日期：2026-12-07
> 代码基线：当前正式交付物由本分支最终 clean commit 构建，实际 commit 以包内 `BUILD-INFO.txt` 为准；历史 tar.gz 基线包括 `20e62ab04bcf` 和 `0159c2e81a31`，历史 `.deb 3.0.0-5` 由 clean worktree `d7d159e` 构建。产品功能历史基线为 `91710e8 feat(agent): enable provider settings and situation workspace`，更早的二进制测试包基线为 `8ed7063 fix(supervisor): survive disconnected control clients`。远程状态不能替代本轮 Ubuntu 工作区验证。
> 适用环境：正式推荐 Ubuntu 26.04 LTS x64；Ubuntu 24.04 LTS 仅作最低源码兼容构建。GCC/G++ 13+、C++20

本文把“已经写进代码并在 Ubuntu 上可构建验证的能力”和“仍停留在目标契约的能力”分开记录。它是迁移期的单一事实来源；ADR、实施计划和验收报告不得把本文的 `PARTIAL` 或 `NOT IMPLEMENTED` 改写成已完成。

## 1. 当前运行拓扑

当前产品运行时由 `factoryguard-supervisor + 6 个直接子模块` 组成，共七个独立 C++ 进程：

```text
factoryguard-supervisor
├── fg-core      浏览器 HTTP/WS、业务编排、HLS/证据字节代理、固定快照 Agent
├── fg-data      唯一 SQLite、权限、险情、审计、Outbox、秘密密文
├── fg-device    设备协议、发现、媒体票据
├── fg-media     RTSP/RTP、系统 libav、录像、HLS、MP4 所有权
├── fg-ops       Linux /proc、主机指标、健康快照和阈值
└── fg-egress    LLM、Webhook、SMTP、短信 allow-list 出站
```

- supervisor 只管理生命周期，不代理业务请求。
- `fg-core` 是唯一浏览器入口和业务编排节点。
- 业务模块只通过受权限保护的 Unix Domain Socket 与 `fg-core` 通信，形成星型拓扑。
- 模块之间不直接调用、不共享源码、不共享内存、不共享编译接口库。
- Python 只允许作为模拟器、黑盒测试和开发工具，不属于产品进程树。

## 2. 当前实现状态

| 能力 | 状态 | 当前事实 |
| --- | --- | --- |
| 七个独立 CMake 工程 | 已建立 | supervisor、fg-core、fg-data、fg-device、fg-media、fg-ops、fg-egress 均可独立构建 |
| supervisor 进程管理骨架 | 已实现主要能力 | 已支持 JSON manifest、依赖顺序、独立进程组、doctor 就绪门禁、启动/停止/重启、PID 文件、日志和 socket 清理；supervisor manifest 拉起六个直接子模块与正常停止资源回收已通过短时黑盒流程；子模块连续两次 SIGKILL 后独立重启、PID/socket 回收已通过 supervisor CTest；控制客户端发送后立即断连的 `SIGPIPE` + 缓冲 use-after-free 已修复并通过重复回归；磁盘满、模块服务端半关闭、慢客户端和 supervisor 自身故障未验证 |
| fg-core HTTP/WebSocket | 已实现主要路由 | bootstrap、登录、会话、CSRF、频道、设备、事件/险情、HLS、证据下载和 WebSocket 已有代码与 selftest |
| fg-core 用户/权限 API | 已实现主要路由 | 已提供用户查询/创建、权限目录、逐用户权限写入和场所范围写入；写路由要求会话、CSRF 和 root，并注入真实请求者身份 |
| fg-core 运维 API | 已实现主要路由 | `/api/ops/status`、`/metrics`、`/alerts`、告警确认和模块重启已接入；非 root 响应裁剪与告警确认语义仍需黑盒验收 |
| C++ 固定快照 Agent | 已实现主要能力 | 快照、固定 JSON validator、fg-data 持久化、`fg-core` HTTP/WS 编排、Provider 管理路由、Provider 报告编排和固定意图问询已接入；规则模式、Provider 模式、非法输出降级、tool 字段拒绝、六意图分类和 citation/coverage 已有本地 CTest，问询前端与越权路径已有 Playwright；DeepSeek 官方 `deepseek-flash` 的 `chat_completions` 与 `responses` 已完成真实外部 smoke，其他企业 Provider、余额/限流和现场网络未验收 |
| fg-egress 外部发送 | 部分实现 | Webhook、Provider LLM、SMTP 和短信 HTTP JSON 传输已实现并有 selftest；邮件草稿/自审核/一次性确认/Outbox 投递也已由 fg-core/fg-data CTest 覆盖。DeepSeek 官方 `deepseek-flash` 双格式已验证；SMTP 仍仅完成本地 SMTPS TLS 夹具，其他企业服务器/网关、STARTTLS 过程夹具、前端邮件操作页和现场投递未验收 |
| fg-data 持久化 | 已实现主要命令 | 唯一 SQLite、root 初始化、会话、权限、险情、证据、审计、Outbox、Agent 持久化和秘密密文已有实现 |
| fg-device 设备面 | 已实现原型 | 模拟发现、媒体票据和设备事件候选方法已实现；真实厂商矩阵未验证 |
| fg-media 媒体面 | 已实现原型 | 直接链接 Ubuntu 系统 libav，HLS、视频 MP4 证据和字节读取已有实现；合成 RTSP 的首分片 H.264+AAC、AAC 解码和 30 分钟四路采样已验证，真实摄像头、音频编码矩阵和两小时稳定性未验证 |
| fg-ops 主机指标 | 已实现原型 | 读取 Linux `/proc` 和 `statvfs` 风格主机快照；`/health` 已聚合七个进程，真实故障注入和长期稳定性未验证 |
| 统一 v2 帧协议 | 已建立 | fg-core、fg-data、fg-device、fg-media、fg-ops、fg-egress 与 supervisor 使用 8 字节 typed v2 帧；媒体二进制使用 transfer UUID、BINARY_CHUNK 和 BINARY_END；v1 仅保留显式兼容测试 |
| Python 退出产品运行时 | 已完成（产品栈） | `python/` 产品栈已从仓库删除；Python 只保留在 `test/simulators/` 和测试工具中。supervisor manifest 拉起六个直接子模块、启动/停止脚本和正常短时回收已通过黑盒流程 |
| Ubuntu 26.04 预编译 tar.gz | 已验证（当前交付路径） | `scripts/package_linux.sh` 组装七个 C++ ELF、Vue 生产构建、systemd unit、安装器、卸载器和运维脚本；最终 clean 包完成包内 `SHA256SUMS`、preflight、七进程 smoke、`--no-start` 安装、systemd enabled/active、监听配置、卸载前备份、完整清理、重装哨兵恢复和恢复后启动。实际 commit、大小和 SHA-256 以 `BUILD-INFO.txt` 与同级 `.sha256` 为准 |
| Linux `.deb` 安装包原型 | 历史版本已验证；当前修订待验收 | `scripts/package_deb.sh` 组装七个 C++ ELF、Vue 构建、systemd unit、系统用户声明、`factoryguardctl` 和 conffile。历史 clean worktree `d7d159e` 构建的 `3.0.0-5` 已完成包内 smoke，并在 Ubuntu 26.04.1 主机完成真实安装与覆盖升级；systemd enabled/active，七进程 READY，health 与 bootstrap 状态正常。监听地址可由 conffile 配置，绑定通配地址时强制要求 `FG_PUBLIC_ORIGIN`；维护脚本回归覆盖安装用户家目录备份、失败保留与重试、成功备份后清理数据及安装内容、重复卸载、账号来源保护和 `/etc/factoryguard/.uninstall-backup-root` 权限。当前 `3.0.0-6` 已由 dirty worktree `9ed1ea91bfd5` 在 Ubuntu 26.04.1 原生组装，并通过包结构、7 个 ELF、BUILD-INFO 和 SHA-256 检查；尚未运行包内 smoke，未执行安装、升级、真实 purge 或跨 LTS 验收 |

状态含义：

- `已建立`：代码、CMake、入口和最小测试存在。
- `部分实现`：主路径存在，但路由、协议、测试或错误处理不完整。
- `未接入`：底层模块已有能力，但 `fg-core`/产品入口没有形成可验证路径。
- `未完成`：不能作为验收事实。

## 3. 当前 fg-core 路由

已存在并可被前端调用的路由：

```text
GET  /health
GET  /api/bootstrap/status
POST /api/bootstrap/root
POST /api/auth/login
POST /api/auth/logout
GET  /api/me
GET  /api/sites
GET  /api/channels
POST /api/channels/{id}/hls-session
GET  /api/hls/{session}/index.m3u8
GET  /api/hls/{session}/{segment}
GET  /api/devices
POST /api/devices/discover
POST /api/devices/import
PUT  /api/devices/{id}
POST /api/events/ingest
GET  /api/incidents
GET  /api/incidents/{id}
POST /api/incidents/{id}/actions
GET  /api/incidents/{id}/evidence/{evidenceId}/download
HEAD /api/incidents/{id}/evidence/{evidenceId}/download
GET  /api/users
POST /api/users
GET  /api/permissions
GET  /api/users/{id}/permissions
PUT  /api/users/{id}/permissions
PUT  /api/users/{id}/scopes
GET  /api/audit
GET  /api/ops/status
GET  /api/ops/metrics
GET  /api/ops/alerts
POST /api/ops/alerts/{id}/ack
POST /api/ops/modules/{name}/restart
GET  /api/system/integrity
POST /api/system/backup
GET  /api/agent/situation
POST /api/agent/reports/run  # 必须携带 Idempotency-Key；支持同键重放
GET  /api/agent/reports
GET  /api/agent/reports/{id}
GET  /api/agent/findings
GET  /api/agent/provider
PUT  /api/agent/provider
POST /api/agent/provider/test
POST /api/agent/notifications/email/draft
GET  /api/agent/notifications/email/{id}
POST /api/agent/notifications/email/send
WS   /ws/events
```

邮件通知后端路由已接入，并由 fg-core/fg-data CTest 覆盖内容策略自审核、一次性确认、Outbox 投递和状态持久化；前端邮件操作页、真实企业 SMTP/网关和现场投递回执尚未验收。

`/api/agent/query`、tool schema、tool-call loop、自由文本查询和自动处置路由不得新增。

## 3.1 本阶段实施顺序

纯 C++ 产品化按以下顺序收口。每一步必须有独立代码差异、CTest 或黑盒证据，并在完成后再更新本表。

| 增量 | 目标 | 完成门禁 |
| --- | --- | --- |
| 文档基线 | 明确“已实现 / 部分实现 / 目标”和纯 C++ 进程树 | ADR、状态文档、模块 README、契约不互相矛盾 |
| 用户与权限 | `fg-data` 严格校验用户、权限键和场所；`fg-core` 暴露写路由 | 写路由、单 root、逐用户权限和场所范围已通过短时黑盒流程 |
| 运维与系统 API | `fg-core` 聚合 data/device/media/ops/egress/health，并提供 ops/system 路由 | ops 路由、聚合 health、system integrity 和 runtime-only backup 已通过短时黑盒流程 |
| 固定快照 Agent | 快照、固定提示词、固定 JSON、validator、规则降级、Provider 调用、固定意图问询、持久化与 WS 通知 | 规则模式、tool 字段拒绝、report 查询和 WS 广播已通过短时黑盒流程；Provider 路由、Provider 报告、非法输出降级、六意图问询、citation/coverage、无权限和前端问询边界已有本地 CTest/Playwright；DeepSeek 官方 `deepseek-flash` 双格式已完成真实 smoke，其他企业 Provider、余额/限流未联调 |
| 生命周期 | supervisor manifest 拉起六个直接子模块、依赖就绪、启动/停止顺序、v2 shutdown | 已通过短时黑盒流程；正常停止后 PID、socket 和临时文件回收通过，连续两次 SIGKILL 后独立重启通过 CTest；磁盘满、模块服务端半关闭、慢客户端和 supervisor 自身故障未验证 |
| 全流程 | 四路模拟 RTSP、登录、HLS、事件、险情、证据、权限、WS、Agent | 自动化短时流程通过；30 分钟稳定性采样通过；两小时测试仍标为未执行 |

### 3.2 Agent 的最小语义

本阶段 Agent 不实现自主循环。态势报告和固定意图问询都只使用当前授权快照；问询每次生成新 `snapshotId`，不接收或拼接历史消息。一次运行只做以下确定性动作：

1. `fg-core` 在一个时间窗内读取当前用户可见的状态快照。
2. 将脱敏后的快照事实、固定报告类型和固定提示词拼接成一次请求；不携带历史对话和 tool schema。
3. 若 `fg-egress` 和 LLM 未配置，直接走规则报告。
4. LLM 输出必须是固定 JSON；经过字段白名单、事实引用、敏感信息和处置动词校验。
5. 校验失败进入规则降级，不展示部分 LLM 输出。
6. 报告由 `fg-data` 持久化，浏览器只通过 `fg-core` 查询；Agent 不拥有设备控制或自动处置能力。

## 4. IPC 与协议边界

当前代码的事实：

- fg-core 的 `IpcClient` 默认使用 8 字节 typed v2 帧；fg-data/fg-device/fg-media/fg-ops 的请求处理只接受 v2 JSON 控制帧。
- fg-media 的 HLS/证据字节使用 transfer UUID、64 KiB 以内的 `BINARY_CHUNK`，并以 `BINARY_END` 标记完整传输。
- supervisor 与 fg-egress 同样使用 typed v2；v1 编解码只作为显式兼容测试保留。

已冻结采用统一 8 字节 typed v2 帧：业务模块只接受 v2 JSON 控制帧，supervisor 与各模块管理面也使用 v2。v1 编解码只供显式兼容测试，不是产品默认协议。

正式 manifest 必须声明 `protocol: v2`。无论 UDS shutdown 是否成功，停止路径仍必须保留 SIGTERM、SIGKILL、PID/PGID 复核和资源清理。`fg-core` 管理 UDS 已实现 `ping`、`version.get`、`doctor.get` 和仅允许 supervisor 调用的 `shutdown`；supervisor manifest 拉起六个直接子模块和正常停止回收已通过短时黑盒流程；连续两次 SIGKILL 后独立重启、旧 PID 消失、PID/socket 回收和 restartCount 递增已通过 supervisor CTest。HLS 会话使用 15 分钟空闲 TTL，活跃 playlist/segment 访问会续期；30 分钟持续采样已验证会话不会因固定启动时间被误删。备份目标不可创建或任一在线备份失败时，`fg-data` 会删除本次不完整文件、记录失败审计并返回可重试 `UNAVAILABLE`，`fg-core` 映射为 HTTP 503；整机磁盘满/WAL 写满、模块服务端半关闭、慢客户端和 supervisor 自身故障仍待补验；fg-core IpcClient 已验证响应帧中途断开返回可重试 `UNAVAILABLE`。

## 5. 已验证与未验证

已经记录过的 Ubuntu 验证包括：

- 七个 C++ 工程独立 CMake 配置、构建和 14 项 CTest，全部通过；sanitizer 门禁还要求 `-Wall -Wextra -Wpedantic -Werror`。
- `fg-core-selftest` 的 HTTP、SPA、Keep-Alive、Range/HEAD、分块流、WebSocket、Agent、integrity/backup 成功与 HTTP 503 `UNAVAILABLE` 故障传播夹具。
- fg-data root 初始化、登录、权限、Agent 持久化、双数据库在线备份成功、备份目标不可创建时的明确失败、残留文件清理和失败审计 selftest。
- fg-egress Webhook、Provider LLM、SMTP SMTPS TLS 夹具和短信 HTTP 网关夹具 selftest。
- DeepSeek 官方 `deepseek-flash` 的真实外部 smoke：`chat_completions` 与 `responses` 均通过 Provider 配置持久化、固定快照 LLM 报告、validator、错误 key 降级、恢复、50 项运行时秘密泄漏检查和 5 项静态密钥检查；该结果不覆盖其他企业 Provider、余额、429 限流、代理和现场网络。
- Playwright AI 交互 E2E：真实七进程和 loopback OpenAI-compatible mock Provider 下，浏览器完成 Provider 保存/连接测试、密钥加密保存与明文泄漏扫描、固定快照 AI 报告、finding/citation、固定意图连续问询、注入边界、无权限 403，以及关闭 AI 后规则降级；mock Provider 是测试工具，不代表真实厂商联调。
- `agent-dialogue-selftest` 与 fg-core CTest：六种固定意图、问题长度、额外字段、跨场所以及 citation/coverage/危险文本 validator 覆盖；连续问询生成不同快照，聊天正文不持久化。
- supervisor `sigkillRestartsCleanly` CTest：子模块连续两次 SIGKILL 后独立重启，旧 PID 消失、PID/socket 回收、`restartCount` 递增，最终正常停止并回收全部资源。
- fg-core `v2PeerCloseMidFrameIsRetryable` CTest：UDS 对端在响应帧中途断开时，客户端返回可重试 `UNAVAILABLE`，不把截断帧当成成功响应。
- 历史质量门禁记录：ASan/UBSan/LSan 与 Valgrind Memcheck 均完成七工程，当时为 12/12 CTest；clang-tidy 高信号规则零发现；Playwright Chromium 驱动真实七进程完成初始化、权限、导航、AI Provider 报告、规则降级、登出/登录和 reload 旅程。
- 项目内固定 Node.js 26.14.0、Python 3.14.10 和 Playwright 1.65.2；2026-12-07 复跑 Ruff、mypy 15 个源文件、pytest 46 项、Vue 生产构建和 `./test/scripts/verify_linux.sh`（7/7 模块、14/14 CTest）。
- `test/simulators/stability_test.py --hours 0.5 --interval 30` 的 30 分钟四路稳定性采样：60 个采样点，健康/HLS 失败采样均为 0，证据 READY、完整性和备份通过，临时资源回收完成；不替代两小时测试。
- 2026-12-04 复跑 `test/simulators/full_flow_smoke.py` 的七进程短时全流程：正式 manifest、4 路合成 RTSP/HLS、首分片 H.264+AAC 检测与 AAC 实际解码、险情 `70eadf31-02d8-475d-a3b9-3642d74adbba`、10656289 字节视频 MP4 证据、HEAD/Range/SHA-256/审计、权限化 WebSocket、Agent 规则报告 `019685cf-3bb2-42d7-90a7-fc3c8059098a`、integrity/backup `20261204120914926`、权限/场所边界和正常停止回收。
- 最终 clean tar.gz 的包内 7 个 C++ ELF、Vue 构建、`SHA256SUMS`、依赖预检、`/health`、`/api/bootstrap/status` 和停止回收通过；本机生命周期验证了 `--no-start` 安装、`0.0.0.0:9995` 监听、七进程 READY、卸载前备份与 `SHA256SUMS`、安装内容完整清理、重装、恢复哨兵数据和恢复后启动。升级/回滚和另一台干净主机仍未验证；包内 smoke 不启动四路模拟源，也不执行事件、证据或稳定性测试。
- 历史 `FG_DEB_REVISION=5 ./scripts/package_deb.sh --skip-build --smoke` 在 clean worktree `d7d159e` 上复用已通过的七模块和 Vue 构建产物，重新完成维护脚本回归、包内七进程 smoke、停止回收和 SHA-256 校验；最终包为 `factoryguard_3.0.0-5_amd64.deb`，SHA-256 为 `e5a1734f12e18279eddd1b6e1c137b2755f7a9c9e4d433da618b0826126e9663`。同一主机此前已完成 `3.0.0-4 → 3.0.0-5` 覆盖升级，最终包又执行了 `3.0.0-5` 覆盖重装；systemd 为 enabled/active，七进程 READY，`127.0.0.1:9995` 的 `/health` 返回 HTTP 200，`/api/bootstrap/status` 显示 `initialized=false`、`keyRequired=true`。历史 `3.0.0-3` 安装与升级证据保留在验收报告。
- 2026-12-03 当前工作树在 Ubuntu 24.04.5 与 Ubuntu 26.04.1 隔离容器中以 `--build-only` 完成 7/7 模块从零编译，均输出 `ctest=skipped`；本轮未运行 CTest。
- 历史 `test/scripts/test_cpp_linux_matrix.sh` 曾在 Ubuntu 26.04.1 上从全新目录完成 7/7 模块 Release 构建和 12/12 CTest；Ubuntu 24.04、Debian 12、Fedora 43、Arch Linux、openSUSE Tumbleweed 和 AlmaLinux 10.3 的跨发行版记录只作为历史兼容证据保留。当前发布矩阵仅保留 Ubuntu 24.04/26.04 的纯编译门禁，设置 `--build-only` 时不运行 CTest。

仍未验证或未完成：

- 真实摄像头 AAC/非 AAC 编码矩阵、浏览器端音频播放、音画同步和现场时延。
- 真实摄像头、ONVIF/GB/T 28181 厂商兼容矩阵。
- 通用 supervisor fixture 已覆盖子模块连续两次 SIGKILL 后独立重启；备份目标不可创建/在线备份失败语义已有 CTest，但整机磁盘满、SQLite WAL 写满、媒体盘写满、真实 `fg-data`/`fg-media` 特定崩溃语义、模块服务端半关闭、二进制传输中断恢复、慢客户端背压和 supervisor 自身故障仍未验证；fg-core 客户端对响应帧中途断开已有 CTest。
- 两小时稳定性测试；当前仅完成 30 分钟四路稳定性观察。
- 本轮 Ubuntu 24.04/26.04 只完成纯编译，CTest、sanitizer、Valgrind、clang-tidy 和质量门禁未针对当前工作树重新执行；其他 Linux 发行版、Ubuntu 22.04 及更早版本和非 x86_64 架构不进入当前发布矩阵。历史跨发行版构建/CTest 结果不构成当前支持承诺。
- ThreadSanitizer、模糊测试和真实设备并发路径数据竞争检查尚未建立。
- 其他企业 Provider、企业代理、DeepSeek 余额/429 限流、SMTP/短信网关联调、SMTP STARTTLS 过程夹具、AUTH LOGIN/OAuth2、前端邮件操作页和现场投递回执；DeepSeek 官方 `deepseek-flash` 的两种请求格式已验证。
- 最终 tar.gz 的升级/回滚、另一台干净主机安装与卸载恢复、停止失败恢复和动态运行库分发；历史 `.deb` 安装与升级只作参考。跨 Ubuntu LTS 可移植包明确不支持。

## 6. 完成门禁

只有以下条件全部具备，才可把产品运行时标记为“纯 C++ 已完成”：

1. supervisor manifest 启动六个直接子模块（总计七个产品进程），依赖 ready 后才开放 fg-core 监听。
2. 浏览器只访问 fg-core，业务模块只接受 fg-core 的星型 UDS 请求。
3. fg-data 是唯一 SQLite 打开者；fg-media 是唯一媒体/证据文件打开者。
4. fg-core 不直接连接 SQLite、媒体目录、摄像头或外部应用网络。
5. Agent 只有固定快照、固定提示词、固定 JSON、validator 和规则降级。
6. supervisor 使用 UDS shutdown → wait → SIGTERM → wait → SIGKILL → PID 复核 → 文件清理。
7. 短时全流程、停止回收、C++ 编译警告门禁、CTest、sanitizer/Valgrind、clang-tidy、Python 工具检查、Vue 生产构建和 Playwright 均有可复现输出。
8. 两小时稳定性、真实摄像头兼容性和未回归发行版明确列为未验证。

### 6.1 二进制部署测试包门禁

部署测试包只表示“可在兼容 Ubuntu x86_64 环境启动并完成基础自检”，不等于正式发布：

1. 包必须由 clean worktree 构建，归档旁和包内均有 SHA-256 清单。
2. 包内不得包含 Python 产品运行时、数据库、密钥、日志、媒体、证据、FFmpeg CLI、MediaMTX 或构建目录。
3. 包内 `preflight.sh` 必须检查 ELF 动态依赖和 Vue 入口。
4. 包内 `smoke-test.sh` 必须验证七进程启动、健康接口、bootstrap 状态和停止回收。
5. 最终 tar.gz 在另一台干净 Ubuntu 26.04 主机的安装/卸载恢复、升级/回滚、异常故障恢复和跨机器运行库分发必须单独完成，不能由本机覆盖安装或包内 smoke 代替。

## 7. 产品入口约束

- 正式启动入口只能拉起 `factoryguard-supervisor`；不得再由 Python launcher 拉起 FastAPI、Agent 或四个 C++ 模块。
- Python 仅保留在 `test/simulators/`、黑盒测试和开发工具中，可由测试脚本单独启动，但不得成为产品进程的子依赖。
- 浏览器端口只由 `fg-core` 监听；supervisor、data、device、media、ops、egress 不监听 TCP 业务端口。
- 模块参数、运行目录、socket 目录、日志目录和 web 静态目录必须由 manifest/环境变量显式传入，不使用 Windows 路径或 PowerShell 变量。
- 构建统一使用系统 `pkg-config` 发现 libav；SQLite amalgamation 只编译进 `fg-data`。

