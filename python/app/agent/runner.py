from __future__ import annotations

import asyncio
import time
from datetime import UTC, datetime
from typing import Any

from app.ipc.client import IpcError, data, device, media, ops
from app.network.security import LlmError, call_llm

ROOT_ACTOR = "user-root"
SERVICE_ID = "factoryguard-agent"


def _now() -> str:
    return datetime.now(UTC).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def _rule_report(site_id: str, incidents: list[dict[str, Any]], ops_data: dict[str, Any]) -> tuple[str, str, list[dict[str, Any]], list[dict[str, Any]]]:
    open_items = [i for i in incidents if i.get("status") not in {"CLOSED"}]
    severe = [i for i in open_items if i.get("severity") in {"high", "critical"}]
    modules = ops_data.get("modules", [])
    unhealthy = [m for m in modules if m.get("status") not in {"READY", "DEGRADED"}]
    risk = "high" if severe or unhealthy else ("medium" if open_items else "low")
    lines = [f"数据时间：{_now()}", f"覆盖场所：{site_id}", f"当前风险等级：{risk}",
             f"未关闭险情：{len(open_items)} 项，其中高危/紧急 {len(severe)} 项。",
             f"模块健康：{len(modules) - len(unhealthy)}/{len(modules)} 个已上报可用。"]
    if severe:
        lines.append("重点险情：" + "；".join(f"{i.get('incidentNo')} {i.get('title')}" for i in severe[:5]))
    if unhealthy:
        lines.append("异常模块：" + "、".join(str(m.get("module")) for m in unhealthy))
    lines.append("建议：请值班人员核对未关闭险情与异常模块；Agent 仅提供文字建议，不执行处置。")
    findings = []
    if severe:
        findings.append({"severity": risk, "type": "OPEN_HIGH_INCIDENT", "title": "存在未关闭高危险情",
                         "detail": f"当前有 {len(severe)} 项高危或紧急险情未关闭", "confidence": 0.98})
    if unhealthy:
        findings.append({"severity": "high", "type": "MODULE_UNHEALTHY", "title": "关键模块不可用",
                         "detail": "、".join(str(m.get("module")) for m in unhealthy), "confidence": 0.95})
    citations = [{"type": "incident", "targetId": i["id"], "label": i.get("incidentNo", i["id"])} for i in severe[:10]]
    citations.append({"type": "ops", "targetId": "ops.snapshot", "label": "当前运维快照"})
    return risk, "\n".join(lines), findings, citations


def run_once(schedule: dict[str, Any]) -> None:
    site_id = schedule.get("siteId", "site-demo")
    run = data.call("agent.run.begin", {"siteId": site_id, "scheduleId": schedule.get("scheduleId", ""),
                                         "triggerType": schedule.get("triggerType", "SCHEDULED")}).result
    run_id = run["runId"]
    try:
        contexts: dict[str, str] = {}
        try:
            for name, client, tools in (
                ("data", data, ["incident.list", "incident.detail", "evidence.status"]),
                ("device", device, ["device.health"]),
                ("media", media, ["recording.health"]),
                ("ops", ops, ["ops.snapshot"]),
            ):
                contexts[name] = client.call("agent.context.install", {
                    "serviceId": SERVICE_ID, "siteId": site_id, "tools": tools,
                }).result["token"]
            incidents = data.call("agent.tool_query", {
                "contextToken": contexts["data"], "tool": "incident.list"}).result.get("data", [])
            ops_data = ops.call("agent.tool_query", {"contextToken": contexts["ops"], "tool": "ops.snapshot"}).result
            device_health = device.call("agent.tool_query", {"contextToken": contexts["device"], "tool": "device.health"}).result
            recording_health = media.call("agent.tool_query", {"contextToken": contexts["media"], "tool": "recording.health"}).result
            evidence_snapshot = []
            for incident_item in [i for i in incidents if i.get("severity") in {"high", "critical"}][:5]:
                evidence_snapshot.append(data.call("agent.tool_query", {
                    "contextToken": contexts["data"], "tool": "evidence.status", "incidentId": incident_item["id"]}).result)
            ops_data["deviceHealth"] = device_health.get("data", [])
            ops_data["recordingHealth"] = recording_health.get("data", [])
            ops_data["evidenceHealth"] = evidence_snapshot
        finally:
            for name, client in (("data", data), ("device", device), ("media", media), ("ops", ops)):
                if name in contexts:
                    try:
                        client.call("agent.context.revoke", {"token": contexts[name]})
                    except Exception:
                        pass
        risk, summary, findings, citations = _rule_report(site_id, incidents, ops_data)
        provider = data.call("provider.config.get", {"requesterUserId": ROOT_ACTOR}).result
        if provider.get("configured") and provider.get("enabled") and provider.get("hasApiKey"):
            try:
                secret = data.call("provider.secret.get", {"requesterUserId": ROOT_ACTOR}).result
                facts = {"incidents": incidents[:50], "ops": ops_data, "observedAt": _now()}
                enhanced = asyncio.run(call_llm(provider, secret["apiKey"], facts))
                if enhanced.strip():
                    summary = enhanced.strip()[:8000] + f"\n数据时间：{_now()}\n限制：仅分析授权场所 {site_id}。"
            except (IpcError, LlmError, Exception):
                pass
        report = data.call("agent.report_create", {"runId": run_id, "siteId": site_id, "reportType": "LIVE_SITUATION",
                                                    "riskLevel": risk, "summary": summary, "findings": findings,
                                                    "citations": citations, "dataStartedAt": schedule.get("startedAt", _now()),
                                                    "dataEndedAt": _now()}).result
        data.call("agent.task_upsert", {"taskId": "task-" + run_id, "runId": run_id, "ownerServiceId": SERVICE_ID,
                                         "taskType": "LIVE_SITUATION", "status": "DONE", "pinned": False,
                                         "priority": 50 if risk == "high" else 20, "idempotencyKey": "task-" + run_id,
                                         "siteId": site_id})
        data.call("agent.run.finish", {"runId": run_id, "status": "DONE"})
        print(f"agent report published {report.get('reportId')}", flush=True)
    except Exception as exc:
        try:
            data.call("agent.run.finish", {"runId": run_id, "status": "FAILED", "error": type(exc).__name__})
        finally:
            raise


def main() -> None:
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


