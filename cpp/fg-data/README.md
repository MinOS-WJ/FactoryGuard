# fg-data

唯一 SQLite 模块。

- IPC 目录按顺序解析：`$FG_IPC_DIR`；未设置时 `$XDG_RUNTIME_DIR/factoryguard`；若 `XDG_RUNTIME_DIR` 也未设置则为 `/tmp/factoryguard-$UID`。
- 独立 Unix Domain Socket：`<IPC_DIR>/factoryguard-data.sock`
- 管理 `factoryguard.db` 和 `agent_scheduler.db`。
- 负责鉴权、权限、险情、审计、Agent 持久化、Provider 配置和 AES-256-GCM 密钥存储。
- SQLite 3.54.1 amalgamation 已放入 `third_party/sqlite/`。
- 其他 C++ 模块和 Python 不直接打开 SQLite。
- 用户写操作必须由 root 逐项授权；未知用户、权限键和场所必须显式失败，不能静默忽略。

## 3.1 Phase 1

- V2 前向迁移在单事务内创建 `migration_history`、`source_type`、`source_type_version`、`source`、`source_point`、`source_credential`、`source_health`、`ingress_message` 和 `ingress_nonce`，并最后更新 schema/user version。
- 迁移前通过 SQLite Backup API 备份两个数据库，校验备份目录/文件权限、`integrity_check`、关键表可读性、大小和 SHA-256；失败回滚并拒绝以半迁移状态启动。未来版本、运行中迁移、半迁移对象和校验和不一致均 fail-closed。
- SourceType 声明式版本不可变；Source 绑定 Site/Area，注册后 `sourceId` 稳定；候选名称可在注册时修改。
- Source Secret 以 AES-256-GCM 密文保存，主密钥文件权限为 `0600`。创建/轮换是 root-only，明文 Secret 仅在当次响应中返回一次，不进入日志、审计、IPC 错误、WebSocket 或后续查询。
- `ingress.message.accept`、`ingress.batch.accept`、`ingress.receipt.get` 和 `ingress.nonce.prune` 在 `fg-data` 内完成 Secret 解密、常量时间 HMAC-SHA256 校验、时间窗校验、Nonce 去重、Source/Site/Area 绑定、`messageId` 幂等/冲突判定、按 Source 限流和原始消息落库。批量请求逐项独立处理并支持部分成功；重复 `messageId` 返回已有 receipt。
- 配置 `mtlsFingerprint` 的凭据在 HTTP 客户端证书验证实现前 fail-closed；这不是 mTLS 已实现声明。
- 旧表 `raw_event`、`standard_event`、`incident`、`evidence_clip` 的 Phase 3 `NOT NULL` 重建尚未执行，本轮未提前修改旧表约束。
- Phase 2 的 `telemetry_sample`、`standard_event`、规则、统一险情和 AI 辅助持久化仍为 `TARGET / NOT IMPLEMENTED`。

## Build and test

```bash
cmake -S cpp/fg-data -B cpp/fg-data/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build cpp/fg-data/build
ctest --test-dir cpp/fg-data/build --output-on-failure
```

`fg-data-phase1-selftest` covers migration backup/rollback, Source/Credential permissions, secret leakage, HMAC/time/nonce/idempotency/conflict, cross Source/Site/Area, Point/unit/range/extension/unknown-field validation, batch partial success, rate limiting and audit redaction.

## 3.1 设备网络、连接器与态势事件增量

- V4 迁移新增 `connector_type`、`connector_instance`、`connector_credential`、`topology_node`、`topology_edge`、`scenario`、`scenario_node`、`scenario_link`、`situation_event`、`agent_situation_state`、`agent_event_brief`；备份、单事务、回滚、半迁移拒绝与 `user_version=4` 最后更新已实现。
- 拓扑与场景：`topology.graph.query`、`topology.node.upsert/update`、`topology.layout.save`、`topology.edge.upsert/delete`、`topology.scenario.upsert/disable`、`topology.scenario_link.upsert/delete`、`topology.node.preview`、`topology.export/import`。
- 连接器：`connector.type.list`、`connector.instance.list/get/create/update/delete/health`、`connector.credential.create/rotate/disable`；凭据 AES-256-GCM 密文保存，仅 root 可创建/轮换/停用，Secret 仅当次响应返回。
- 态势事件：`situation.event.append`、`events.recent`、`events.subscribe`、`agent.event.cursor`、`agent.event.ack`、`agent.event_brief.save`、`agent.events.list`；payload 做敏感键过滤与长度控制。
- V4 未修改 Phase 3 才处理的旧表 `NOT NULL` 约束；统一 Incident、多源证据、人工上报与 Phase 5 AI 辅助仍为 `TARGET / NOT IMPLEMENTED`。
- `fg-data-phase3prep-selftest` 覆盖 V4 迁移、拓扑/场景/连接器/凭据/事件脱敏/导入导出 round-trip。


## 3.1 用户管理与险情只读辅助摘要增量

- `user.list` 增加 `mustChangePassword`、`createdAt`、`updatedAt`；新增 `user.update`（显示名）、`user.status.set`（ACTIVE/DISABLED，拒绝 root）、`user.password.reset`（仅非 root，默认强制下次改密，撤销全部会话）和 `auth.change_password`（校验当前密码，12–128 位，成功后撤销全部会话）。
- 新增 `incident.assist`：只读聚合已有 `agent_report_v2`、`agent_event_brief`、规则建议、关联拓扑节点/场景闭包/业务事件和事实引用。它不创建 AI 运行、不改变险情状态、不写通知或设备控制，不代表 Phase 5 `ai.incident.assess` 已实现。
- `fg-data-phase3prep-selftest` 增加 `user-management` 与 `incident-assist` 用例，覆盖 root 保护、管理员重置密码、旧密码失效、强制改密、自助改密、会话撤销、只读摘要、拓扑关联和权限拒绝。
