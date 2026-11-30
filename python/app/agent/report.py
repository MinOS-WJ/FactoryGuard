from __future__ import annotations

import copy
import json
import re
from typing import Any

RISK_LEVELS = {"low", "medium", "high", "critical"}
GENERATED_BY = {"llm", "rules"}
TOP_LEVEL_KEYS = {
    "schemaVersion",
    "reportType",
    "snapshotId",
    "riskLevel",
    "summary",
    "findings",
    "recommendations",
    "citations",
    "generatedBy",
}
FINDING_KEYS = {"findingId", "severity", "type", "title", "detail", "factIds"}
RECOMMENDATION_KEYS = {"text", "factIds"}
CITATION_KEYS = {"factId", "label"}

REPORT_SCHEMA = {
    "schemaVersion": "agent-report/v1",
    "reportType": "situation",
    "snapshotId": "<must equal snapshot.snapshotId>",
    "riskLevel": "low|medium|high|critical",
    "summary": "string, <= 1000 characters",
    "findings": [
        {
            "findingId": "stable short id",
            "severity": "low|medium|high|critical",
            "type": "UPPER_SNAKE_CASE",
            "title": "string",
            "detail": "string",
            "factIds": ["factId from snapshot"],
        }
    ],
    "recommendations": [{"text": "string", "factIds": ["factId from snapshot"]}],
    "citations": [{"factId": "factId from snapshot", "label": "human readable label"}],
    "generatedBy": "llm|rules",
}


class ReportValidationError(ValueError):
    pass


def _fact_lookup(snapshot: dict[str, Any]) -> dict[str, dict[str, Any]]:
    lookup: dict[str, dict[str, Any]] = {}
    for collection in ("facts", "moduleHealth"):
        values = snapshot.get(collection, [])
        if not isinstance(values, list):
            continue
        for item in values:
            if isinstance(item, dict) and isinstance(item.get("factId"), str):
                lookup[item["factId"]] = item
    return lookup


def _fact_label(fact: dict[str, Any]) -> str:
    data = fact.get("data")
    if isinstance(data, dict):
        for key in ("incidentNo", "channelId", "evidenceId"):
            value = data.get(key)
            if value:
                return str(value)
    for key in ("module", "factId"):
        value = fact.get(key)
        if value:
            return str(value)
    return "事实"


def _facts_of_type(snapshot: dict[str, Any], fact_type: str) -> list[dict[str, Any]]:
    facts = snapshot.get("facts", [])
    if not isinstance(facts, list):
        return []
    return [item for item in facts if isinstance(item, dict) and item.get("type") == fact_type]


def _deduplicate_citations(items: list[dict[str, str]]) -> list[dict[str, str]]:
    result: list[dict[str, str]] = []
    seen: set[str] = set()
    for item in items:
        fact_id = item["factId"]
        if fact_id in seen:
            continue
        seen.add(fact_id)
        result.append(item)
        if len(result) >= 50:
            break
    return result


