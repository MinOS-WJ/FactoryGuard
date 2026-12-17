# FactoryGuard 智守 3.1 Phase 1 实现与验证

> 状态：`IMPLEMENTED / PHASE 1 GATE PASSED`（2026-12-16）
> 分支：`develop`
> 前置文档：[`Phase 0 基线`](FactoryGuard_智守3.1_Phase0基线.md)、[`多源安全接入与 AI 辅助设计基线`](FactoryGuard_智守3.1_多源安全接入与AI辅助设计基线.md)、[`SQLite 迁移设计`](FactoryGuard_智守3.1_SQLite迁移设计.md)
> 历史范围说明：本文记录 2026-12-16 的 Phase 1 门禁。Phase 2 后续已于 2026-12-17 完成，见 [`Phase 2 实现与验证`](FactoryGuard_智守3.1_Phase2实现与验证.md)；本文的未完成项仅代表 Phase 1 门禁时点。
> 结论边界：Phase 1 的 Source、SourceType、凭据、Source 健康、Ingress 认证/幂等/原始消息箱、批量接收和 8 进程运行时已实现并验证；截至 Phase 1 门禁时点，Phase 2 及后续阶段尚未开始，未执行项不得视为通过。

## 1. 已确认的 8 进程架构

3.1 当前产品运行时为 `factoryguard-supervisor + 7 个直接子模块`，共八个纯 C++ 产品进程：

```text
factoryguard-supervisor
├── fg-core
├── fg-data
├── fg-discovery
├── fg-media
├── fg-ops
├── fg-egress
└── fg-agent
```

- `fg-core` 仍是唯一浏览器 HTTP/WebSocket 和外部机器 Ingress 入口；不打开 SQLite、不读取媒体/证据文件、不链接或调用 FFmpeg、不直连摄像头协议。
- `fg-data` 仍是唯一 SQLite 归属；SourceType/Source/Point/凭据/健康、Nonce、原始消息、幂等和审计都由它持久化。
- `fg-media` 仍是唯一媒体/证据文件归属；`fg-discovery` 是数据源发现与摄像头协议归属，返回可改名但注册后 `sourceId` 稳定的 Source 候选。
- `fg-egress` 仍是唯一外部 LLM、Webhook、SMTP 和短信出站边界。
- `fg-agent` 从 `fg-core` 拆出，独立承载固定快照、报告、问句和 Agent 服务端；`fg-core` 只做路由转发和 WebSocket 通知。
- 保留受控白名单直连：`fg-agent` 只能调用 `fg-data`、`fg-discovery`、`fg-media`、`fg-ops`、`fg-egress` 的明确方法；`fg-egress` 只能向 `fg-data` 申请单次 Provider Secret 租约；不新增 `fg-ingress`、`fg-integration`、共享 C++ 接口库或 Python 产品进程。
- 3.0 已归档到 `master:3.0/`，其七进程/`fg-device` 文档保持历史事实，不回溯改写为八进程。

## 2. fg-data Phase 1 实现

### 2.1 前向迁移 V2

实现文件：`cpp/fg-data/src/migrations.cpp`。

- 目标 schema version 为 `2`，同时更新 `schema_version` 与 `PRAGMA user_version`。
- 新建 `migration_history`、`source_type`、`source_type_version`、`source`、`source_point`、`source_credential`、`source_health`、`ingress_message`、`ingress_nonce`。
- 迁移前使用 SQLite Backup API 备份 `factoryguard.db` 和 `agent_scheduler.db` 到 `dataDir/backups/`：目录 `0700`、文件 `0600`、fsync、独立只读连接 `PRAGMA integrity_check`、关键表读取、文件大小和 SHA-256 记录到 `migration_history.backup_metadata`。
- 迁移在单个 `BEGIN IMMEDIATE` 事务中执行；全部表、索引、内置 SourceType 种子、旧表行数/外键校验通过后，最后才写 `COMPLETED` 和版本号。
- 失败时回滚并记录脱敏失败码；启动时拒绝未来版本、校验和不一致、`RUNNING` 残留、半迁移对象和 `schema_version`/`user_version` 不一致。
- 内置 `camera`、`video_analytics`、`fire_alarm`、`water_level`、`manual_report` 五个 SourceType；`source_type_version` 不可原地更新，被 Source 引用的版本不可删除。
- **Phase 1 未修改** `raw_event.channel_id`、`standard_event.channel_id`、`incident.channel_id`、`evidence_clip.channel_id` 的旧 `NOT NULL` 约束；这些属于 Phase 3，仍为 `TARGET / NOT IMPLEMENTED`。

### 2.2 Source、凭据与健康

实现文件：`cpp/fg-data/src/commands_sources.cpp`。

