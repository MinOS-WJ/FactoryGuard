from __future__ import annotations

import json
import uuid
from dataclasses import dataclass
from datetime import UTC, datetime, timedelta
from typing import Any, Protocol

from app.ipc.client import IpcError

MAX_SNAPSHOT_BYTES = 512 * 1024
MAX_INCIDENTS = 50
MAX_EVIDENCE = 20
MAX_MODULES = 10
MAX_DEVICES = 10
MAX_MEDIA_ITEMS = 10
WINDOW_HOURS = 24


class IpcClientLike(Protocol):
    def call(
        self,
        method: str,
        params: dict[str, Any] | None = None,
        *,
        meta: dict[str, Any] | None = None,
    ) -> Any: ...


@dataclass(frozen=True)
class SnapshotRequest:
    requester_user_id: str
    site_id: str
    permission_keys: frozenset[str]
    is_root: bool = False

    def allowed(self, permission: str) -> bool:
        return self.is_root or permission in self.permission_keys


def _now() -> datetime:
    return datetime.now(UTC)


def _iso(value: datetime) -> str:
    return value.astimezone(UTC).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def _parse_iso(value: Any) -> datetime | None:
    if not isinstance(value, str) or not value:
        return None
    try:
        parsed = datetime.fromisoformat(value.replace("Z", "+00:00"))
    except ValueError:
        return None
    return parsed.astimezone(UTC) if parsed.tzinfo else parsed.replace(tzinfo=UTC)


def _result(client: IpcClientLike, method: str, params: dict[str, Any] | None = None) -> dict[str, Any]:
    response = client.call(method, params or {})
    if not isinstance(response.result, dict):
        raise ValueError(f"{method} returned a non-object result")
    return response.result


def _severity_rank(value: Any) -> int:
    return {"critical": 4, "high": 3, "medium": 2, "low": 1}.get(str(value), 0)


def _incident_fact(item: dict[str, Any], observed_at: str) -> dict[str, Any]:
    incident_id = str(item.get("id", ""))
    return {
        "factId": f"incident:{incident_id}",
        "type": "incident",
        "observedAt": str(item.get("occurredAt") or observed_at),
        "source": "fg-data",
        "data": {
            "incidentNo": str(item.get("incidentNo", "")),
            "title": str(item.get("title", "")),
            "severity": str(item.get("severity", "")),
            "status": str(item.get("status", "")),
            "siteId": str(item.get("siteId", "")),
            "siteName": str(item.get("siteName", "")),
            "channelName": str(item.get("channelName", "")),
        },
    }


def _evidence_fact(item: dict[str, Any], observed_at: str) -> dict[str, Any]:
    evidence_id = str(item.get("id", ""))
    return {
        "factId": f"evidence:{evidence_id}",
        "type": "evidence",
        "observedAt": observed_at,
        "source": "fg-data",
        "data": {
            "incidentId": str(item.get("incidentId", "")),
            "status": str(item.get("status", "")),
            "sha256": str(item.get("sha256", "")),
            "fileSize": int(item.get("fileSize") or 0),
            "durationMs": int(item.get("durationMs") or 0),
            "coverageRatio": float(item.get("coverageRatio") or 0),
        },
    }


def _device_fact(item: dict[str, Any], observed_at: str) -> dict[str, Any]:
    channel_id = str(item.get("channelId", ""))
    return {
        "factId": f"device:{channel_id}",
        "type": "device",
        "observedAt": str(item.get("observedAt") or observed_at),
        "source": "fg-device",
        "data": {
            "channelId": channel_id,
            "status": str(item.get("status", "UNKNOWN")),
            "simulated": bool(item.get("simulated", False)),
        },
    }


