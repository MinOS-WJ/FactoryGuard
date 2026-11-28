from __future__ import annotations

import asyncio
import time
from datetime import UTC, datetime
from typing import Any

from app.agent.chat_server import start_chat_server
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
    if ops_data.get("modules"):
        citations.append({"type": "ops", "targetId": "ops.snapshot", "label": "当前运维快照"})
    return risk, "\n".join(lines), findings, citations


def _collect_facts(site_id: str, allow: dict[str, bool]) -> dict[str, Any]:
    contexts: dict[str, str] = {}
    try:
        if allow.get("incident") or allow.get("evidence"):
            contexts["data"] = data.call("agent.context.install", {
                "serviceId": SERVICE_ID, "siteId": site_id,
                "tools": ["incident.list", "incident.detail", "evidence.status"],
            }).result["token"]
        if allow.get("device"):
            contexts["device"] = device.call("agent.context.install", {
                "serviceId": SERVICE_ID, "siteId": site_id, "tools": ["device.health"]}).result["token"]
        if allow.get("media") or allow.get("evidence"):
            contexts["media"] = media.call("agent.context.install", {
                "serviceId": SERVICE_ID, "siteId": site_id, "tools": ["recording.health"]}).result["token"]
        if allow.get("ops"):
            contexts["ops"] = ops.call("agent.context.install", {
                "serviceId": SERVICE_ID, "siteId": site_id, "tools": ["ops.snapshot"]}).result["token"]

        incidents: list[dict[str, Any]] = []
        if allow.get("incident") and "data" in contexts:
            incidents = data.call("agent.tool_query", {
                "contextToken": contexts["data"], "tool": "incident.list"}).result.get("data", [])
        ops_data: dict[str, Any] = {"modules": []}
        if allow.get("ops") and "ops" in contexts:
            ops_data = ops.call("agent.tool_query", {"contextToken": contexts["ops"], "tool": "ops.snapshot"}).result
        device_health: list[dict[str, Any]] = []
        if allow.get("device") and "device" in contexts:
            device_health = device.call("agent.tool_query", {
                "contextToken": contexts["device"], "tool": "device.health"}).result.get("data", [])
        recording_health: list[dict[str, Any]] = []
        if allow.get("media") and "media" in contexts:
            recording_health = media.call("agent.tool_query", {
                "contextToken": contexts["media"], "tool": "recording.health"}).result.get("data", [])
        evidence: list[dict[str, Any]] = []
        if allow.get("evidence") and "data" in contexts:
            for item in [i for i in incidents if i.get("severity") in {"high", "critical"}][:5]:
                evidence.append(data.call("agent.tool_query", {
                    "contextToken": contexts["data"], "tool": "evidence.status", "incidentId": item["id"]}).result)
        return {"siteId": site_id, "observedAt": _now(), "incidents": incidents, "ops": ops_data,
                "deviceHealth": device_health, "recordingHealth": recording_health, "evidenceHealth": evidence}
    finally:
        for name, client in (("data", data), ("device", device), ("media", media), ("ops", ops)):
            if name in contexts:
                try:
                    client.call("agent.context.revoke", {"token": contexts[name]})
                except Exception:
                    pass


def _rule_chat_answer(question: str, facts: dict[str, Any]) -> tuple[str, str, list[dict[str, Any]]]:
    incidents = facts.get("incidents", [])
    ops_data = facts.get("ops", {})
    device_health = facts.get("deviceHealth", [])
    recording_health = facts.get("recordingHealth", [])
    risk, summary, _findings, citations = _rule_report(facts["siteId"], incidents, ops_data)
    query = question.lower()
    if any(word in query for word in ("险情", "告警", "事件", "incident")):
        open_items = [item for item in incidents if item.get("status") != "CLOSED"]
        if not open_items:
            answer = f"{summary}\n当前授权范围内没有未关闭险情。"
        else:
            rows = [f"- {item.get('incidentNo')}｜{item.get('title')}｜{item.get('severity')}｜{item.get('status')}"
                    for item in open_items[:10]]
            answer = summary + "\n未关闭险情：\n" + "\n".join(rows)
    elif any(word in query for word in ("设备", "频道", "在线", "掉线", "device")):
        online = sum(1 for item in device_health if item.get("status") == "ONLINE")
        answer = f"数据时间：{facts['observedAt']}\n覆盖场所：{facts['siteId']}\n设备健康：{online}/{len(device_health)} 路在线。"
        if device_health:
            answer += "\n" + "；".join(f"{item.get('channelId')}={item.get('status')}" for item in device_health)
    elif any(word in query for word in ("录像", "媒体", "视频", "hls", "证据")):
        answer = f"数据时间：{facts['observedAt']}\n覆盖场所：{facts['siteId']}\n媒体会话状态："
        answer += "；".join(f"{item.get('channelId')}={item.get('status')}" for item in recording_health) or "当前没有活动媒体会话"
        evidence_items = [entry for group in facts.get("evidenceHealth", []) for entry in group.get("data", [])]
        if evidence_items:
            answer += "\n证据状态：" + "；".join(f"{item.get('incidentId')}={item.get('status')}" for item in evidence_items[:10])
    elif any(word in query for word in ("运维", "cpu", "内存", "磁盘", "模块", "ops")):
        modules = ops_data.get("modules", [])
        host = ops_data.get("host", {})
        answer = (f"数据时间：{facts['observedAt']}\n覆盖场所：{facts['siteId']}\n"
                  f"CPU：{host.get('cpuPercent', '无权限')}，内存：{host.get('memoryPercent', '无权限')}%。\n"
                  "模块：" + "；".join(f"{item.get('module')}={item.get('status')}" for item in modules))
    else:
        answer = summary
    answer += f"\n\n限制：仅分析 {facts['siteId']} 的授权只读事实；Agent 不执行处置。"
    return risk, answer, citations


