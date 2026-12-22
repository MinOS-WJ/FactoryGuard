# FactoryGuard 智守 3.1 SQLite 迁移设计

> 状态：`PHASE 1 V2 + PHASE 2 V3 FORWARD MIGRATIONS IMPLEMENTED`；Phase 3 旧表重建、统一 Incident 和多源证据为 `TARGET / NOT IMPLEMENTED`
> 适用版本：FactoryGuard 智守 3.1
> 编写日期：2026-12-15
> 基线提交：`735c90a6daa3a598f409e15e2176f448cb6e7001`
> 责任模块：`fg-data`（唯一允许打开 SQLite 的产品模块）

## 1. 目的与范围

本文定义 3.1 从当前 3.0 视频中心数据库向“统一 Source / Ingress / Telemetry / RiskRule / Incident”模型迁移的安全边界、迁移步骤、校验门禁和保留策略。Phase 1 的 V2 前向迁移执行器、迁移前双库备份、`migration_history` 和 Source/Ingress 表已实现并验证；Phase 2 的 V3 前向迁移、遥测/标准事件暂存/规则/状态/触发表已实现并验证。Phase 3 的统一 Incident 表、旧表重建、险情区域回填和多源证据关系仍为 `TARGET / NOT IMPLEMENTED`，不得把后续设计写成已交付能力。

迁移只由 `fg-data` 执行。`fg-core` 不打开数据库、不执行 SQL、不直接读取备份或媒体文件；`fg-media` 不解析传感器数据；`fg-discovery` 不承担工业协议；`fg-agent` 不打开 SQLite。3.1 八进程拓扑、受控白名单 UDS 通信和单 SQLite 边界保持不变，不新增 `fg-integration` 或 `fg-ingress`。

## 2. 当前数据库事实（3.0 基线）

`fg-data` 当前打开两个 SQLite 数据库：

```text
factoryguard.db
agent_scheduler.db
```

当前连接初始化使用：

```sql
PRAGMA journal_mode=WAL;
PRAGMA foreign_keys=ON;
PRAGMA synchronous=NORMAL;
```

当前 `schema_version` 表只有 `version` 和 `applied_at` 两列；迁移主要由 `CREATE TABLE IF NOT EXISTS` 和 `ensureColumn` 组成，尚无事务化版本迁移执行器、`migration_history` 或严格的版本递增框架。现有 `system.backup` 已使用 SQLite Backup API（`sqlite3_backup_init`）输出到 `dataDir/backups`，但该能力不等同于自动迁移前备份。

当前需要调整的旧表约束：

- `raw_event.channel_id` 为 `NOT NULL`；
- `standard_event.channel_id` 为 `NOT NULL`；
- `incident.channel_id` 为 `NOT NULL`；
- `evidence_clip.channel_id` 为 `NOT NULL`。

旧险情的区域推导链为：

```text
incident.channel_id -> channel.device_id -> device.area_id
```

## 3. 不可突破的迁移不变量

1. 迁移前必须先完成可验证的 SQLite Backup API 备份；备份失败时不得开始写生产数据库。
2. 迁移必须在单个事务内完成。任何结构、数据、外键、索引或版本校验失败都必须回滚，不覆盖生产数据。
3. 版本号更新是迁移事务的最后一步；未通过全部校验前不得提升版本。
4. 现有视频险情的数量、ID、标题、描述、状态、严重度、场所、频道关联、动作和证据外键不得丢失。
5. 旧险情 `area_id` 必须从既有 `incident.channel_id -> channel.device_id -> device.area_id` 确定；推导失败必须拒绝整个迁移，不得伪造或猜测区域。
6. `incident.area_id` 迁移后必须为 `NOT NULL`；`incident.channel_id` 可为 `NULL`；`incident.primary_source_id` 可为 `NULL`。
7. `evidence_clip.channel_id` 保持 `NOT NULL`。非视频来源不得伪造频道或摄像头，多源证据通过 `incident_provider_evidence` 扩展。
8. 只有 `fg-data` 访问迁移后的数据库、备份、主密钥和密钥密文；备份不得复制到日志、Git 或公开共享目录。
9. 破坏性回滚和恢复演练只在临时数据库或临时数据目录执行，禁止在正在服务的生产数据库上直接测试。
10. 迁移失败后 `fg-data` 必须拒绝以半迁移状态启动服务，返回稳定错误并保留可恢复状态。