def _media_fact(raw: dict[str, Any], observed_at: str) -> dict[str, Any]:
    sessions_value = raw.get("sessions")
    clips_value = raw.get("clips")
    sessions: list[Any] = sessions_value if isinstance(sessions_value, list) else []
    clips: list[Any] = clips_value if isinstance(clips_value, list) else []
    clean_sessions = [
        {
            "channelId": str(item.get("channelId", "")),
            "status": str(item.get("status", "")),
            "reconnects": int(item.get("reconnects") or 0),
        }
        for item in sessions[:MAX_MEDIA_ITEMS]
        if isinstance(item, dict)
    ]
    clean_clips = [
        {
            "evidenceId": str(item.get("evidenceId", "")),
            "channelId": str(item.get("channelId", "")),
            "status": str(item.get("status", "")),
        }
        for item in clips[:MAX_MEDIA_ITEMS]
        if isinstance(item, dict)
    ]
    return {
        "factId": "media:status",
        "type": "media",
        "observedAt": observed_at,
        "source": "fg-media",
        "data": {"sessions": clean_sessions, "clips": clean_clips},
    }


def _ops_fact(raw: dict[str, Any], observed_at: str) -> dict[str, Any]:
    host_value = raw.get("host")
    host: dict[str, Any] = host_value if isinstance(host_value, dict) else {}
    clean_host = {
        key: host.get(key)
        for key in (
            "cpuPercent",
            "memoryPercent",
            "memoryUsedBytes",
            "diskFreeBytes",
            "diskTotalBytes",
            "handleCount",
        )
        if key in host
    }
    summary_value = raw.get("summary")
    summary: dict[str, Any] = summary_value if isinstance(summary_value, dict) else {}
    return {
        "factId": "ops:snapshot",
        "type": "ops",
        "observedAt": str(raw.get("sampledAt") or observed_at),
        "source": "fg-ops",
        "data": {
            "status": str(raw.get("status", "UNKNOWN")),
            "host": clean_host,
            "summary": {
                "onlineModules": int(summary.get("onlineModules") or 0),
                "activeAlerts": int(summary.get("activeAlerts") or 0),
            },
        },
    }


def fact_ids(snapshot: dict[str, Any]) -> set[str]:
    ids: set[str] = set()
    for collection in ("facts", "moduleHealth"):
        values = snapshot.get(collection, [])
        if not isinstance(values, list):
            continue
        for item in values:
            if isinstance(item, dict) and isinstance(item.get("factId"), str):
                ids.add(item["factId"])
    return ids