def build_rule_report(snapshot: dict[str, Any]) -> dict[str, Any]:
    incidents = _facts_of_type(snapshot, "incident")
    evidence = _facts_of_type(snapshot, "evidence")
    modules = snapshot.get("moduleHealth", [])
    if not isinstance(modules, list):
        modules = []

    open_incidents = [
        item for item in incidents
        if str(item.get("data", {}).get("status", "")).upper() != "CLOSED"
    ]
    critical = [
        item for item in open_incidents
        if item.get("data", {}).get("severity") == "critical"
    ]
    severe = [
        item for item in open_incidents
        if item.get("data", {}).get("severity") in {"high", "critical"}
    ]
    unhealthy_modules = [
        item for item in modules
        if isinstance(item, dict) and item.get("status") != "READY"
    ]
    evidence_not_ready = [
        item for item in evidence
        if str(item.get("data", {}).get("status", "")).upper() != "READY"
    ]
    coverage = snapshot.get("coverage", {}) if isinstance(snapshot.get("coverage"), dict) else {}
    coverage_complete = bool(coverage.get("complete", False))

    if critical:
        risk = "critical"
    elif severe or unhealthy_modules:
        risk = "high"
    elif open_incidents or evidence_not_ready or not coverage_complete:
        risk = "medium"
    else:
        risk = "low"

    summary_parts = [
        f"覆盖场所：{snapshot.get('siteId', '未知')}。",
        f"授权快照含 {len(open_incidents)} 项未关闭险情，其中高危/紧急 {len(severe)} 项。",
        f"模块健康事实 {len(modules)} 条，异常 {len(unhealthy_modules)} 条。",
        f"证据状态 {len(evidence)} 条，未就绪 {len(evidence_not_ready)} 条。",
    ]
    if not coverage_complete:
        missing = coverage.get("missingSources", [])
        summary_parts.append("数据覆盖不完整：" + ("、".join(str(item) for item in missing) or "未说明来源") + "。")
    summary_parts.append("本报告仅基于固定时间窗内的授权只读快照，不执行任何业务处置。")
    summary = "".join(summary_parts)[:1000]

    findings: list[dict[str, Any]] = []
    if critical:
        findings.append(
            {
                "findingId": "finding-1",
                "severity": "critical",
                "type": "OPEN_CRITICAL_INCIDENT",
                "title": "存在未关闭紧急险情",
                "detail": f"当前快照中有 {len(critical)} 项未关闭紧急险情，需要人工核对。",
                "factIds": [str(item.get("factId")) for item in critical[:5]],
            }
        )
    elif severe:
        findings.append(
            {
                "findingId": "finding-1",
                "severity": "high",
                "type": "OPEN_HIGH_INCIDENT",
                "title": "存在未关闭高危险情",
                "detail": f"当前快照中有 {len(severe)} 项未关闭高危或紧急险情，需要人工核对。",
                "factIds": [str(item.get("factId")) for item in severe[:5]],
            }
        )
    if unhealthy_modules:
        next_id = len(findings) + 1
        findings.append(
            {
                "findingId": f"finding-{next_id}",
                "severity": "high",
                "type": "MODULE_UNHEALTHY",
                "title": "存在异常模块",
                "detail": "快照中以下模块状态不是 READY：" + "、".join(
                    str(item.get("module", "unknown")) for item in unhealthy_modules[:5]
                ),
                "factIds": [str(item.get("factId")) for item in unhealthy_modules[:5]],
            }
        )
    if evidence_not_ready:
        next_id = len(findings) + 1
        findings.append(
            {
                "findingId": f"finding-{next_id}",
                "severity": "medium",
                "type": "EVIDENCE_NOT_READY",
                "title": "存在未就绪证据",
                "detail": f"当前快照中有 {len(evidence_not_ready)} 条证据未处于 READY 状态。",
                "factIds": [str(item.get("factId")) for item in evidence_not_ready[:5]],
            }
        )
    if not coverage_complete:
        next_id = len(findings) + 1
        coverage_fact_ids = [
            str(item.get("factId")) for item in modules[:1] if isinstance(item, dict)
        ]
        findings.append(
            {
                "findingId": f"finding-{next_id}",
                "severity": "medium",
                "type": "COVERAGE_GAP",
                "title": "快照覆盖不完整",
                "detail": "部分数据源未能提供事实，本报告不会把缺失数据解释为不存在。",
                "factIds": coverage_fact_ids,
            }
        )

    recommendations: list[dict[str, Any]] = [
        {
            "text": "请值班人员核对未关闭险情及异常模块；Agent 仅提供文字建议。",
            "factIds": [str(item.get("factId")) for item in (severe[:3] or unhealthy_modules[:3])],
        }
    ]
    if evidence_not_ready:
        recommendations.append(
            {
                "text": "请核对未就绪证据的生成状态和失败原因。",
                "factIds": [str(item.get("factId")) for item in evidence_not_ready[:3]],
            }
        )
    if not coverage_complete:
        recommendations.append(
            {
                "text": "请补充或恢复未覆盖的数据源后重新生成报告。",
                "factIds": [],
            }
        )

    lookup = _fact_lookup(snapshot)
    citation_facts = severe[:10] + evidence_not_ready[:10] + unhealthy_modules[:10]
    citations = _deduplicate_citations(
        [
            {"factId": str(item.get("factId")), "label": _fact_label(item)}
            for item in citation_facts
            if str(item.get("factId")) in lookup
        ]
    )

    return {
        "schemaVersion": "agent-report/v1",
        "reportType": str(snapshot.get("reportType", "situation")),
        "snapshotId": str(snapshot.get("snapshotId", "")),
        "riskLevel": risk,
        "summary": summary,
        "findings": findings[:20],
        "recommendations": recommendations[:20],
        "citations": citations,
        "generatedBy": "rules",
    }


