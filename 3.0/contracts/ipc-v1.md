# FactoryGuard IPC v1

Status: frozen for the four-day mainchain.

## Transport

- Local IPC only; no TCP/UDP control channel. C++ services and Python communicate only through Unix Domain Sockets protected by the runtime directory permissions.
- IPC directory resolution is ordered: use `$FG_IPC_DIR` when set; otherwise use `$XDG_RUNTIME_DIR/factoryguard`; if `XDG_RUNTIME_DIR` is also unset, use `/tmp/factoryguard-$UID`.
- `fg-device`: `<IPC_DIR>/factoryguard-device.sock`
- `fg-media`: `<IPC_DIR>/factoryguard-media.sock`
- `fg-data`: `<IPC_DIR>/factoryguard-data.sock`
- `fg-ops`: `<IPC_DIR>/factoryguard-ops.sock`
- Python Agent chat control: `<IPC_DIR>/factoryguard-agent.sock`
- Control frame: 4-byte little-endian unsigned length, then UTF-8 JSON. Maximum JSON frame is 1 MiB.
- The Python Gateway to independent Python Agent chat channel uses the same local frame contract; it never exposes business write tools.
- A method that returns media bytes writes the normal JSON response first, whose result contains `binaryLength`, then writes a second 4-byte length and the raw bytes. Media bytes never appear in JSON.

## Request

```json
{
  "jsonrpc": "2.0",
  "id": "uuid",
  "method": "doctor.get",
  "params": {},
  "meta": {
    "trace_id": "uuid",
    "schema_version": "1.0",
    "idempotency_key": "optional",
    "authz_version": 0
  }
}
```

## Success and error

```json
{"jsonrpc":"2.0","id":"uuid","result":{},"error":null}
```

```json
{"jsonrpc":"2.0","id":"uuid","result":null,"error":{"code":"FORBIDDEN","message":"permission denied","retryable":false,"details":{}}}
```

## Common methods

Every module implements `ping`, `version.get`, `doctor.get`, and `shutdown`.

`doctor.get` result:

```json
{
  "module": "fg-data",
  "version": "0.1.0",
  "pid": 1234,
  "status": "READY",
  "started_at": "2026-11-28T09:00:00.000Z",
  "checks": [{"name":"sqlite","status":"OK","message":""}],
  "dependencies": [],
  "last_error": null,
  "capabilities": ["auth.login", "incident.list"],
  "metrics": {}
}
```

Status: `STARTING`, `READY`, `DEGRADED`, `FAILED`, `STOPPING`.

## Module command families

- `fg-data`: `system.bootstrap`, `system.health`, `system.integrity`, `system.backup`, `auth.login`, `auth.validate`, `auth.logout`, `authz.catalog`, `authz.check`, `user.list`, `user.permission.set`, `user.scope.set`, `topology.sites`, `topology.channels`, `topology.channel.get`, `topology.devices`, `topology.device.upsert`, `topology.device.update`, `event.ingest`, `incident.list`, `incident.detail`, `incident.create`, `incident.transition`, `evidence.status`, `evidence.lookup`, `evidence.update`, `recording.segment.complete`, `media.timeline`, `agent.tool_schema`, `agent.tool_query`, `agent.run.begin`, `agent.run.finish`, `agent.report_create`, `agent.reports.list`, `agent.report.get`, `agent.findings.list`, `agent.schedule_due`, `agent.task_upsert`, `ops.ingest_batch`, `ops.metrics.query`, `ops.alerts.list`, `ops.alert.ack`, `ops.alert_rule.command`, `provider.config.get`, `provider.config.set`, `provider.secret.get`, `integration.secret.get`, `outbox.claim`, `outbox.complete`, `audit.append`, `audit.query`.
- `fg-device`: `device.discover`, `device.media_ticket`, `device.control`, `event.candidate`, `event.ingest_external`, `agent.tool_schema`, `agent.tool_query`, `agent.context.install`, `agent.context.revoke`.
- `fg-media`: `media.hls_open`, `media.hls_segment`, `media.status`, `media.clip_enqueue`, `media.clip_status`, `media.evidence_open`, `agent.tool_schema`, `agent.tool_query`, `agent.context.install`, `agent.context.revoke`.
- `fg-ops`: `ops.ingest_health`, `ops.status`, `ops.rules.apply`, `ops.snapshot.pull`, `agent.tool_schema`, `agent.tool_query`, `agent.context.install`, `agent.context.revoke`.

### Legacy Agent commands

为保持 v1 契约可追溯，上面的 `agent.tool_*` 和 `agent.context.*` 名称继续保留为 legacy 标识，但不再属于可用能力：新 Agent 流程必须使用固定快照和固定报告方法，`fg-data` 对这些 legacy 请求返回 `BAD_REQUEST`。

## Media ticket

`media_stream_ticket` is AES-256-GCM-protected opaque data issued by `fg-device`. It binds channel, logical source reference, action, nonce and expiry. Python may pass a logical `sourceRef` stored by `fg-data`; it never receives an actual RTSP URL or device credential. `fg-device` resolves that reference to the camera-side URL internally. `evidence_ticket` is issued by `fg-data` and binds evidence id, relative object key, action and expiry. Only `fg-media` decrypts either ticket.