## 4. 迁移前备份

迁移入口必须先执行以下步骤，全部成功后才允许进入结构迁移：

1. 检查目标数据库存在、可读、磁盘空间充足，且不存在未知的未来版本号。
2. 暂停或排空 `fg-data` 写入路径；迁移运行期间不接受业务写入，避免快照与写入交错。
3. 对 `factoryguard.db` 和 `agent_scheduler.db` 分别调用 SQLite Backup API，生成带 UTC 时间戳和随机后缀的迁移前备份，例如：

   ```text
   <dataDir>/backups/pre-3.1-factoryguard-<UTC时间>.db
   <dataDir>/backups/pre-3.1-agent_scheduler-<UTC时间>.db
   ```

4. 备份目录权限维持 `0700`、文件权限 `0600`；备份完成后执行 `fsync`，并使用独立只读连接验证：
   - 文件可打开；
   - `PRAGMA integrity_check` 返回 `ok`；
   - 关键表可读取；
   - 备份文件大小和 SHA-256 已记录到迁移日志（不记录密钥或 payload）。
5. 备份或验证失败时中止迁移并返回 `UNAVAILABLE`；不得继续更改生产数据库。

迁移前的备份不是 3.0 用户备份 UI 的替代品；它属于 `fg-data` 的受保护恢复点，清理策略必须保证至少保留最近一次成功迁移的恢复点。

## 5. 迁移执行器与版本历史

### 5.1 `migration_history`

新增 `migration_history` 表，用于记录每个实际执行的迁移，至少包含：

```text
id                INTEGER PRIMARY KEY AUTOINCREMENT
version           INTEGER NOT NULL UNIQUE
name              TEXT NOT NULL
checksum          TEXT NOT NULL
started_at        TEXT NOT NULL
completed_at      TEXT
status            TEXT NOT NULL CHECK(status IN ('RUNNING','COMPLETED','FAILED'))
failure_code      TEXT
```

约束：

- `version` 单调递增；同一版本只允许一条记录；
- 迁移脚本内容计算稳定校验和；同一版本校验和不一致时拒绝启动；
- `RUNNING`/`FAILED` 只有在事务回滚后才会被观察到，不得将未完成迁移标记为 `COMPLETED`；
- 兼容保留现有 `schema_version` 表，迁移成功时同步写入最新版本；两者不一致且无法解释时拒绝启动。

### 5.2 执行规则

1. 仅由 `fg-data` 在启动阶段或受控维护入口执行，不允许 HTTP 路由直接提交任意 SQL。
2. 先读取当前版本和 `migration_history`，按固定顺序选择待执行迁移；已完成的迁移必须幂等跳过。
3. 在设置 `PRAGMA foreign_keys=OFF` 后开启 `BEGIN IMMEDIATE`；所有表重建、数据回填、索引和版本写入在同一事务中完成。
4. 事务内先完成结构迁移和数据回填，再执行数据一致性校验与 `PRAGMA foreign_key_check`；全部为空/通过后，最后插入 `COMPLETED` 记录并更新 `schema_version`。
5. 任一语句或断言失败立即 `ROLLBACK`，记录 `FAILED` 类别并保留原数据库；连接退出前恢复 `PRAGMA foreign_keys=ON`。
6. 进程异常退出后，SQLite 的 WAL/回滚日志负责恢复；重启时只允许重新执行未完成版本，不允许跳过校验直接启动业务。

## 6. 目标结构

### 6.1 新增表

迁移必须至少建立以下目标表；具体列和索引在 Phase 1/2/3 的实现迁移中冻结，但不得改变本文约定的归属和约束：

