from __future__ import annotations

import copy
import json
from dataclasses import dataclass
from datetime import UTC, datetime, timedelta
from typing import Any

import pytest
from app.agent.report import (
    ReportValidationError,
    build_rule_report,
    parse_llm_report,
    render_prompt,
    validate_report,
)
from app.agent.snapshot import (
    MAX_INCIDENTS,
    MAX_SNAPSHOT_BYTES,
    SnapshotRequest,
    build_snapshot,
)


@dataclass
class _Result:
    result: dict[str, Any]


class FakeIpc:
    def __init__(self, results: dict[str, dict[str, Any]] | None = None) -> None:
        self.results = results or {}
        self.calls: list[tuple[str, dict[str, Any] | None, dict[str, Any] | None]] = []

    def call(
        self,
        method: str,
        params: dict[str, Any] | None = None,
        *,
        meta: dict[str, Any] | None = None,
    ) -> _Result:
        self.calls.append((method, params, meta))
        return _Result(copy.deepcopy(self.results.get(method, {})))


def _build(
    request: SnapshotRequest,
    *,
    data: FakeIpc | None = None,
    device: FakeIpc | None = None,
    media: FakeIpc | None = None,
    ops: FakeIpc | None = None,
    now: datetime | None = None,
) -> dict[str, Any]:
    observed = now or datetime(2026, 11, 30, 10, 0, tzinfo=UTC)
    return build_snapshot(
        request,
        data_client=data or FakeIpc(),
        device_client=device or FakeIpc({"device.health": {"data": []}}),
        media_client=media or FakeIpc({"media.status": {"sessions": [], "clips": []}}),
        ops_client=ops
        or FakeIpc(
            {
                "ops.snapshot.pull": {
                    "sampledAt": observed.isoformat(),
                    "status": "READY",
                    "host": {},
                    "summary": {},
                    "modules": [],
                }
            }
        ),
        now=observed,
    )


def _request(*permissions: str) -> SnapshotRequest:
    return SnapshotRequest(
        requester_user_id="user-root",
        site_id="site-demo",
        permission_keys=frozenset(permissions),
        is_root=False,
    )


def _incident(
    incident_id: str,
    *,
    site_id: str = "site-demo",
    severity: str = "high",
    occurred_at: datetime | None = None,
    title: str = "东门禁区入侵",
) -> dict[str, Any]:
    return {
        "id": incident_id,
        "incidentNo": f"INC-{incident_id}",
        "title": title,
        "severity": severity,
        "status": "OPEN",
        "siteId": site_id,
        "siteName": "演示场所",
        "channelName": "东门",
        "occurredAt": (occurred_at or datetime(2026, 11, 30, 9, 30, tzinfo=UTC)).isoformat(),
    }


def _base_snapshot() -> dict[str, Any]:
    incident_fact = {
        "factId": "incident:inc-1",
        "type": "incident",
        "observedAt": "2026-11-30T09:30:00Z",
        "source": "fg-data",
        "data": {
            "incidentNo": "INC-1",
            "title": "东门禁区入侵",
            "severity": "high",
            "status": "OPEN",
            "siteId": "site-demo",
            "siteName": "演示场所",
            "channelName": "东门",
        },
    }
    module_fact = {
        "factId": "ops:fg-media",
        "module": "fg-media",
        "status": "READY",
        "observedAt": "2026-11-30T10:00:00Z",
    }
    return {
        "schemaVersion": "agent-snapshot/v1",
        "snapshotId": "snapshot-1",
        "generatedAt": "2026-11-30T10:00:00Z",
        "reportType": "situation",
        "siteId": "site-demo",
        "window": {"from": "2026-11-29T10:00:00Z", "to": "2026-11-30T10:00:00Z"},
        "requester": {
            "userId": "user-root",
            "siteIds": ["site-demo"],
            "permissionKeys": ["incident.view", "ops.server.view"],
        },
        "facts": [incident_fact],
        "moduleHealth": [module_fact],
        "coverage": {"complete": True, "missingSources": [], "notes": []},
    }


def test_without_incident_permission_snapshot_does_not_query_incidents() -> None:
    data = FakeIpc({"incident.list": {"incidents": [_incident("inc-1")]}})
    snapshot = _build(_request("ops.server.view"), data=data)

    assert not any(method == "incident.list" for method, _, _ in data.calls)
    assert not [fact for fact in snapshot["facts"] if fact["type"] == "incident"]
    assert any("未授权读取险情" in note for note in snapshot["coverage"]["notes"])


def test_snapshot_filters_incidents_by_authorized_site_and_window() -> None:
    now = datetime(2026, 11, 30, 10, 0, tzinfo=UTC)
    data = FakeIpc(
        {
            "incident.list": {
                "incidents": [
                    _incident("visible", occurred_at=now - timedelta(hours=1)),
                    _incident("other-site", site_id="site-other", occurred_at=now - timedelta(hours=1)),
                    _incident("stale", occurred_at=now - timedelta(hours=25)),
                ]
            }
        }
    )
    snapshot = _build(_request("incident.view"), data=data, now=now)

    incident_facts = [fact for fact in snapshot["facts"] if fact["type"] == "incident"]
    assert [fact["factId"] for fact in incident_facts] == ["incident:visible"]


