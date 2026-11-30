# FactoryGuard 智守 3.0 四日开发任务书｜C++ A（fg-data / fg-ops）

> 文档版本：V1.4
> 编写日期：2026-11-28
> 修订日期：2026-11-30
> 执行周期：2026-11-28 至 2026-12-01（D1～D4）
> 工作目录：`/home/fgdev/workspace/FactoryGuard`
> 上游依据：`FactoryGuard_智守3.0开发目标与实施计划.md` V3.7、`FactoryGuard_智守3.0_数据流与业务设计.md` V2.6
> 角色定位：C++ 数据和运维小头，负责唯一 SQLite 模块和当前运维快照模块
> 平台基线：Ubuntu 26.04.1 x64；不使用 Windows 工具链或运行时。

> 执行状态说明：本清单保留四日开发目标，不表示其中的两小时稳定性测试已在本轮重新执行。当前 Linux-only 清理轮次只执行可重复的构建、静态检查和最小测试。

## 1. 四天结果定义

你负责让 Python 业务层“有数据可查、有事务可写、有健康可看”，不负责媒体和协议接入。

```text
fg-data：唯一 SQLite 访问者
  ├── factoryguard.db
  └── agent_scheduler.db

fg-ops：当前指标快照和阈值判断
  └── 不打开数据库，不写媒体文件
```

D2 12:00 前必须提供可登录、可读取频道、可创建险情的数据接口。
D4 结束前 `fg-data` 和 `fg-ops` 都必须能独立编译、独立启动、独立重启，并支撑 4 路模拟频道连续运行 2 小时。

## 2. 优先级和冻结范围

### P0 必须完成

- `fg-data` 独立 CMake 子项目，拥有独立 Unix Domain Socket、公开接口、测试和 `doctor`。
- `factoryguard.db` 与 `agent_scheduler.db` 两套 schema、迁移、事务和 WAL。
- 唯一应用 root、权限点目录、用户权限、场所范围和会话。
- 登录、当前用户、频道查询、险情创建/查询/状态转换、证据状态、审计。
- Agent 任务、运行、报告、工具调用和任务置顶数据。
- Outbox 领取与完成，供 Python 派发。
- `fg-ops` 独立模块：接收各模块 doctor、采集主机指标、输出当前状态和告警摘要。
- Python 不直接访问任何 SQLite；其他 C++ 模块不链接 SQLite。

### P1 应该完成

- 告警规则持久化、恢复状态、分钟聚合。
- 备份、恢复、`integrity_check`。
- 慢查询日志、幂等结果查询和更完整的审计。

### P2 主动延期

- 复杂报表 SQL、多级数据仓库、跨机同步。
- 大规模性能调优和 32 路压力测试。

## 3. 开发环境要求

### 3.1 Ubuntu 原生 C++ 工具链

```text
系统：Ubuntu 26.04.1 x64
GCC/G++：15.2
CMake：4.2.3
Ninja：1.13.2
pkg-config：2.5.1
Qt：6.10.2（Ubuntu 系统包）
OpenSSL：3.5.5（Ubuntu 系统包）
标准：C++20
```

建议两个模块均只依赖 Qt Core/Concurrent 和 Linux 系统开发库；不创建共享 C++ 基础库。

```bash
sudo apt install -y build-essential cmake ninja-build pkg-config \
  qt6-base-dev libssl-dev
```

Qt 和 OpenSSL 分别由 `find_package(Qt6)`、`find_package(OpenSSL)` 从 Ubuntu 系统目录解析；不要设置指向 Windows SDK 的 `CMAKE_PREFIX_PATH`。

### 3.2 SQLite amalgamation

当前开发阶段明确不启用应用层 SQLite 加密，不引入 SQLCipher。

使用仓库内固定的 SQLite 3.54.1 amalgamation：

```text
cpp/fg-data/
  third_party/sqlite/sqlite3.c
  third_party/sqlite/sqlite3.h
  third_party/sqlite/sqlite3ext.h
  third_party/sqlite/LICENSE.txt
  third_party/sqlite/VERSION.txt
  third_party/sqlite/SHA256SUMS.txt
```

要求：

- 已固定 SQLite 3.54.1，来源包 SHA256 为 `0A9C8E34352DAD46006AA82836D5383BFF9DC6BC9CE5A60553C05AA30E6AD1F9`。
- 只有 `fg-data` 编译并使用该 amalgamation；不使用系统 libsqlite、SQLCipher 或 SQLite CLI 作为产品路径。
- 其他 C++ 模块和 Python 不得链接、打开或持有 SQLite。