```text
source_type
source_type_version
source
source_point
source_credential
source_health
ingress_message
ingress_nonce
telemetry_sample
standard_event_v3
risk_rule
risk_rule_version
risk_rule_state
risk_trigger
incident_source
incident_provider_evidence
ai_assist_run
ai_assist_decision
```

归属边界：

- `source_credential` 只保存 AES-256-GCM 密文、状态和元数据；查询不得返回明文或密文。
- `ingress_message` 保存限长原始消息、完整信封、接收状态、幂等键、来源绑定和处理状态；原始报文至少保留 7 天。
- `ingress_nonce` 在认证时间窗内保证重放防护；过期清理不得早于安全窗口。
- `telemetry_sample` 保存规范化遥测；原始高频样本至少保留 30 天。
- `standard_event_v3` 是 Phase 2 的暂存标准事件表，用于在不修改旧 `standard_event.channel_id NOT NULL` 的前提下持久化非视频标准事件；Phase 3 再完成旧表重建与统一迁移。
- `risk_rule`、`risk_rule_state`、`risk_trigger`、`incident_source`、`incident_provider_evidence` 长期保留，不得被遥测清理任务删除。
- `ai_assist_run`、`ai_assist_decision` 只保存校验后输出、状态和审计元数据，不保存 Secret、完整 prompt 或无限上下文。

### 6.2 现有表调整（Phase 3 目标，当前未修改）

以下旧表调整属于 Phase 3；Phase 1/2 均未修改 `channel_id NOT NULL` 约束或回填旧险情 `area_id`。

#### `raw_event` 与 `standard_event`

- 将 `raw_event.channel_id` 和 `standard_event.channel_id` 改为可空，并保留 `channel` 外键兼容语义；
- 增加通用 Ingress/Source 引用：`ingress_message_id TEXT NULL REFERENCES ingress_message(id)`，并使用独立 `source_ref_id TEXT NULL REFERENCES source(id)` 表示通用 Source；不得把旧 `source_id` 字段静默改义；
- 旧视频事件继续保留原 `channel_id` 和既有索引；非视频事件允许 `channel_id=NULL`，但必须有合法的 `source_ref_id` 或 `ingress_message_id`；
- `standard_event.raw_event_id`、去重键、发生时间和处理状态不得在迁移中被丢弃或改写。

#### `incident`

- `incident.channel_id` 改为可空；
- 新增 `incident.area_id TEXT NOT NULL REFERENCES area(id)`；
- 新增 `incident.primary_source_id TEXT NULL REFERENCES source(id)`；
- 旧视频险情迁移时，`area_id` 必须按 `channel.device_id -> device.area_id` 回填；任何一条推导为空或指向不存在区域，整次迁移失败；
- 迁移不得丢失 `incident.id`、`incident_no`、`title`、`description`、`status`、`severity`、`site_id`、`assignee_user_id`、`due_at`、`occurred_at`、`version` 和时间字段；
- 旧险情保留 `channel_id` 与原视频证据关系，新增的 `primary_source_id` 在 3.1 无法确定时可保持 `NULL`，不得伪造；后续通过 `incident_source` 补充多源关系。

#### `evidence_clip` 与多源证据

- `evidence_clip.channel_id` 保持 `NOT NULL`，视频证据仍由 `fg-media` 生成并绑定频道；
- 传感器窗口、标准化事件集合、人工上报文本和系统快照通过 `incident_provider_evidence` 关联到 Incident；
- 不得为了支持非视频来源而给传感器伪造 `channel_id`，也不得删除旧 `evidence_clip` 行的任何外键。

## 7. 迁移步骤