def build_snapshot(
    request: SnapshotRequest,
    *,
    data_client: IpcClientLike,
    device_client: IpcClientLike,
    media_client: IpcClientLike,
    ops_client: IpcClientLike,
    now: datetime | None = None,
) -> dict[str, Any]:
    ended = (now or _now()).astimezone(UTC)
    started = ended - timedelta(hours=WINDOW_HOURS)
    observed_at = _iso(ended)
    missing_sources: set[str] = set()
    notes: list[str] = []

    incidents: list[dict[str, Any]] = []
    if request.allowed("incident.view"):
        try:
            raw = _result(
                data_client,
                "incident.list",
                {"requesterUserId": request.requester_user_id, "limit": 500},
            )
            items = raw.get("incidents", [])
            if not isinstance(items, list):
                raise ValueError("incident.list did not return an incidents array")
            candidates: list[dict[str, Any]] = []
            for item in items:
                if not isinstance(item, dict) or str(item.get("siteId", "")) != request.site_id:
                    continue
                occurred = _parse_iso(item.get("occurredAt"))
                if occurred is None or not (started <= occurred <= ended):
                    continue
                if str(item.get("status", "")).upper() == "CLOSED":
                    continue
                candidates.append(item)
            candidates.sort(
                key=lambda item: (_severity_rank(item.get("severity")), str(item.get("occurredAt", ""))),
                reverse=True,
            )
            incidents = candidates[:MAX_INCIDENTS]
            if len(candidates) > MAX_INCIDENTS:
                notes.append(f"险情事实按固定优先级截断为 {MAX_INCIDENTS} 条")
        except (IpcError, ValueError, TypeError):
            missing_sources.add("fg-data:incidents")
    else:
        notes.append("当前账号未授权读取险情数据，未对险情缺失作推断")

    facts = [_incident_fact(item, observed_at) for item in incidents]

    evidence: list[dict[str, Any]] = []
    if request.allowed("evidence.view"):
        severe = [item for item in incidents if item.get("severity") in {"high", "critical"}]
        for incident in severe:
            if len(evidence) >= MAX_EVIDENCE:
                break
            incident_id = str(incident.get("id", ""))
            try:
                raw = _result(
                    data_client,
                    "evidence.status",
                    {"requesterUserId": request.requester_user_id, "incidentId": incident_id},
                )
                items = raw.get("evidence", [])
                if not isinstance(items, list):
                    raise ValueError("evidence.status did not return an evidence array")
                for item in items:
                    if isinstance(item, dict) and len(evidence) < MAX_EVIDENCE:
                        evidence.append(_evidence_fact(item, observed_at))
            except (IpcError, ValueError, TypeError):
                missing_sources.add("fg-data:evidence")
        facts.extend(evidence)
    else:
        notes.append("当前账号未授权读取证据状态")

    device_health: list[dict[str, Any]] = []
    if request.allowed("device.view"):
        try:
            raw = _result(device_client, "device.health", {"siteId": request.site_id})
            items = raw.get("data", [])
            if not isinstance(items, list):
                raise ValueError("device.health did not return a data array")
            device_health = [
                item for item in items[:MAX_DEVICES] if isinstance(item, dict)
            ]
            facts.extend(_device_fact(item, observed_at) for item in device_health)
        except (IpcError, ValueError, TypeError):
            missing_sources.add("fg-device")
    else:
        notes.append("当前账号未授权读取设备健康")

    ops_raw: dict[str, Any] | None = None
    module_health: list[dict[str, Any]] = []
    if request.allowed("ops.server.view"):
        try:
            ops_raw = _result(ops_client, "ops.snapshot.pull")
            modules = ops_raw.get("modules", [])
            if not isinstance(modules, list):
                raise ValueError("ops.snapshot.pull did not return a modules array")
            clean_modules = [item for item in modules if isinstance(item, dict)]
            clean_modules.sort(key=lambda item: str(item.get("module", "")))
            module_health = [
                {
                    "factId": f"ops:{item.get('module', 'unknown')}",
                    "module": str(item.get("module", "unknown")),
                    "status": str(item.get("status", "UNKNOWN")),
                    "observedAt": str(ops_raw.get("sampledAt") or observed_at),
                }
                for item in clean_modules[:MAX_MODULES]
            ]
            facts.append(_ops_fact(ops_raw, observed_at))
        except (IpcError, ValueError, TypeError):
            missing_sources.add("fg-ops")
    else:
        notes.append("当前账号未授权读取主机与模块健康")

    if request.allowed("media.preview.view") or request.allowed("media.playback.view"):
        try:
            facts.append(_media_fact(_result(media_client, "media.status"), observed_at))
        except (IpcError, ValueError, TypeError):
            missing_sources.add("fg-media")
    else:
        notes.append("当前账号未授权读取媒体会话状态")

    snapshot: dict[str, Any] = {
        "schemaVersion": "agent-snapshot/v1",
        "snapshotId": str(uuid.uuid4()),
        "generatedAt": observed_at,
        "reportType": "situation",
        "siteId": request.site_id,
        "window": {"from": _iso(started), "to": observed_at},
        "requester": {
            "userId": request.requester_user_id,
            "siteIds": [request.site_id],
            "permissionKeys": sorted(request.permission_keys),
        },
        "facts": facts,
        "moduleHealth": module_health,
        "coverage": {
            "complete": not missing_sources,
            "missingSources": sorted(missing_sources),
            "notes": notes,
        },
    }

    while len(json.dumps(snapshot, ensure_ascii=False, separators=(",", ":")).encode("utf-8")) > MAX_SNAPSHOT_BYTES:
        if snapshot["facts"]:
            snapshot["facts"].pop()
        elif snapshot["moduleHealth"]:
            snapshot["moduleHealth"].pop()
        else:
            break
        if "快照超过 512 KiB，已按固定优先级截断" not in snapshot["coverage"]["notes"]:
            snapshot["coverage"]["notes"].append("快照超过 512 KiB，已按固定优先级截断")
            snapshot["coverage"]["complete"] = False
            if "snapshot-size" not in snapshot["coverage"]["missingSources"]:
                snapshot["coverage"]["missingSources"].append("snapshot-size")
    return snapshot