### 3.3 密码和外部服务密钥

- 密码哈希优先使用 Argon2id；若四天内无法接入可用 Argon2id 库，演示版允许使用 OpenSSL PBKDF2-HMAC-SHA256 作为临时兼容层，但必须在代码和报告中标记 `TODO: production hash review`。
- 当前 SQLite 不使用数据库密钥，数据库路径由 `fg-data` 配置读取。
- AES-256-GCM 通过 OpenSSL 调用；不要把密钥写进日志或 `doctor`。
- `fg-data` 只负责配置和密钥的加密存储及单次取用，不执行 LLM、Webhook、SMTP 或短信网络请求；这些请求全部由 Python 发起。

### 3.4 目录所有权

| 目录 | 归属 | 约束 |
| --- | --- | --- |
| `cpp/fg-data/` | C++ A | 唯一 SQLite 访问模块 |
| `cpp/fg-ops/` | C++ A | 只采集、判断、返回快照 |
| `cpp/fg-device/`、`cpp/fg-media/` | C++ B | 不进入其源码目录 |
| `python/`、`contracts/` | 队长 | 按冻结契约调用，不自行改接口 |
| `web/` | 前端成员 | 不直接连接数据库或 IPC |

## 4. 固定接口基线

### 4.1 Unix Domain Socket 和消息

IPC 目录 `<IPC_DIR>` 按顺序解析：`$FG_IPC_DIR`；未设置时 `$XDG_RUNTIME_DIR/factoryguard`；若 `XDG_RUNTIME_DIR` 也未设置则为 `/tmp/factoryguard-$UID`。

- `fg-data`：`<IPC_DIR>/factoryguard-data.sock`
- `fg-ops`：`<IPC_DIR>/factoryguard-ops.sock`
- 控制帧：4 字节 little-endian 长度 + UTF-8 JSON。
- 每模块实现：`ping`、`version.get`、`doctor.get`、`shutdown`。

`doctor.get` 返回模块名、版本、PID、状态、启动时间、检查项、依赖、最近错误和能力列表。
状态：`STARTING / READY / DEGRADED / FAILED / STOPPING`。

### 4.2 `fg-data` 最小命令集

必须按冻结后的字段契约实现：

| 域 | 命令 |
| --- | --- |
| 启动 | `system.bootstrap`、`system.health` |
| 认证 | `auth.login`、`auth.validate`、`auth.logout` |
| 权限 | `authz.catalog`、`authz.check`、`user.list`、`user.permission.set`、`user.scope.set` |
| 拓扑 | `topology.sites`、`topology.channels`、`topology.channel.get` |
| 险情 | `incident.list`、`incident.detail`、`incident.create`、`incident.transition` |
| 证据 | `evidence.status`、`evidence.lookup`、`evidence.update` |
| 录像索引 | `recording.segment.complete`、`media.timeline` |
| Agent | `agent.tool_schema`、`agent.tool_query`、`agent.context.install/revoke`、`agent.task_upsert`、`agent.run.begin`、`agent.run.finish`、`agent.report_create`、`agent.schedule_due` |
| 运维数据 | `ops.ingest_batch`、`ops.metrics.query`、`ops.alert.ack`、`ops.alert_rule.command` |
| 外部服务配置存储 | `provider.config.get/set`、`provider.secret.get`、`integration.secret.get` |
| 消息 | `outbox.claim`、`outbox.complete` |
| 审计 | `audit.append`、`audit.query` |

`fg-data` 至少提供 Agent Tool：`incident.list`、`incident.detail`、`evidence.status`。
`evidence.lookup` 返回短期 `evidence_ticket`，不能把文件路径直接返回给 Python。

### 4.3 `fg-ops` 最小命令集

| 命令 | 说明 |
| --- | --- |
| `ops.ingest_health` | 接收 Python 汇总的各模块 doctor |
| `ops.status` | 返回当前主机、模块、SQLite、媒体健康摘要 |
| `ops.rules.apply` | 接收已持久化告警规则并重建内存规则 |
| `ops.snapshot.pull` | Python 拉取要写入 `fg-data` 的指标批次 |
| `agent.tool_schema` / `agent.tool_query` | 提供 `ops.snapshot` 只读工具 |
| `agent.context.install` / `agent.context.revoke` | 安装或撤销本模块 Agent Tool 上下文令牌 |

`fg-ops` 不调用 `fg-data`，不打开 SQLite；历史和告警状态由 Python 编排 `fg-data` 持久化。

## 5. 数据模型范围

### 5.1 `factoryguard.db` 最小表