def handle_query(params: dict[str, Any]) -> dict[str, Any]:
    question = str(params.get("message", "")).strip()
    if not question:
        raise ValueError("message is required")
    site_id = str(params.get("siteId") or "site-demo")
    allow_value = params.get("allow")
    allow: dict[str, bool] = ({str(key): bool(value) for key, value in allow_value.items()}
                              if isinstance(allow_value, dict) else {})
    run = data.call("agent.run.begin", {"siteId": site_id, "triggerType": "USER_QUERY"}).result
    run_id = run["runId"]
    try:
        facts = _collect_facts(site_id, allow)
        facts["userQuestion"] = question
        facts["conversation"] = params.get("history", [])[-10:]
        risk, answer, citations = _rule_chat_answer(question, facts)
        mode = "rule"
        provider = data.call("provider.config.get", {"requesterUserId": ROOT_ACTOR}).result
        if provider.get("configured") and provider.get("enabled") and provider.get("hasApiKey"):
            try:
                secret = data.call("provider.secret.get", {"requesterUserId": ROOT_ACTOR}).result["apiKey"]
                enhanced = asyncio.run(call_llm(provider, secret, facts))
                if enhanced.strip():
                    answer = enhanced.strip()[:8000]
                    mode = "llm"
            except (IpcError, LlmError, Exception):
                mode = "rule_fallback"
        data.call("agent.run.finish", {"runId": run_id, "status": "DONE"})
        return {"text": answer, "citations": citations, "riskLevel": risk, "mode": mode, "generatedAt": _now()}
    except Exception:
        data.call("agent.run.finish", {"runId": run_id, "status": "FAILED", "error": "agent_query_failed"})
        raise


def run_once(schedule: dict[str, Any]) -> None:
    site_id = schedule.get("siteId", "site-demo")
    run = data.call("agent.run.begin", {"siteId": site_id, "scheduleId": schedule.get("scheduleId", ""),
                                         "triggerType": schedule.get("triggerType", "SCHEDULED")}).result
    run_id = run["runId"]
    try:
        facts = _collect_facts(site_id, {"incident": True, "evidence": True, "device": True, "media": True, "ops": True})
        incidents = facts["incidents"]
        ops_data = facts["ops"]
        ops_data["deviceHealth"] = facts["deviceHealth"]
        ops_data["recordingHealth"] = facts["recordingHealth"]
        ops_data["evidenceHealth"] = facts["evidenceHealth"]
        risk, summary, findings, citations = _rule_report(site_id, incidents, ops_data)
        provider = data.call("provider.config.get", {"requesterUserId": ROOT_ACTOR}).result
        if provider.get("configured") and provider.get("enabled") and provider.get("hasApiKey"):
            try:
                secret = data.call("provider.secret.get", {"requesterUserId": ROOT_ACTOR}).result
                enhanced = asyncio.run(call_llm(provider, secret["apiKey"], facts))
                if enhanced.strip():
                    summary = enhanced.strip()[:8000] + f"\n数据时间：{_now()}\n限制：仅分析授权场所 {site_id}。"
            except (IpcError, LlmError, Exception):
                pass
        report = data.call("agent.report_create", {"runId": run_id, "siteId": site_id, "reportType": "LIVE_SITUATION",
                                                    "riskLevel": risk, "summary": summary, "findings": findings,
                                                    "citations": citations, "dataStartedAt": _now(), "dataEndedAt": _now()}).result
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
    start_chat_server(handle_query)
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