1. **检查**：读取 `PRAGMA user_version`、`schema_version`、`migration_history`，拒绝未知未来版本或校验和不一致的历史。
2. **备份**：按第 4 节完成双库 SQLite Backup API 备份并验证。
3. **隔离写入**：暂停或排空业务写入；在 `BEGIN IMMEDIATE` 中获得写锁。
4. **建新表**：在事务内建立第 6.1 节新增表和索引；对内置 SourceType 使用可重复种子，不覆盖已存在的不可变版本。
5. **重建旧表**：用“创建新表 -> 复制可迁移列 -> 回填派生列 -> 校验行数/关键值 -> 删除旧表 -> 重命名新表 -> 重建索引和触发器”的标准 SQLite 重建流程修改 `raw_event`、`standard_event`、`incident` 的 `NOT NULL` 约束；不得使用不可回滚的文件替换。
6. **回填旧险情区域**：对每条旧险情执行 `channel -> device -> area` 推导；收集失败 ID 并中止，不得以默认区域填充。
7. **建立关系**：保留旧 `incident_event`、`incident_action`、`evidence_clip` 关系；按需建立 `incident_source` 的最小兼容映射，不能确定 Source 时保持未关联而非伪造。
8. **校验**：执行第 8 节全部校验；全部通过后才写入 `migration_history` 的 `COMPLETED` 记录并更新 `schema_version`，然后 `COMMIT`。
9. **失败处理**：任何步骤失败立即 `ROLLBACK`，不删除第 4 节备份，记录脱敏失败码；`fg-data` 不以半迁移数据库启动。

## 8. 迁移前后校验

迁移前后必须在同一事务或受控基线连接上比较以下项目；任何不满足项都使迁移整体失败：

- 行数：`app_user`、`permission`、`user_permission`、`user_site_scope`、`site`、`area`、`device`、`channel`、`stream`、`raw_event`、`standard_event`、`incident`、`incident_event`、`incident_action`、`evidence_clip`、`recording_segment`、`audit_log` 的数量与迁移前一致（新增表除外）。
- 旧险情：ID 集合完全一致；`site_id`、`title`、`status`、`severity`、`occurred_at`、`version` 逐行一致；`area_id` 非空且等于旧 `channel.device_id -> device.area_id` 推导值。
- 关键字段：原有 `channel_id` 非空的旧视频记录仍能按旧查询路径读取；新路径允许 `channel_id=NULL` 但必须具备合法通用来源引用。
- 外键：`PRAGMA foreign_key_check` 返回零行；旧 `incident_action.incident_id`、`incident_event.incident_id`、`evidence_clip.incident_id` 和 `evidence_clip.channel_id` 全部可解析。
- 索引与触发器：既有查询索引、唯一约束和 root 保护触发器存在；新增迁移相关索引存在。
- 版本一致性：`migration_history` 与 `schema_version` 一致；无 `RUNNING` 残留；所有校验通过后才写入 `COMPLETED`。
- 结构检查：通过 `PRAGMA table_info` 确认 `raw_event.channel_id`、`standard_event.channel_id`、`incident.channel_id` 可空，`incident.area_id` 非空，`incident.primary_source_id` 可空，`evidence_clip.channel_id` 仍非空。

## 9. 回滚、恢复与测试

- 迁移失败时事务回滚就是第一层回滚；不得在失败后覆盖迁移前备份或继续写入。
- 恢复演练必须在临时数据库或临时数据目录中，从第 4 节备份恢复两库，验证关键表、外键、索引、登录、险情查询和已有视频证据引用。
- 自动测试至少覆盖：
  1. 空数据库初始化；
  2. 带既有视频、险情、动作和证据的 3.0 数据库迁移；
  3. 旧险情数量、ID 和动作/证据外键不变；
  4. 旧险情区域推导失败时整次迁移回滚，不产生默认区域；
  5. `incident.channel_id` 可空、`incident.area_id` 必填、`evidence_clip.channel_id` 必填；
  6. 备份失败、磁盘不可写、备份校验失败时不进入迁移；
  7. 事务中途失败、进程崩溃模拟和重试；
  8. 从迁移前备份恢复到临时环境；
  9. 迁移后新 Source/Ingress/Telemetry 写入与旧视频查询并存。
- 禁止在主数据库或正式数据目录运行破坏性回滚测试；测试产物不提交 Git。

## 10. 数据保留与清理