def render_prompt(snapshot: dict[str, Any]) -> str:
    return (
        "你是 FactoryGuard 固定态势报告生成器。\n"
        "只读取下方 AgentSnapshot，不得请求更多数据、切换场所、调用工具或补充外部知识。\n"
        "只输出一个 JSON 对象，不要输出 Markdown、代码围栏、解释或前后缀。\n"
        "必须使用 snapshot.snapshotId，所有 factIds 必须来自该快照。\n"
        "不得输出 URL、绝对路径、密码、令牌、设备凭据，不得把建议写成已经完成的处置。\n"
        "数据覆盖不足时明确写“未覆盖”，不得推断为正常、没有或不存在。\n"
        "输出 JSON 字段必须符合以下固定结构：\n"
        + json.dumps(REPORT_SCHEMA, ensure_ascii=False, separators=(",", ":"))
        + "\nAgentSnapshot：\n"
        + json.dumps(snapshot, ensure_ascii=False, separators=(",", ":"), sort_keys=True)
    )


def _require_text(value: Any, field: str, maximum: int) -> str:
    if not isinstance(value, str) or not value.strip():
        raise ReportValidationError(f"{field} must be a non-empty string")
    text = value.strip()
    if len(text) > maximum:
        raise ReportValidationError(f"{field} exceeds {maximum} characters")
    _reject_unsafe_text(text, field)
    return text


def _reject_unsafe_text(text: str, field: str) -> None:
    patterns = (
        (r"https?://|rtsp://|www\.", "URL is not allowed"),
        (r"(?<![\w.])/(?:[^\s/]+/)+[^\s]*", "absolute path is not allowed"),
        (r"bearer\s+[A-Za-z0-9._~+/=-]+", "bearer token is not allowed"),
        (r"api[_-]?key|password|passwd|private key|-----BEGIN", "secret material is not allowed"),
        (r"<[^>]+>|```|\*\*|!\[|\]\(", "markup is not allowed"),
        (r"已(?:关闭|通知|处置|执行|控制|删除)", "completed action claim is not allowed"),
    )
    for pattern, message in patterns:
        if re.search(pattern, text, flags=re.IGNORECASE):
            raise ReportValidationError(f"{field}: {message}")


def _validate_fact_ids(value: Any, known: set[str], field: str) -> list[str]:
    if not isinstance(value, list):
        raise ReportValidationError(f"{field} must be an array")
    result: list[str] = []
    for item in value:
        if not isinstance(item, str) or item not in known:
            raise ReportValidationError(f"{field} contains an unknown factId")
        if item not in result:
            result.append(item)
    return result