```text
app_user, permission, user_permission, user_site_scope, auth_session,
site, area, device, channel,
incident, incident_event, incident_action,
evidence_clip, recording_segment,
ops_metric_sample, ops_metric_rollup_1m, ops_alert_rule, ops_alert,
outbox_message, audit_log, idempotency_record,
provider_config, integration_secret
```

### 5.2 `agent_scheduler.db` 最小表

```text
agent_task, agent_schedule, agent_run, agent_tool_call,
agent_finding, agent_report, agent_report_citation,
assistant_conversation, assistant_message, assistant_citation
```

两个文件都由 `fg-data` 管理，独立备份、独立完整性检查，不做跨文件事务。
跨文件关系只做逻辑引用，写入前校验，不建立跨数据库外键。

### 5.3 必做约束

- `app_user.is_root=1` 唯一部分索引，全系统只能一个 root。
- root 不可删除、不可停用、不可降权。
- 普通账号默认无权限；只有 root 可写 `user_permission` 和 `user_site_scope`。
- `permission.is_management` 只用于界面标签，不参与鉴权。
- `ops.server.detail` 和 `ops.media.view` 必须叠加 `ops.server.view`。
- `evidence.export` 与 `evidence.view` 分离。
- 同一幂等键只产生一次业务结果。

## 6. 四日工作清单

### D1：SQLite 骨架、root 和 doctor

目标：`fg-data` 能独立启动并完成数据库初始化；`fg-ops` 能独立返回 doctor。

- [ ] 建立 `cpp/fg-data/CMakeLists.txt`、`include/`、`src/`、`tests/`。
- [ ] 建立 `cpp/fg-ops/CMakeLists.txt`、`include/`、`src/`、`tests/`。
- [ ] 两个模块各自实现 Unix Domain Socket、JSON 消息帧、`ping/version.get/doctor.get/shutdown`。
- [ ] 初始化两个 SQLite 文件，完成 schema 版本表和最小迁移。
- [ ] 建立唯一 root 部分唯一索引和 root 删除/停用保护。
- [ ] 建立权限点目录种子数据和 is_management 字段。
- [ ] 创建演示用户、场所、频道和演示数据的 seed 脚本。
- [ ] 实现 `system.bootstrap`，支持首次创建 root 和初始化默认调度计划。
- [ ] 两个模块独立 CMake 配置、编译、CTest。
- [ ] 18:00 联调：Python 可启动两个模块并读取 doctor。

D1 验收：

```bash
cmake -S cpp/fg-data -B cpp/fg-data/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build cpp/fg-data/build
ctest --test-dir cpp/fg-data/build --output-on-failure
cmake -S cpp/fg-ops -B cpp/fg-ops/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build cpp/fg-ops/build
ctest --test-dir cpp/fg-ops/build --output-on-failure
```

- 两个模块都有 READY doctor。
- `fg-data` 迁移可重复执行，二次启动不重复建表。
- 第二个 root 插入被数据库拒绝。

### D2：登录、权限、频道和险情主链

目标：Python 能登录、读取当前用户、列频道、创建和查询险情。

- [ ] 实现 `auth.login/auth.validate/auth.logout` 和会话表。
- [ ] 实现 `authz.catalog/authz.check`，权限与场所范围联合判断。
- [ ] 实现 `user.list`、`user.permission.set`、`user.scope.set`，仅 root。
- [ ] 实现 `topology.sites/channels/channel.get`，按场所范围裁剪。
- [ ] 实现 `incident.create/list/detail/transition` 的原子事务。
- [ ] 写 `incident_action` 和 `audit_log`；实现幂等结果。
- [ ] 实现 `evidence.status/update` 和 `recording.segment.complete`。
- [ ] 实现 `outbox.claim/complete`。
- [ ] 实现 `provider.config.get/set`、`provider.secret.get`、`integration.secret.get`，密钥使用 AES-256-GCM 加密保存，禁止日志泄露。
- [ ] Python 在 12:00 前完成登录和 `/api/me` 真接口联调。

D2 验收：

- root 可以登录，错误密码被拒绝。
- 非 root 账号无权限时不能读取未授权场所。
- 频道列表来自 `fg-data`，不是 Python 假数据。
- 创建险情后可查询到状态、动作和审计。
- 重复创建请求返回同一结果。

### D3：Agent 数据、证据、运维和告警

目标：`fg-data` 支撑 Agent 报告与证据闭环，`fg-ops` 支撑运维页。