| 数据 | 最低保留 | 清理要求 |
| --- | ---: | --- |
| `ingress_message` 原始消息 | 7 天 | 有证据引用时保留必要摘要和引用，不留悬空外键 |
| `telemetry_sample` 原始样本 | 30 天 | 清理/降采样不得删除规则触发、险情来源和证据摘要 |
| `risk_trigger`、`incident_source`、`incident_provider_evidence`、证据摘要 | 长期 | 不由临时消息或遥测清理任务删除 |
| `audit_log`、`ai_assist_decision`、迁移历史和备份元数据 | 按审计/恢复策略 | 与遥测清理独立，不得随高频样本批量丢弃 |
| `ingress_nonce` | 认证时间窗 + 重放保护余量 | 只允许清理已过期 Nonce |

保留策略必须可配置、可观测；清理失败返回明确错误并记录脱敏审计，不得静默删除或把清理失败写成成功。

## 11. 阶段实现状态与后续门禁

### 11.1 Phase 1 已实现

- `fg-data` 启动时执行 schema version 2 的前向迁移；`migration_history`、`source_type`、`source_type_version`、`source`、`source_point`、`source_credential`、`source_health`、`ingress_message`、`ingress_nonce` 已建立。
- 迁移前使用 SQLite Backup API 备份 `factoryguard.db` 与 `agent_scheduler.db`，目录 `0700`、文件 `0600`、fsync、独立只读连接校验 `integrity_check`、关键表和 SHA-256/size，并写入 `migration_history.backup_metadata`。
- 迁移在单个 `BEGIN IMMEDIATE` 事务内完成；内置五个 SourceType 种子先写入，旧表行数/外键和必需表检查通过后，才写 `migration_history.COMPLETED` 和 `schema_version`/`PRAGMA user_version=2`。
- 失败时回滚并记录脱敏 `FAILED` 码；启动拒绝未来版本、半迁移对象、`RUNNING` 残留、`migration_history` 校验和不一致和版本标记不一致。
- **Phase 1 未重建** `raw_event`、`standard_event`、`incident`，未修改 `channel_id` 的 `NOT NULL` 约束，也未回填旧险情 `area_id`；这些属于 Phase 3，继续为 `TARGET / NOT IMPLEMENTED`。

### 11.2 Phase 2 已实现（V3）

- `fg-data` 启动时执行 schema version `3` 的前向迁移；新增 `telemetry_sample`、`standard_event_v3`、`risk_rule`、`risk_rule_version`、`risk_rule_state` 和 `risk_trigger`。
- 迁移前使用 SQLite Backup API 备份 `factoryguard.db` 与 `agent_scheduler.db`，备份前缀为 `pre-3.1-phase2-*`，目录 `0700`、文件 `0600`、执行 fsync 并以独立只读连接校验 `integrity_check`、关键表和 SHA-256/size；元数据写入 `migration_history.backup_metadata`。
- 迁移在单个 `BEGIN IMMEDIATE` 事务内完成；写入 `migration_history.RUNNING`、建表/索引/触发器、校验旧表行数不变和 `PRAGMA foreign_key_check` 为空后，最后写入 `COMPLETED` 并同步 `schema_version`/`PRAGMA user_version=3`。
- 迁移失败时回滚事务并记录脱敏 `FAILED` 码；启动拒绝半迁移对象、`RUNNING` 残留、校验和不一致、版本标记不一致和未来版本。
- `telemetry_sample` 以 `(source_id, sample_id)` 和部分唯一索引回退键约束样本去重；`risk_trigger` 以 `(rule_id, dedup_key)` 唯一约束、规则版本复合外键和 `BEGIN IMMEDIATE` 事务保护并发/重启去重；`risk_rule_version` 不可原地更新。
- Phase 2 **仍未修改** `raw_event.channel_id`、`standard_event.channel_id`、`incident.channel_id`、`evidence_clip.channel_id` 的旧 `NOT NULL` 约束，也未回填旧险情 `area_id` 或创建 `incident_source`/`incident_provider_evidence`。
- `risk_trigger` 当前以 `association_status='PENDING_PHASE3'`、`incident_id=NULL` 保存，不伪造统一 Incident 关联。

### 11.3 自动验证与 Phase 3 门禁