def test_snapshot_truncates_incident_count_with_visible_note() -> None:
    now = datetime(2026, 11, 30, 10, 0, tzinfo=UTC)
    incidents = [
        _incident(
            f"inc-{index:03d}",
            severity="low",
            occurred_at=now - timedelta(minutes=index + 1),
        )
        for index in range(MAX_INCIDENTS + 7)
    ]
    snapshot = _build(
        _request("incident.view"),
        data=FakeIpc({"incident.list": {"incidents": incidents}}),
        now=now,
    )

    assert len([fact for fact in snapshot["facts"] if fact["type"] == "incident"]) == MAX_INCIDENTS
    assert any("截断" in note for note in snapshot["coverage"]["notes"])


def test_snapshot_truncates_to_size_limit_and_marks_incomplete() -> None:
    now = datetime(2026, 11, 30, 10, 0, tzinfo=UTC)
    huge = _incident("huge", severity="low", occurred_at=now - timedelta(minutes=1), title="x" * (MAX_SNAPSHOT_BYTES + 1024))
    snapshot = _build(
        _request("incident.view"),
        data=FakeIpc({"incident.list": {"incidents": [huge]}}),
        now=now,
    )

    assert snapshot["facts"] == []
    assert snapshot["coverage"]["complete"] is False
    assert "snapshot-size" in snapshot["coverage"]["missingSources"]
    assert any("512 KiB" in note for note in snapshot["coverage"]["notes"])


def test_fixed_prompt_uses_snapshot_only_and_has_no_chat_or_tool_surface() -> None:
    prompt = render_prompt(_base_snapshot())

    assert "AgentSnapshot" in prompt
    assert "不得请求更多数据" in prompt
    assert "tool" not in prompt.lower()
    assert "history" not in prompt.lower()
    assert "用户自由文本" not in prompt


def test_rule_report_passes_the_same_validator() -> None:
    snapshot = _base_snapshot()
    report = build_rule_report(snapshot)

    assert validate_report(report, snapshot) == report
    assert report["generatedBy"] == "rules"
    assert report["citations"] == [{"factId": "incident:inc-1", "label": "INC-1"}]


def test_parser_rejects_invalid_json_and_unknown_fact_id() -> None:
    snapshot = _base_snapshot()
    with pytest.raises(ReportValidationError, match="valid JSON"):
        parse_llm_report("not-json", snapshot)

    report = build_rule_report(snapshot)
    report["citations"][0]["factId"] = "incident:outside-snapshot"
    with pytest.raises(ReportValidationError, match="unknown"):
        validate_report(report, snapshot)


def test_parser_rejects_rule_report_as_llm_output() -> None:
    snapshot = _base_snapshot()

    with pytest.raises(ReportValidationError, match="generatedBy=llm"):
        parse_llm_report(json.dumps(build_rule_report(snapshot)), snapshot)


@pytest.mark.parametrize(
    "unsafe",
    [
        "请访问 https://example.invalid/private",
        "证据位于 /var/lib/factoryguard/evidence.mp4",
        "Authorization: Bearer abc.def.ghi",
    ],
)
def test_validator_rejects_urls_paths_and_tokens(unsafe: str) -> None:
    snapshot = _base_snapshot()
    report = build_rule_report(snapshot)
    report["summary"] = unsafe

    with pytest.raises(ReportValidationError):
        validate_report(report, snapshot)


def test_incomplete_coverage_rejects_absence_or_normal_claims() -> None:
    snapshot = _base_snapshot()
    snapshot["coverage"] = {
        "complete": False,
        "missingSources": ["fg-device"],
        "notes": ["设备数据未覆盖"],
    }

    assert build_rule_report(snapshot)["generatedBy"] == "rules"
    report = build_rule_report(snapshot)
    report["summary"] = "设备状态正常，未发现异常。"
    with pytest.raises(ReportValidationError, match="uncovered"):
        validate_report(report, snapshot)


def test_validator_rejects_completed_actions_and_extra_fields() -> None:
    snapshot = _base_snapshot()
    report = build_rule_report(snapshot)
    report["recommendations"] = [
        {"text": "已关闭险情并通知值班人员。", "factIds": ["incident:inc-1"]}
    ]
    with pytest.raises(ReportValidationError):
        validate_report(report, snapshot)

    report = build_rule_report(snapshot)
    report["hidden"] = "not allowed"
    with pytest.raises(ReportValidationError, match="whitelist"):
        validate_report(report, snapshot)


def test_validator_rejects_mismatched_snapshot_id() -> None:
    snapshot = _base_snapshot()
    report = build_rule_report(snapshot)
    report["snapshotId"] = "another-snapshot"

    with pytest.raises(ReportValidationError, match="snapshotId"):
        validate_report(report, snapshot)

    assert json.loads(json.dumps(report))["schemaVersion"] == "agent-report/v1"