- 支持 `source_type.list/get/create`、`source.list/get/create/update/disable/point.list/health.get`、`source.credential.list/create/rotate/disable`。
- `source.create` 按 SourceType 版本生成 `source_point`，固定 `Site/Area` 绑定，允许编辑展示名/元数据但保持 `sourceId` 稳定。
- root 拥有全部权限；非 root 的 Source 查看/管理仍按 `source.view` / `source.manage` 与 Site 范围逐项授权。
- Source 凭据创建、轮换、停用仅 root 可执行；`manual_report` 不接受机器 Ingress 凭据。
- Secret 使用现有 `fg-data` AES-256-GCM 与 `0600` 本地主密钥加密保存；新 Secret 仅在创建/轮换当次响应返回，查询、审计、日志、WebSocket 和后续接口不含明文/密文。

### 2.3 Ingress 接收

实现文件：`cpp/fg-data/src/commands_ingress.cpp`。

`ingress.message.accept`、`ingress.batch.accept`、`ingress.receipt.get` 和 `ingress.nonce.prune` 由 `fg-data` 执行：

1. 查询 Source、不可变 SourceType Manifest、凭据密文和状态；
2. 在内存中解密 Secret，使用常量时间 HMAC-SHA256 校验；
3. 校验时间窗、Nonce、Source 启用状态、allowed CIDRs 和 Source/Site/Area 绑定；
4. 校验 SourceType 版本、消息类型能力、点声明、单位、范围、事件映射、扩展和未知顶层字段；
5. 在同一事务中完成 `ingress_nonce`、`ingress_message` 原始 body、headers 摘要和 receipt 写入；`messageId` 幂等以 `(source_id, message_id)` 唯一约束和正文摘要保护；
6. 合法重试返回原 receipt（`duplicate=true`），冲突返回 `CONFLICT`，重复 Nonce 返回 `UNAUTHORIZED`；批量逐项独立处理并返回部分成功结果；
7. 按 Source 进行滑动窗口限流，单条超限返回 `RATE_LIMITED`（HTTP 429），批量对应项返回 `REJECTED/RATE_LIMITED`；
8. 更新 Source 健康计数、最近错误码、序号缺号和延迟平均值；原始 body 保留在 `ingress_message.raw_body`，不进入审计或日志。

`mTLS` 备注：当前 HTTP 监听器没有客户端证书验证接口；设置 `mtlsFingerprint` 的凭据采用 fail-closed，返回 `FORBIDDEN`，不会退化为仅 HMAC。客户端证书验证仍为后续目标，不得宣称已实现。

## 3. fg-core HTTP 编排

实现文件：`cpp/fg-core/src/core_server.cpp`。

| Method | Path | 实现状态 |
| --- | --- | --- |
| GET/POST | `/api/source-types` | 已实现；GET 登录只读，POST root |
| GET/POST | `/api/sources` | 已实现；Site 范围控制 |
| GET/PUT | `/api/sources/{id}` | 已实现；SourceType 不可原地修改 |
| GET | `/api/sources/{id}/health` | 已实现 |
| POST | `/api/sources/{id}/disable` | 已实现；root-only |
| POST | `/api/sources/{id}/credentials` | 已实现；root-only，一次性返回 Secret |
| POST | `/api/sources/{id}/rotate-credential` | 已实现；root-only，一次性返回 Secret |
| POST | `/api/sources/{id}/credentials/{credentialId}/disable` | 已实现；root-only |
| POST | `/api/sources/discover` | 已实现；转发 `fg-discovery` 的 `source.discover` |
| POST | `/api/ingress/v1/messages` | 已实现；202/200/4xx/422/429 |
| POST | `/api/ingress/v1/batches` | 已实现；顶层错误整体拒绝，逐项部分成功 |
| GET | `/api/ingress/v1/receipts/{id}` | 已实现；root 会话或 Source 签名 |

`fg-core` 对 Ingress 校验 Content-Type（仅 `application/json` 或 `application/*+json`，charset 仅接受 UTF-8）、1 MiB 限制、UTF-8、JSON 语法、深度 12；将限长 raw body、认证头、remote address、traceId 交给 `fg-data`。`fg-core` 不读取、缓存或解密已存 Secret；一次性 Secret 仅在 root 创建/轮换响应中透传，并设置 `Cache-Control: no-store` 与 `Pragma: no-cache`。

## 4. 本轮验证结果

验证日期：2026-12-16，环境 Ubuntu 26.04.1 x86_64，GCC 15.2.0、CMake 4.2.3、Qt 6.10.2、OpenSSL 3.5.5、libav 62.3.100。

### 4.1 构建与 CTest

- 使用 `test/scripts/test_cpp_linux_matrix.sh --build-only --keep-build` 在 `/tmp/fg-matrix-build` 从零配置构建八个独立工程：**8/8 通过**。
- 对 clean 构建逐工程执行 CTest：**15/15 通过**（supervisor 1、fg-core 4、fg-data 4、fg-discovery 1、fg-media 1、fg-ops 1、fg-egress 1、fg-agent 2）。
- `fg-data-phase1-selftest` 覆盖迁移前备份/校验、备份失败、事务回滚与重试、半迁移/运行中/校验和不一致/版本标记拒绝、SourceType 不可变、Source/凭据权限和 Secret 泄漏、Ingress 正负向、Nonce、幂等、冲突、跨 Source/Site/Area、批量部分成功、限流和审计脱敏。