def validate_report(report: Any, snapshot: dict[str, Any]) -> dict[str, Any]:
    if not isinstance(report, dict):
        raise ReportValidationError("report must be an object")
    if set(report) != TOP_LEVEL_KEYS:
        raise ReportValidationError("report fields do not match the whitelist")
    if report.get("schemaVersion") != "agent-report/v1":
        raise ReportValidationError("invalid schemaVersion")
    if report.get("reportType") != snapshot.get("reportType"):
        raise ReportValidationError("reportType does not match the snapshot")
    if report.get("snapshotId") != snapshot.get("snapshotId"):
        raise ReportValidationError("snapshotId does not match the snapshot")
    if report.get("riskLevel") not in RISK_LEVELS:
        raise ReportValidationError("invalid riskLevel")
    if report.get("generatedBy") not in GENERATED_BY:
        raise ReportValidationError("invalid generatedBy")

    known = set(_fact_lookup(snapshot))
    summary = _require_text(report.get("summary"), "summary", 1000)

    findings_value = report.get("findings")
    if not isinstance(findings_value, list) or len(findings_value) > 20:
        raise ReportValidationError("findings must be an array with at most 20 items")
    findings: list[dict[str, Any]] = []
    for index, value in enumerate(findings_value):
        if not isinstance(value, dict) or set(value) != FINDING_KEYS:
            raise ReportValidationError(f"findings[{index}] fields do not match the whitelist")
        finding_id = _require_text(value.get("findingId"), f"findings[{index}].findingId", 80)
        if not re.fullmatch(r"[A-Za-z0-9:_-]+", finding_id):
            raise ReportValidationError(f"findings[{index}].findingId has invalid characters")
        severity = value.get("severity")
        if severity not in RISK_LEVELS:
            raise ReportValidationError(f"findings[{index}].severity is invalid")
        finding_type = _require_text(value.get("type"), f"findings[{index}].type", 64)
        if not re.fullmatch(r"[A-Z][A-Z0-9_]{2,63}", finding_type):
            raise ReportValidationError(f"findings[{index}].type must be upper snake case")
        findings.append(
            {
                "findingId": finding_id,
                "severity": severity,
                "type": finding_type,
                "title": _require_text(value.get("title"), f"findings[{index}].title", 200),
                "detail": _require_text(value.get("detail"), f"findings[{index}].detail", 500),
                "factIds": _validate_fact_ids(value.get("factIds"), known, f"findings[{index}].factIds"),
            }
        )

    recommendations_value = report.get("recommendations")
    if not isinstance(recommendations_value, list) or len(recommendations_value) > 20:
        raise ReportValidationError("recommendations must be an array with at most 20 items")
    recommendations: list[dict[str, Any]] = []
    for index, value in enumerate(recommendations_value):
        if not isinstance(value, dict) or set(value) != RECOMMENDATION_KEYS:
            raise ReportValidationError(f"recommendations[{index}] fields do not match the whitelist")
        recommendations.append(
            {
                "text": _require_text(value.get("text"), f"recommendations[{index}].text", 500),
                "factIds": _validate_fact_ids(
                    value.get("factIds"), known, f"recommendations[{index}].factIds"
                ),
            }
        )

    citations_value = report.get("citations")
    if not isinstance(citations_value, list) or len(citations_value) > 50:
        raise ReportValidationError("citations must be an array with at most 50 items")
    citations: list[dict[str, str]] = []
    seen_citations: set[str] = set()
    for index, value in enumerate(citations_value):
        if not isinstance(value, dict) or set(value) != CITATION_KEYS:
            raise ReportValidationError(f"citations[{index}] fields do not match the whitelist")
        fact_id = value.get("factId")
        if not isinstance(fact_id, str) or fact_id not in known:
            raise ReportValidationError(f"citations[{index}].factId is unknown")
        if fact_id in seen_citations:
            raise ReportValidationError("citations contain duplicate factIds")
        seen_citations.add(fact_id)
        citations.append(
            {"factId": fact_id, "label": _require_text(value.get("label"), f"citations[{index}].label", 200)}
        )

    coverage = snapshot.get("coverage", {}) if isinstance(snapshot.get("coverage"), dict) else {}
    if not coverage.get("complete", False):
        all_text = " ".join(
            [summary]
            + [item["title"] + item["detail"] for item in findings]
            + [item["text"] for item in recommendations]
        )
        if any(word in all_text for word in ("正常", "不存在", "没有发现")):
            raise ReportValidationError("uncovered data cannot be described as normal or absent")

    return {
        "schemaVersion": "agent-report/v1",
        "reportType": snapshot["reportType"],
        "snapshotId": snapshot["snapshotId"],
        "riskLevel": report["riskLevel"],
        "summary": summary,
        "findings": copy.deepcopy(findings),
        "recommendations": copy.deepcopy(recommendations),
        "citations": copy.deepcopy(citations),
        "generatedBy": report["generatedBy"],
    }


def parse_llm_report(text: str, snapshot: dict[str, Any]) -> dict[str, Any]:
    try:
        value = json.loads(text)
    except (json.JSONDecodeError, TypeError) as exc:
        raise ReportValidationError("LLM output is not valid JSON") from exc
    if not isinstance(value, dict) or value.get("generatedBy") != "llm":
        raise ReportValidationError("LLM output must declare generatedBy=llm")
    return validate_report(value, snapshot)
