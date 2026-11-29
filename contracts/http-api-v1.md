# HTTP API v1

All routes are served by Python. Authentication uses an HttpOnly session cookie. State-changing requests require `X-CSRF-Token`. Authorization uses explicit permission keys, not role names.

## Core routes

| Method | Path | Permission |
| --- | --- | --- |
| GET | `/api/bootstrap/status` | public; reports whether the unique root is initialized |
| POST | `/api/bootstrap/root` | requires `X-FactoryGuard-Setup: 1` and the 128-bit deployment key; can run once from the configured listening interface |
| POST | `/api/auth/login` | public; returns `409` until root initialization completes |
| POST | `/api/auth/logout` | authenticated |
| GET | `/api/me` | authenticated |
| GET | `/health` | public |
| GET | `/api/channels` | media.preview.view + site scope |
| GET | `/api/devices` | device.view + site scope |
| POST | `/api/devices/discover` | device.manage |
| POST | `/api/devices/import` | device.manage + channel.manage + site scope |
| PUT | `/api/devices/{id}` | device.manage + site scope |
| POST | `/api/channels/{id}/hls-session` | media.preview.view + site scope |
| GET | `/api/hls/{sessionId}/index.m3u8` | bound HLS session |
| GET | `/api/hls/{sessionId}/{segment}` | bound HLS session |
| POST | `/api/events/ingest` | root or HMAC simulator token |
| GET | `/api/incidents` | incident.view |
| GET | `/api/incidents/{id}` | incident.view |
| POST | `/api/incidents/{id}/actions` | action-specific incident permission |
| GET | `/api/incidents/{id}/evidence/{clipId}/download` | evidence.view + evidence.export |
| GET | `/api/users` | root |
| GET | `/api/permissions` | root |
| GET/PUT | `/api/users/{id}/permissions` | root |
| PUT | `/api/users/{id}/scopes` | root |
| POST | `/api/agent/query` | agent.view; read-only conversational query with scoped facts |
| GET | `/api/agent/situation` | agent.view |
| GET | `/api/agent/reports` | agent.report.view |
| GET | `/api/agent/reports/{id}` | agent.report.view |
| GET | `/api/agent/findings` | agent.finding.view |
| GET/PUT | `/api/agent/provider` | agent.provider.manage |
| GET | `/api/ops/status` | ops.server.view |
| GET | `/api/ops/metrics` | ops.server.view + field permission |
| GET | `/api/ops/alerts` | ops.server.view + ops.alert.view |
| POST | `/api/ops/alerts/{id}/ack` | ops.server.view + ops.alert.ack |
| GET | `/api/sites` | authenticated site-scope query |
| GET | `/api/system/integrity` | root |
| POST | `/api/system/backup` | root |
| GET | `/api/audit` | audit.view |
| WS | `/ws/events` | authenticated session |

## Login response

```json
{"user":{"id":"...","username":"root","isRoot":true},"csrfToken":"...","authzVersion":1}
```

## Current-user response

```json
{
  "user":{"id":"...","username":"root","displayName":"应用 root","isRoot":true},
  "permissions":["..."],
  "siteIds":["site-demo"],
  "authzVersion":1
}
```

Errors use the codes in `error-codes.md`. A 403 response never includes object details.