### 4.2 Phase 1 真实 8 进程黑盒

命令（沙箱外执行，使用真实 UDS、本地端口和进程树）：

```bash
test/runtime/python-venv/bin/python test/simulators/phase1_blackbox.py --bin-root /tmp/fg31-bins
```

结果：

```json
{"candidateCount": 6, "concurrentDuplicates": 7, "processes": 8, "providerLease": true, "rateLimited": 5, "sourceTypes": 5}
```

覆盖真实 8 进程启动、root 凭据创建/轮换、Source 健康、合法重试、并发同 `messageId`、批量部分成功、限流 429、Discovery 候选、Provider Secret 单次租约和运行时文件 Secret/签名泄漏扫描。

### 4.3 3.0 回归门禁

- `test/simulators/full_flow_smoke.py`：**通过**。8 个唯一 C++ PID、仅 `fg-core` 监听产品 TCP、仅 `fg-data` 打开 SQLite；4 路 HLS 含 H.264+AAC，AAC 可解码；险情 `60a1f32b-075e-461d-8548-84e54cf29426`，MP4 证据 `10656289` 字节，Agent 规则报告 `6048e52e-0281-4265-b242-0c8c52fbc96a`，integrity/backup、权限边界和停止回收均通过。
- `test/scripts/test_web_e2e.sh`：**通过（Playwright Chromium 1 passed，1.2m）**；真实 8 进程运行、登录、ONVIF/数据源发现、HLS 预览、Provider 保存、Agent 报告、WebSocket、权限和停止回收均通过。
- 前端和 Python 质量检查：Ruff 通过、mypy 16 个源文件通过、pytest **46 passed**、Vue/TypeScript 生产构建通过。

说明：最终已在 2026-12-16 以 `FG_VERIFY_BUILD_ROOT=/tmp/fg-verify-build test/scripts/verify_linux.sh` 完整执行通过：8/8 工程 clean 构建、15/15 CTest、Ruff/mypy/pytest（46 passed）和 Vue 生产构建均通过，脚本输出 `FactoryGuard Linux verification passed`。

## 5. 截至 Phase 1 门禁时的未完成项

- mTLS 客户端证书验证和证书到 `mtlsFingerprint` 的绑定：当前 fail-closed，未实现。
- Web Source 管理 UI：当前控制台仍以 3.0 设备和频道视图为主；Source/Ingress 管理界面为 `TARGET / NOT IMPLEMENTED`。
- Phase 2（截至 Phase 1 门禁时尚未开始，后续已于 2026-12-17 完成）：`telemetry_sample`、`standard_event`、阈值/持续时间/两源规则、状态恢复和触发去重当时未实现。
- Phase 3：旧表 `NOT NULL` 重建、旧险情区域回填、`incident_source`、多源证据和统一时间线未实现；本轮未触碰旧表约束。
- 真实摄像头/厂商 ONVIF/GB/T 28181 矩阵、两小时稳定性、真实企业 Provider/SMTP/短信网关、另一台干净 Ubuntu 26.04 主机安装/卸载恢复、3.1 正式安装包与生命周期验证均未执行。
- `ingress.raw.get` 仍属于后续受控重试能力，Phase 1/2 均未实现；`telemetry-v1` 与 `risk-rule-v1` 的后端部分已由后续 Phase 2 实现，`incident-assist-v1` 仍为 `TARGET / NOT IMPLEMENTED`。

## 6. 运行入口

```bash
# 完整基础门禁：八工程 clean 构建、15/15 CTest、Ruff/mypy/pytest、Vue 构建
FG_VERIFY_BUILD_ROOT=/tmp/fg-verify-build test/scripts/verify_linux.sh

# 也可单独执行 clean 构建（不运行 CTest）
FG_MATRIX_BUILD_ROOT=/tmp/fg-matrix-build test/scripts/test_cpp_linux_matrix.sh --build-only --keep-build

# 逐工程 CTest（需在可创建 Unix Domain Socket 的沙箱外运行）
ctest --test-dir /tmp/fg-matrix-build/fg-data --output-on-failure

# Phase 1 真实 8 进程黑盒
test/runtime/python-venv/bin/python test/simulators/phase1_blackbox.py --bin-root /tmp/fg31-bins

# 3.0 回归
test/runtime/python-venv/bin/python test/simulators/full_flow_smoke.py --bin-dir /tmp/fg31-bins
FG_BIN_DIR=/tmp/fg31-bins test/scripts/test_web_e2e.sh
```

本文验证结论仅覆盖 Phase 1；Phase 2 后续门禁结果见 [`FactoryGuard_智守3.1_Phase2实现与验证.md`](FactoryGuard_智守3.1_Phase2实现与验证.md)，不得以本文的 Phase 1 结果替代后续阶段验收。