- [ ] 实现 `agent.tool_query` 的 3 个 `fg-data` 工具。
- [ ] `fg-ops` 实现 `ops.snapshot` 只读工具和 `agent.context.install/revoke`。
- [ ] 实现 `agent.run.begin/finish`、`agent.task_upsert`、`agent.report_create`。
- [ ] 实现 `agent.schedule_due`，按时间和启停状态读取到期计划。
- [ ] 实现 `evidence.lookup` 生成 `evidence_ticket`；和 C++ B 对齐票据格式。
- [ ] 实现 `ops.ingest_batch`、`ops.metrics.query`、`ops.alert.ack`。
- [ ] `fg-ops` 采集 CPU、内存、磁盘、网络，接收 Python 汇总的 doctor。
- [ ] `fg-ops` 执行阈值去抖，返回当前健康、告警摘要和能力信息。
- [ ] Python 重启 `fg-ops` 后通过 `ops.rules.apply` 恢复规则。
- [ ] 执行一次 Agent 自动巡检、一次险情证据生成和一次告警确认。

D3 验收：

- Agent 可以读取险情、证据和运维摘要，但不能写业务数据表。
- Agent 任务只能被相同 `owner_service_id` 更新。
- 证据下载票据可被 `fg-media` 验证，Python 看不到文件路径。
- 告警确认写 `factoryguard.db` 并产生审计。

### D4：加固、备份和两小时测试

目标：支撑主链稳定运行，不在最后一天扩大 schema。

- [ ] 完成 WAL、busy_timeout、单写队列、迁移失败回滚。
- [ ] 完成在线备份、恢复和 `integrity_check`。
- [ ] 完成 IPC 超时、错误码、trace_id 和慢事务日志。
- [ ] 完成模块独立重启测试。
- [ ] 验证损坏 `agent_scheduler.db` 不阻断险情主流程。
- [ ] 验证 4 路模拟频道运行期间的鉴权、险情、证据、Agent 和运维查询。
- [ ] 记录 SQLite 锁等待、WAL 大小、磁盘占用和失败原因。
- [ ] 提供 `data/README.md`，说明 DB 文件、备份和恢复方式。

D4 通过条件：

- 两小时的数据库读写无损坏、无不可恢复锁。
- 单次业务事务 P95 ≤ 100 ms。
- 模块独立重启后数据可恢复。
- 备份可用于新进程启动。

## 7. 与其他角色的交付接口

| 对方 | 你提供 | 最晚时间 | 备注 |
| --- | --- | --- | --- |
| 队长 | `auth.login/validate`、`authz.check`、频道、险情、证据、Agent、ops 命令 | D2 12:00 | 先交 P0，再补字段 |
| 队长 | `outbox.claim/complete` | D2 18:00 | Python 负责跨模块派发 |
| C++ B | `evidence_ticket` 格式、`recording.segment.complete` | D3 12:00 | 双方各自实现，不共享源码 |
| 前端 | 稳定 API 返回字段 | D3 18:00 | 字段变更必须通知 |
| 运维 | DB 初始化和备份说明 | D4 12:00 | 不涉及数据库加密或 RAID |

## 8. 交付物

- `cpp/fg-data/` 源码、CMake、公开接口、迁移、测试。
- `cpp/fg-ops/` 源码、CMake、公开接口、测试。
- `factoryguard.db` 与 `agent_scheduler.db` schema/migration。
- SQLite amalgamation 构建说明、版本和许可证。
- seed/bootstrap 脚本。
- 备份恢复脚本和测试记录。
- 两小时稳定性数据。

## 9. 个人验收命令

```bash
# 独立编译
cmake -S cpp/fg-data -B cpp/fg-data/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build cpp/fg-data/build
ctest --test-dir cpp/fg-data/build --output-on-failure

# 模块自检（正式启动参数按接口契约）
FG_BOOTSTRAP_KEY_HASH='<32 位十六进制初始化密钥的 SHA-256>' \
  cpp/fg-data/build/fg-data --selftest --data-dir /tmp/fg-data-manual-selftest

# 数据库完整性：只能通过 fg-data 高层接口或运行中的 Python API 检查
curl -fsS -b /tmp/factoryguard-review.cookies \
  http://127.0.0.1:9995/api/system/integrity
```

## 10. 四天纪律

- 不接受 Python 传任意 SQL、任意表名或任意路径。
- 默认按契约命令实现，不在 D2 后随意改字段。
- 任何跨模块动作都先报告队长，由 Python 编排。
- 数据库加密和软件 RAID 不在 3.0 应用范围，不实现相关 API、监控或验收。
- `fg-ops` 不直接触碰 SQLite 或媒体文件。
