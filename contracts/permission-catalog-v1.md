# Permission Catalog v1

The code-owned catalog is seeded into `fg-data`. Root implicitly owns all permissions. Non-root users start with no permissions. There are no roles or permission templates.

| Module | Permission key | Management label | Root only |
| --- | --- | --- | --- |
| media | media.preview.view | no | no |
| media | media.playback.view | no | no |
| media | media.download | no | no |
| media | media.snapshot | no | no |
| evidence | evidence.view | no | no |
| evidence | evidence.export | no | no |
| evidence | evidence.delete | yes | no |
| device | device.view | no | no |
| device | device.manage | yes | no |
| device | device.control | yes | no |
| device | channel.manage | yes | no |
| device | recording_policy.manage | yes | no |
| site | site.manage | yes | no |
| incident | incident.view | no | no |
| incident | incident.report | no | no |
| incident | incident.assign | yes | no |
| incident | incident.handle | no | no |
| incident | incident.review | yes | no |
| incident | incident.close | yes | no |
| incident | incident.reopen | yes | no |
| incident | incident.false_positive | yes | no |
| shift | shift.view | no | no |
| shift | shift.manage | yes | no |
| rule | event_rule.manage | yes | no |
| agent | agent.view | no | no |
| agent | agent.chat.use | no | no |
| agent | agent.report.view | no | no |
| agent | agent.finding.view | no | no |
| agent | agent.schedule.manage | yes | no |
| agent | agent.provider.manage | yes | no |
| agent | agent.notification.draft | no | no |
| agent | agent.notification.send | yes | no |
| integration | integration.smtp.send | yes | no |
| ops | ops.server.view | no | no |
| ops | ops.server.detail | no | no |
| ops | ops.media.view | no | no |
| ops | ops.alert.view | no | no |
| ops | ops.alert.ack | no | no |
| ops | ops.alert.manage | yes | no |
| ops | ops.export | no | no |
| audit | audit.view | no | no |
| audit | audit.export | yes | no |
| system | system.user.manage | yes | yes |
| system | system.permission.manage | yes | yes |
| system | deployment.config.manage | yes | yes |
| system | backup.restore | yes | yes |
| source | source.view | no | no |
| source | source.manage | yes | no |
| source | source.credential.manage | yes | yes |
| telemetry | telemetry.view | no | no |
| ai | ai.incident.draft | no | no |
| ai | ai.incident.assess | no | no |
| ai | ai.incident.decide | yes | no |
| ai | ai.handover.generate | yes | no |

Dependency rules enforced by the C++ product runtime (`fg-core` and `fg-data`):

- `agent.chat.use` must be granted together with `agent.view` and a matching site scope; neither permission implies the other.
- `ops.server.detail` and `ops.media.view` require `ops.server.view` as the entry permission.
- Evidence download requires `evidence.view` and `evidence.export` plus site scope.
- Media preview uses `media.preview.view` plus site scope; `ops.server.view` never grants media access.
- Email confirmation requires `agent.report.view`, `agent.notification.draft`/`agent.notification.send` as applicable, and `integration.smtp.send`; none is implied by another permission.
- Root exclusively configures the SMTP transport and recipient-domain allow-list.
- Only root can grant/revoke permissions or set user site scopes.
- `source.credential.manage` is a root-only management permission; credential create/rotate/disable and Source disable are root-only. `source.manage` cannot change an existing SourceType version or manage credentials. Root implicitly owns all permissions; no role templates exist.
- 3.1 Source permissions (`source.view`, `source.manage`, `source.credential.manage`) are implemented in Phase 1 and require per-user, per-permission-key, per-Site grants. Phase 2 uses `telemetry.view` for telemetry query/summary and risk-trigger queries, and `event_rule.manage` for RiskRule list/create/update/enable/disable/state/evaluate; both require per-user grants and Site scope, and `fg-data` rechecks the object Site/Area. `telemetry.view` and Source query permissions never bypass Site scope. AI permissions remain `TARGET / NOT IMPLEMENTED` until their phase gates pass.
- `ai.handover.generate` is a P1 target permission and must not be claimed as implemented or granted as a P0 capability before its phase gate passes.
- The management label is a permission-catalog grouping hint; it does not create a role or imply any permission.

## 3.1 设备网络与连接器权限增量（已实现）

- `topology.view`：查看设备网络拓扑、节点预览、场景闭包与业务态势事件；兼容 `device.view` 作为拓扑查看入口。
- `topology.manage`：新增/更新拓扑节点、保存布局、建立/删除关联、管理场景与场景关联、导出/导入设备网络配置。
- `connector.view`：查看连接器类型、实例与健康状态（兼容 `device.view` / `topology.view` 入口）。
- `connector.manage`：创建/更新/删除连接器实例、回写健康状态与触发适配器契约探测。
- `connector.credential.manage`：连接器凭据管理为 root-only；`connector.manage` 不能读取或管理已存凭据。
- 所有查询/写入仍由 `fg-data` 复核对象 Site/Area；`topology.view`、`connector.view` 不绕过 Site 范围。旧 `device.view` 仅作为兼容入口，不隐含 `topology.manage` 或 `connector.manage`。
- 统一 Incident、多源证据、人工上报与 Phase 5 AI 辅助权限继续为 `TARGET / NOT IMPLEMENTED`。
