from __future__ import annotations

import asyncio
import time
from datetime import UTC, datetime
from typing import Any

import httpx

from app.agent.report import (
    ReportValidationError,
    build_rule_report,
    parse_llm_report,
    render_prompt,
    validate_report,
)
from app.agent.report_server import start_report_server
from app.agent.snapshot import SnapshotRequest, build_snapshot
from app.ipc.client import IpcError, data, device, media, ops
from app.network.security import LlmError, call_llm

PROVIDER_ACTOR = "user-root"
SERVICE_ID = "factoryguard-agent"
ALL_SNAPSHOT_PERMISSIONS = frozenset(
    {
        "incident.view",
        "evidence.view",
        "device.view",
        "media.preview.view",
        "media.playback.view",
        "ops.server.view",
    }
)


def _now() -> str:
    return datetime.now(UTC).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def _permission_keys(value: Any) -> frozenset[str]:
    if not isinstance(value, list):
        return frozenset()
    return frozenset(item for item in value if isinstance(item, str) and item)


def _snapshot(params: dict[str, Any]) -> dict[str, Any]:
    requester_user_id = str(params.get("requesterUserId", "")).strip()
    site_id = str(params.get("siteId", "")).strip()
    if not requester_user_id or not site_id:
        raise ValueError("requesterUserId and siteId are required")
    request = SnapshotRequest(
        requester_user_id=requester_user_id,
        site_id=site_id,
        permission_keys=_permission_keys(params.get("permissionKeys")),
        is_root=bool(params.get("isRoot", False)),
    )
    return build_snapshot(
        request,
        data_client=data,
        device_client=device,
        media_client=media,
        ops_client=ops,
    )


def _llm_report(snapshot: dict[str, Any]) -> dict[str, Any] | None:
    try:
        provider = data.call("provider.config.get", {"requesterUserId": PROVIDER_ACTOR}).result
        if not (provider.get("configured") and provider.get("enabled") and provider.get("hasApiKey")):
            return None
        secret = data.call("provider.secret.get", {"requesterUserId": PROVIDER_ACTOR}).result["apiKey"]
        raw = asyncio.run(call_llm(provider, secret, snapshot, prompt=render_prompt(snapshot)))
        return parse_llm_report(raw, snapshot)
    except (
        IpcError,
        LlmError,
        httpx.HTTPError,
        KeyError,
        TypeError,
        ValueError,
        ReportValidationError,
    ) as exc:
        print(f"agent llm fallback: {type(exc).__name__}", flush=True)
        return None


def _generate_report(
    *,
    run_id: str,
    site_id: str,
    snapshot: dict[str, Any],
    trigger_type: str,
) -> dict[str, Any]:
    rule_report = build_rule_report(snapshot)
    report = rule_report
    mode = "rules"
    candidate = _llm_report(snapshot)
    if candidate is not None:
        if candidate.get("generatedBy") != "llm":
            raise ReportValidationError("LLM candidate must declare generatedBy=llm")
        report = validate_report(candidate, snapshot)
        mode = "llm"

    created = data.call(
        "agent.report_create",
        {
            "runId": run_id,
            "siteId": site_id,
            "snapshotId": snapshot["snapshotId"],
            "reportType": report["reportType"],
            "riskLevel": report["riskLevel"],
            "summary": report["summary"],
            "findings": report["findings"],
            "recommendations": report["recommendations"],
            "citations": report["citations"],
            "generatedBy": report["generatedBy"],
            "coverage": snapshot["coverage"],
            "dataStartedAt": snapshot["window"]["from"],
            "dataEndedAt": snapshot["window"]["to"],
        },
    ).result
    report_id = str(created.get("reportId", ""))
    data.call(
        "agent.task_upsert",
        {
            "taskId": f"task-{run_id}",
            "runId": run_id,
            "ownerServiceId": SERVICE_ID,
            "taskType": "LIVE_SITUATION",
            "status": "DONE",
            "pinned": False,
            "priority": 50 if report["riskLevel"] in {"high", "critical"} else 20,
            "idempotencyKey": f"task-{run_id}",
            "siteId": site_id,
        },
    )
    data.call("agent.run.finish", {"runId": run_id, "status": "DONE"})
    return {
        "runId": run_id,
        "reportId": report_id,
        "mode": mode,
        "riskLevel": report["riskLevel"],
        "triggerType": trigger_type,
        "snapshotId": snapshot["snapshotId"],
        "coverage": snapshot["coverage"],
    }


def handle_report(params: dict[str, Any]) -> dict[str, Any]:
    report_type = str(params.get("reportType", "situation"))
    if report_type != "situation":
        raise ValueError("reportType must be situation")
    snapshot = _snapshot(params)
    site_id = snapshot["siteId"]
    run = data.call(
        "agent.run.begin",
        {
            "siteId": site_id,
            "triggerType": "USER_REPORT",
            "requesterUserId": params.get("requesterUserId"),
            "reportType": report_type,
            "snapshotId": snapshot["snapshotId"],
        },
    ).result
    run_id = str(run["runId"])
    try:
        result = _generate_report(
            run_id=run_id,
            site_id=site_id,
            snapshot=snapshot,
            trigger_type="USER_REPORT",
        )
        result["report"] = data.call("agent.report.get", {"reportId": result["reportId"]}).result
        return result
    except Exception as exc:
        try:
            data.call("agent.run.finish", {"runId": run_id, "status": "FAILED", "error": type(exc).__name__})
        finally:
            raise


def run_once(schedule: dict[str, Any]) -> None:
    site_id = str(schedule.get("siteId", "site-demo"))
    request = SnapshotRequest(
        requester_user_id=PROVIDER_ACTOR,
        site_id=site_id,
        permission_keys=ALL_SNAPSHOT_PERMISSIONS,
        is_root=True,
    )
    snapshot = build_snapshot(
        request,
        data_client=data,
        device_client=device,
        media_client=media,
        ops_client=ops,
    )
    run = data.call(
        "agent.run.begin",
        {
            "siteId": site_id,
            "scheduleId": schedule.get("scheduleId", ""),
            "triggerType": schedule.get("triggerType", "SCHEDULED"),
            "snapshotId": snapshot["snapshotId"],
        },
    ).result
    run_id = str(run["runId"])
    try:
        result = _generate_report(
            run_id=run_id,
            site_id=site_id,
            snapshot=snapshot,
            trigger_type=str(schedule.get("triggerType", "SCHEDULED")),
        )
        print(f"agent report published {result.get('reportId')}", flush=True)
    except Exception as exc:
        try:
            data.call("agent.run.finish", {"runId": run_id, "status": "FAILED", "error": type(exc).__name__})
        finally:
            raise


def main() -> None:
    start_report_server(handle_report)
    while True:
        try:
            due = data.call("agent.schedule_due", {}).result
            if due.get("due"):
                run_once(due)
        except Exception as exc:
            print(f"agent loop warning: {type(exc).__name__}", flush=True)
        time.sleep(5)


if __name__ == "__main__":
    main()