`fg-data-phase1-selftest` 已验证 V2 迁移成功、备份文件权限/完整性/SHA-256、备份失败、事务中途失败回滚与重试、半迁移/RUNNING/校验和不一致/版本标记不一致拒绝、内置 SourceType 数量，以及旧表 `NOT NULL` 约束保持不变。真实运行验证详见 [`FactoryGuard_智守3.1_Phase1实现与验证.md`](FactoryGuard_智守3.1_Phase1实现与验证.md)。

`fg-data-phase2-selftest` 已验证 V3 迁移成功、Phase 2 备份前缀/权限/完整性/SHA-256、迁移失败回滚与重试、半迁移拒绝、TelemetrySample/StandardEvent 暂存、规则状态恢复/去重/并发保护、保留清理保持触发引用和审计；Phase 2 真实八进程黑盒与 3.0 full-flow smoke 均通过。详见 [`FactoryGuard_智守3.1_Phase2实现与验证.md`](FactoryGuard_智守3.1_Phase2实现与验证.md)。

第 9 节中的旧表重建、旧险情区域回填、统一 Incident、`incident_source`、`incident_provider_evidence`、统一时间线、Phase 3 迁移后视频回归与备份恢复演练仍为后续阶段门禁。未执行前必须继续保持 `TARGET / NOT IMPLEMENTED`，不得把 Phase 1/2 前向迁移结果当成完整 3.1 迁移完成。

### 11.4 设备网络、连接器与态势事件增量（V4，已实现）

- `fg-data` 启动时执行 schema version `4` 的前向迁移，新增 `connector_type`、`connector_instance`、`connector_credential`、`topology_node`、`topology_edge`、`scenario`、`scenario_node`、`scenario_link`、`situation_event`、`agent_situation_state` 与 `agent_event_brief`。
- 迁移前使用 SQLite Backup API 备份 `factoryguard.db` 与 `agent_scheduler.db`，目录 `0700`、文件 `0600`、执行 fsync 并以独立只读连接校验 `integrity_check` 与 SHA-256/size；元数据写入 `migration_history.backup_metadata`。
- 迁移在单个 `BEGIN IMMEDIATE` 事务内完成：写入 `migration_history.RUNNING`、建表/索引/触发器、回填旧 `device`/`source` 为拓扑节点与连接器实例、校验旧表行数和 `PRAGMA foreign_key_check`，最后写 `migration_history.COMPLETED` 并同步 `schema_version`/`PRAGMA user_version=4`。
- 失败时回滚事务并记录脱敏 `FAILED` 码；启动拒绝半迁移对象、`RUNNING` 残留、校验和不一致、版本标记不一致和未来版本。
- 预置 9 个连接器类型（ONVIF、RTSP、Modbus TCP、OPC UA、MQTT、BACnet/IP、IEC 104、PROFINET、`external_adapter`）；`connector_credential` 以 AES-256-GCM 密文保存，仅 root 可创建/轮换/停用，明文只在当次响应返回。
- V4 **仍未修改** `raw_event`、`standard_event`、`incident`、`evidence_clip` 的旧 `channel_id NOT NULL` 约束，也未创建 `incident_source`、`incident_provider_evidence`、统一时间线或 Phase 4/5 表。
- 新库首次 seed 后会把演示设备回填为拓扑节点与连接器实例，保证开发演示环境拓扑视图可用。
- 自动验证：`fg-data-phase3prep-selftest` 覆盖 V4 迁移、`user_version=4`、9 个连接器类型种子、旧表 `NOT NULL` 不变、拓扑节点/边/场景闭包/场景关联、节点预览、跨 Site 关联拒绝、连接器 CRUD/健康/凭据一次性 Secret/轮换/停用/非 root 拒绝/敏感配置拒绝/`pointMapping` 数组保持、业务事件类型与敏感字段脱敏、事件游标 ack、事件摘要保存与查询、设备网络导出→导入 round-trip。
- 统一 Incident、多源证据、人工上报和无状态 AI 辅助仍为 `TARGET / NOT IMPLEMENTED`，不得把 V4 增量当成 Phase 3 完成。
