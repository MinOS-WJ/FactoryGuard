#!/usr/bin/env python3
"""Phase 2 black-box validation for telemetry, standard events and risk rules."""

from __future__ import annotations

import argparse
import copy
import hashlib
import hmac
import json
import os
import re
import secrets
import socket
import subprocess
import sys
import tempfile
import time
from collections.abc import Mapping
from dataclasses import dataclass
from datetime import datetime, timedelta, timezone
from pathlib import Path
from typing import Any, cast

import httpx

REPO_ROOT = Path(__file__).resolve().parents[2]
EXPECTED_MODULES = {
    "fg-core",
    "fg-data",
    "fg-discovery",
    "fg-media",
    "fg-ops",
    "fg-egress",
    "fg-agent",
    "factoryguard-supervisor",
}


class Phase2Error(RuntimeError):
    """A failed Phase 2 acceptance assertion."""


@dataclass(frozen=True)
class Phase2Config:
    repo_root: Path = REPO_ROOT
    bin_root: Path = REPO_ROOT / "test" / "build" / "linux"
    host: str = "127.0.0.1"
    startup_timeout_seconds: float = 45.0
    keep_runtime: bool = False


def _free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


def _json_object(response: httpx.Response, label: str, expected_status: int | None = None) -> dict[str, Any]:
    if expected_status is not None and response.status_code != expected_status:
        raise Phase2Error(f"{label}: expected HTTP {expected_status}, got {response.status_code}: {response.text[:500]}")
    try:
        payload = response.json()
    except ValueError as exc:
        raise Phase2Error(f"{label}: response is not JSON") from exc
    if not isinstance(payload, dict):
        raise Phase2Error(f"{label}: response JSON is not an object")
    return cast(dict[str, Any], payload)


def _error_code(response: httpx.Response) -> str:
    try:
        payload = response.json()
    except ValueError:
        return ""
    if not isinstance(payload, dict):
        return ""
    error = payload.get("error")
    if not isinstance(error, dict):
        return ""
    code = error.get("code")
    return code if isinstance(code, str) else ""


def _iso_from_epoch(epoch: int) -> str:
    return datetime.fromtimestamp(epoch, timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def _now_utc() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def _unique(prefix: str) -> str:
    return f"{prefix}-{secrets.token_hex(8)}"


def _sign(secret: str, timestamp: str, nonce: str, source_id: str, credential_id: str, raw_body: bytes) -> str:
    material = b"\n".join(
        [timestamp.encode(), nonce.encode(), source_id.encode(), credential_id.encode(), raw_body]
    )
    return hmac.new(secret.encode("utf-8"), material, hashlib.sha256).hexdigest()


def _encode_body(body: Mapping[str, Any] | bytes) -> bytes:
    if isinstance(body, bytes):
        return body
    return json.dumps(body, separators=(",", ":"), ensure_ascii=False).encode("utf-8")


def _ingress_headers(
    source_id: str,
    credential_id: str,
    secret: str,
    raw_body: bytes,
) -> dict[str, str]:
    timestamp = str(int(time.time()))
    nonce = _unique("nonce")
    return {
        "Content-Type": "application/json",
        "X-FG-Source-Id": source_id,
        "X-FG-Credential-Id": credential_id,
        "X-FG-Timestamp": timestamp,
        "X-FG-Nonce": nonce,
        "X-FG-Signature": _sign(secret, timestamp, nonce, source_id, credential_id, raw_body),
    }


def _envelope(
    source_id: str,
    source_type: str,
    source_type_version: int,
    message_id: str,
    message_kind: str,
    payload: Mapping[str, Any],
    *,
    observed_at: str | None = None,
    sequence: int = 1,
) -> dict[str, Any]:
    return {
        "schemaVersion": "factoryguard.ingress/v1",
        "messageId": message_id,
        "messageKind": message_kind,
        "sourceId": source_id,
        "sourceType": source_type,
        "sourceTypeVersion": source_type_version,
        "siteId": "site-demo",
        "areaId": "area-east",
        "observedAt": observed_at if observed_at is not None else _now_utc(),
        "sequence": sequence,
        "payload": dict(payload),
    }


def _wait_for_health(client: httpx.Client, timeout: float) -> dict[str, Any]:
    deadline = time.monotonic() + timeout
    last_error = ""
    while time.monotonic() < deadline:
        try:
            response = client.get("/health")
            if response.status_code == 200:
                payload = _json_object(response, "health")
                if payload.get("status") == "READY":
                    modules = payload.get("modules")
                    if not isinstance(modules, list):
                        raise Phase2Error("health modules is not a list")
                    names = {str(item.get("name")) for item in modules if isinstance(item, dict)}
                    if names != EXPECTED_MODULES:
                        raise Phase2Error(f"health module set is incomplete: {sorted(names)}")
                    return payload
                last_error = f"health status={payload.get('status')}"
        except (httpx.HTTPError, Phase2Error) as exc:
            last_error = str(exc)
        time.sleep(0.25)
    raise Phase2Error(f"runtime health did not become READY: {last_error}")


def _bootstrap_and_login(client: httpx.Client, data_dir: Path) -> str:
    bootstrap_key = (data_dir / ".bootstrap-key").read_text(encoding="utf-8").strip()
    if not re.fullmatch(r"[0-9a-fA-F]{32}", bootstrap_key):
        raise Phase2Error("bootstrap key file is missing or invalid")
    status = _json_object(client.get("/api/bootstrap/status"), "bootstrap status", 200)
    if status.get("initialized") is not False:
        raise Phase2Error("fresh runtime unexpectedly has a root user")
    password = secrets.token_urlsafe(24) + "Aa1!"
    _json_object(
        client.post(
            "/api/bootstrap/root",
            headers={"X-FactoryGuard-Setup": "1"},
            json={
                "username": "root",
                "displayName": "Phase 2 Root",
                "password": password,
                "bootstrapKey": bootstrap_key,
            },
        ),
        "bootstrap root",
        200,
    )
    login = _json_object(
        client.post("/api/auth/login", json={"username": "root", "password": password}),
        "root login",
        200,
    )
    csrf = login.get("csrfToken")
    if not isinstance(csrf, str) or not csrf:
        raise Phase2Error("root login did not return a CSRF token")
    return csrf


def _create_source(
    client: httpx.Client,
    csrf_headers: Mapping[str, str],
    *,
    source_id: str,
    source_type: str,
    display_name: str,
) -> tuple[str, str]:
    body = {
        "sourceId": source_id,
        "sourceType": source_type,
        "sourceTypeVersion": 1,
        "siteId": "site-demo",
        "areaId": "area-east",
        "displayName": display_name,
        "credential": {"allowedCidrs": ["127.0.0.1/32"]},
    }
    result = _json_object(
        client.post("/api/sources", headers=csrf_headers, json=body),
        f"create source {source_id}",
        200,
    )
    secret = str(result.get("secret", ""))
    credential_id = str(cast(dict[str, Any], result.get("credential", {})).get("credentialId", ""))
    if result.get("created") is not True or not secret or not credential_id:
        raise Phase2Error(f"create source {source_id} did not return a one-time credential")
    return secret, credential_id


def _send_ingress(
    client: httpx.Client,
    source_id: str,
    credential_id: str,
    secret: str,
    body: Mapping[str, Any],
) -> tuple[httpx.Response, dict[str, str]]:
    raw = _encode_body(body)
    headers = _ingress_headers(source_id, credential_id, secret, raw)
    response = client.post("/api/ingress/v1/messages", content=raw, headers=headers, timeout=30.0)
    return response, headers


def _assert_processed(response: httpx.Response, label: str) -> dict[str, Any]:
    body = _json_object(response, label, 202)
    if body.get("processingStatus") != "PROCESSED":
        raise Phase2Error(f"{label} did not reach PROCESSED: {body.get('processingStatus')}")
    return body


def _scan_tree_for_needles(roots: list[Path], needles: list[str], label: str) -> None:
    encoded = [needle.encode("utf-8") for needle in needles if needle]
    for root in roots:
        if not root.exists():
            continue
        for path in root.rglob("*"):
            if not path.is_file() or path.stat().st_size > 64 * 1024 * 1024:
                continue
            content = path.read_bytes()
            for needle in encoded:
                if needle in content:
                    raise Phase2Error(f"{label} leaked into runtime file {path.name}")


def _start_runtime(config: Phase2Config, env: Mapping[str, str], run_dir: Path) -> None:
    result = subprocess.run(
        [str(config.repo_root / "scripts" / "start_linux.sh")],
        env=dict(env),
        cwd=config.repo_root,
        capture_output=True,
        text=True,
        check=False,
    )
    if result.returncode != 0:
        logs = run_dir / "supervisor.out.log"
        detail = logs.read_text(encoding="utf-8", errors="replace") if logs.exists() else ""
        raise Phase2Error(
            f"runtime failed to start (exit {result.returncode}): {result.stderr[-1000:]} {detail[-2000:]}"
        )


def _stop_runtime(config: Phase2Config, env: Mapping[str, str]) -> None:
    result = subprocess.run(
        [str(config.repo_root / "scripts" / "stop_linux.sh")],
        env=dict(env),
        cwd=config.repo_root,
        capture_output=True,
        text=True,
        check=False,
    )
    if result.returncode != 0:
        raise Phase2Error(f"runtime failed to stop: {result.stderr[-1000:]}")


def _rules(client: httpx.Client, site_id: str = "site-demo") -> list[dict[str, Any]]:
    payload = _json_object(client.get("/api/risk-rules", params={"siteId": site_id}), "risk rule list", 200)
    rules = payload.get("rules")
    if not isinstance(rules, list):
        raise Phase2Error("risk rule list does not contain rules")
    return [cast(dict[str, Any], item) for item in rules if isinstance(item, dict)]


def _triggers(client: httpx.Client, rule_id: str) -> list[dict[str, Any]]:
    payload = _json_object(
        client.get("/api/risk-triggers", params={"siteId": "site-demo", "areaId": "area-east", "ruleId": rule_id}),
        f"risk trigger list for {rule_id}",
        200,
    )
    triggers = payload.get("triggers")
    if not isinstance(triggers, list):
        raise Phase2Error(f"risk trigger list for {rule_id} did not contain triggers")
    return [cast(dict[str, Any], item) for item in triggers if isinstance(item, dict)]


def _sample_ids(
    client: httpx.Client,
    source_ids: list[str],
    from_time: str,
    to_time: str,
) -> list[str]:
    payload = _json_object(
        client.get(
            "/api/telemetry/samples",
            params={
                "siteId": "site-demo",
                "sourceIds": ",".join(source_ids),
                "mode": "range",
                "from": from_time,
                "to": to_time,
                "limit": "100",
            },
        ),
        "telemetry sample query",
        200,
    )
    samples = payload.get("samples")
    if not isinstance(samples, list):
        raise Phase2Error("telemetry sample query did not contain samples")
    return [str(cast(dict[str, Any], item).get("id", "")) for item in samples if isinstance(item, dict)]


def run_phase2_blackbox(config: Phase2Config) -> dict[str, Any]:
    temp = tempfile.TemporaryDirectory(prefix="fg31-phase2-")
    data_dir = Path(temp.name) / "data"
    run_dir = Path(temp.name) / "run"
    data_dir.mkdir(parents=True)
    run_dir.mkdir(parents=True)
    port = _free_port()
    base_url = f"http://{config.host}:{port}"
    env = os.environ.copy()
    for key in (
        "FG_BOOTSTRAP_KEY_HASH",
        "FG_SIMULATOR_TOKEN",
        "FG_SECRET_KEY_FILE",
        "FG_TICKET_KEY_FILE",
        "FG_EGRESS_ALLOWED_ORIGINS",
    ):
        env.pop(key, None)
    env.update(
        {
            "FG_BIN_DIR": str(config.bin_root),
            "FG_DATA_DIR": str(data_dir),
            "FG_RUN_DIR": str(run_dir),
            "FG_HOST": config.host,
            "FG_PORT": str(port),
            "FG_WEB_ROOT": str(config.repo_root / "web" / "dist"),
            "FG_DISCOVERY_SIMULATOR_FALLBACK": "1",
            "FG_INGRESS_RATE_LIMIT_PER_MINUTE": "200",
            "FG_INGRESS_RATE_WINDOW_SECONDS": "60",
            "FG_INGRESS_TIME_WINDOW_SECONDS": "300",
        }
    )

    started = False
    client: httpx.Client | None = None
    try:
        _start_runtime(config, env, run_dir)
        started = True
        client = httpx.Client(base_url=base_url, timeout=30.0, follow_redirects=False)
        _wait_for_health(client, config.startup_timeout_seconds)
        csrf = _bootstrap_and_login(client, data_dir)
        csrf_headers = {"X-CSRF-Token": csrf}

        water_id = "bb-p2-water-01"
        pump_id = "bb-p2-pump-01"
        fire_id = "bb-p2-fire-01"
        water_secret, water_credential = _create_source(
            client, csrf_headers, source_id=water_id, source_type="water_level", display_name="Phase 2 水位"
        )
        pump_secret, pump_credential = _create_source(
            client, csrf_headers, source_id=pump_id, source_type="water_level", display_name="Phase 2 泵"
        )
        fire_secret, fire_credential = _create_source(
            client, csrf_headers, source_id=fire_id, source_type="fire_alarm", display_name="Phase 2 消防"
        )

        flood_rule = {
            "ruleId": "bb-p2-flood-rule",
            "version": 1,
            "siteId": "site-demo",
            "areaId": "area-east",
            "enabled": True,
            "windowSeconds": 600,
            "incidentType": "flooding_risk",
            "severity": "high",
            "dedupWindowSeconds": 3600,
            "all": [
                {
                    "sourceId": water_id,
                    "pointCode": "water_level",
                    "operator": "gte",
                    "threshold": 80,
                    "sustainSeconds": 2,
                    "windowSeconds": 600,
                    "qualityPolicy": "GOOD",
                },
                {
                    "sourceId": pump_id,
                    "pointCode": "pump_status",
                    "operator": "eq",
                    "value": "OFF",
                    "sustainSeconds": 0,
                    "windowSeconds": 600,
                },
            ],
        }
        event_rule = {
            "ruleId": "bb-p2-event-rule",
            "version": 1,
            "siteId": "site-demo",
            "areaId": "area-east",
            "enabled": True,
            "windowSeconds": 600,
            "incidentType": "fire_risk",
            "severity": "high",
            "dedupWindowSeconds": 3600,
            "all": [
                {
                    "sourceId": fire_id,
                    "eventType": "smoke_alarm",
                    "operator": "eq",
                    "value": "high",
                    "windowSeconds": 600,
                }
            ],
        }
        _json_object(
            client.post("/api/risk-rules", headers=csrf_headers, json=flood_rule),
            "create flooding rule",
            200,
        )
        _json_object(
            client.post("/api/risk-rules", headers=csrf_headers, json=event_rule),
            "create event rule",
            200,
        )

        invalid_unknown = dict(flood_rule)
        invalid_unknown["ruleId"] = "bb-p2-invalid-unknown"
        invalid_unknown["script"] = "alert(1)"
        unknown_response = client.post("/api/risk-rules", headers=csrf_headers, json=invalid_unknown)
        if unknown_response.status_code != 400:
            raise Phase2Error(f"unknown rule field returned {unknown_response.status_code}, expected 400")

        invalid_area = dict(flood_rule)
        invalid_area["ruleId"] = "bb-p2-invalid-area"
        invalid_area["areaId"] = "area-other"
        area_response = client.post("/api/risk-rules", headers=csrf_headers, json=invalid_area)
        if area_response.status_code != 422 or _error_code(area_response) != "VALIDATION_FAILED":
            raise Phase2Error("rule binding to a different Area was not rejected with 422 VALIDATION_FAILED")

        now_epoch = int(time.time())
        hour_offset = now_epoch % 3600
        if hour_offset >= 180:
            base_epoch = now_epoch - 130
        else:
            base_epoch = now_epoch - hour_offset - 600

        def water_message(message_id: str, value: float, observed_epoch: int, sequence: int) -> dict[str, Any]:
            return _envelope(
                water_id,
                "water_level",
                1,
                message_id,
                "telemetry",
                {"points": [{"code": "water_level", "value": value, "unit": "cm", "quality": "GOOD"}]},
                observed_at=_iso_from_epoch(observed_epoch),
                sequence=sequence,
            )

        def pump_message(message_id: str, observed_epoch: int, sequence: int) -> dict[str, Any]:
            return _envelope(
                pump_id,
                "water_level",
                1,
                message_id,
                "telemetry",
                {"points": [{"code": "pump_status", "value": "OFF", "quality": "GOOD"}]},
                observed_at=_iso_from_epoch(observed_epoch),
                sequence=sequence,
            )

        signatures: list[str] = []

        def send(body: Mapping[str, Any], label: str) -> dict[str, Any]:
            source_id = str(body["sourceId"])
            if source_id == water_id:
                credential_id, secret = water_credential, water_secret
            elif source_id == pump_id:
                credential_id, secret = pump_credential, pump_secret
            else:
                credential_id, secret = fire_credential, fire_secret
            response, headers = _send_ingress(client, source_id, credential_id, secret, body)
            signatures.append(headers["X-FG-Signature"])
            return _assert_processed(response, label)

        send(water_message("bb-p2-water-1", 85.0, base_epoch, 1), "water ingress 1")
        send(pump_message("bb-p2-pump-1", base_epoch + 5, 1), "pump ingress 1")
        send(water_message("bb-p2-water-2", 86.0, base_epoch + 15, 2), "water ingress 2")
        send(water_message("bb-p2-water-3", 87.0, base_epoch + 20, 3), "water ingress 3")

        raw_marker = "RAW-EVENT-PAYLOAD-" + secrets.token_hex(8)
        event_message = _envelope(
            fire_id,
            "fire_alarm",
            1,
            "bb-p2-event-1",
            "event",
            {
                "eventType": "smoke_alarm",
                "severity": "high",
                "sourceEventId": "bb-p2-source-event-1",
                "attributes": {"zoneCode": "Z1", "zoneName": raw_marker},
            },
            observed_at=_iso_from_epoch(base_epoch + 25),
            sequence=1,
        )
        send(event_message, "fire event ingress")

        flood_triggers = _triggers(client, "bb-p2-flood-rule")
        if len(flood_triggers) != 1:
            raise Phase2Error(f"flooding rule created {len(flood_triggers)} triggers instead of one")
        event_triggers = _triggers(client, "bb-p2-event-rule")
        if len(event_triggers) != 1:
            raise Phase2Error(f"event rule created {len(event_triggers)} triggers instead of one")

        cross_rule: dict[str, Any] = {
            "ruleId": "bb-p2-cross-rule",
            "version": 1,
            "siteId": "site-demo",
            "areaId": "area-east",
            "enabled": True,
            "windowSeconds": 600,
            "incidentType": "cross_source_risk",
            "severity": "high",
            "dedupWindowSeconds": 3600,
            "cross_source_window": {
                "operator": "cross_source_window",
                "windowSeconds": 30,
                "conditions": [
                    {
                        "sourceId": water_id,
                        "pointCode": "water_level",
                        "operator": "gte",
                        "threshold": 50,
                        "windowSeconds": 600,
                    },
                    {
                        "sourceId": pump_id,
                        "pointCode": "pump_status",
                        "operator": "eq",
                        "value": "OFF",
                        "windowSeconds": 600,
                    },
                ],
            },
        }
        _json_object(
            client.post("/api/risk-rules", headers=csrf_headers, json=cross_rule),
            "create cross-source rule",
            200,
        )
        same_source = copy.deepcopy(cross_rule)
        same_source["ruleId"] = "bb-p2-cross-same-source"
        same_source["cross_source_window"]["conditions"][1]["sourceId"] = water_id
        same_source_response = client.post("/api/risk-rules", headers=csrf_headers, json=same_source)
        if same_source_response.status_code != 422:
            raise Phase2Error("cross_source_window using one Source twice was not rejected with 422")

        cross_evaluation = _json_object(
            client.post(
                "/api/risk-rules/evaluate",
                headers=csrf_headers,
                json={"ruleId": "bb-p2-cross-rule", "evalTime": _iso_from_epoch(base_epoch + 20)},
            ),
            "evaluate cross-source rule",
            200,
        )
        evaluations = cross_evaluation.get("evaluations")
        if not isinstance(evaluations, list) or not evaluations:
            raise Phase2Error("risk evaluation did not return a result")
        cross_result = cast(dict[str, Any], evaluations[0])
        if cross_result.get("triggerCreated") is not True:
            raise Phase2Error("cross_source_window rule did not create a trigger inside the window")

        cross_triggers = _triggers(client, "bb-p2-cross-rule")
        if len(cross_triggers) != 1:
            raise Phase2Error(f"cross-source rule created {len(cross_triggers)} triggers instead of one")

        send(pump_message("bb-p2-pump-2", base_epoch + 100, 2), "pump ingress outside cross window")
        cross_state = _json_object(
            client.get("/api/risk-rules/bb-p2-cross-rule/state"), "cross rule state", 200
        ).get("state")
        if not isinstance(cross_state, dict) or cast(dict[str, Any], cross_state).get("active") is not False:
            raise Phase2Error("cross_source_window remained active outside the configured pairing window")

        summary = _json_object(
            client.get(
                "/api/telemetry/summary",
                params={
                    "siteId": "site-demo",
                    "sourceId": water_id,
                    "pointCode": "water_level",
                    "from": _iso_from_epoch(base_epoch - 10),
                    "to": _iso_from_epoch(base_epoch + 30),
                    "bucketSeconds": "20",
                    "expectedIntervalSeconds": "20",
                    "threshold": "80",
                },
            ),
            "telemetry summary",
            200,
        )
        summaries = summary.get("summaries")
        if not isinstance(summaries, list) or not summaries:
            raise Phase2Error("telemetry summary did not return a series")
        water_summary = cast(dict[str, Any], summaries[0])
        quality = water_summary.get("quality")
        if (
            water_summary.get("sampleCount") != 3
            or water_summary.get("latest") != 87.0
            or water_summary.get("coverage") != "COMPLETE"
            or not isinstance(water_summary.get("factId"), str)
            or not str(water_summary.get("factId")).startswith("telemetry:")
            or not isinstance(quality, dict)
            or cast(dict[str, Any], quality).get("GOOD") != 3
        ):
            raise Phase2Error(f"telemetry summary is incorrect: {water_summary}")

        latest_payload = _json_object(
            client.get(
                "/api/telemetry/samples",
                params={
                    "siteId": "site-demo",
                    "sourceIds": f"{water_id},{pump_id}",
                    "pointCodes": "water_level,pump_status",
                    "mode": "latest",
                },
            ),
            "latest telemetry samples",
            200,
        )
        latest_samples = latest_payload.get("samples")
        if not isinstance(latest_samples, list) or len(latest_samples) != 2:
            raise Phase2Error("latest telemetry query did not return one sample per point")

        bad_query = client.get("/api/telemetry/samples", params={"siteId": "site-demo", "sql": "select"})
        if bad_query.status_code != 400:
            raise Phase2Error("unknown telemetry query field was not rejected with 400")

        rule_list = _rules(client)
        if len(rule_list) != 3:
            raise Phase2Error(f"risk rule list returned {len(rule_list)} rules instead of three")
        state_payload = _json_object(
            client.get("/api/risk-rules/bb-p2-flood-rule/state"), "flood rule state", 200
        )
        flood_state = state_payload.get("state")
        if not isinstance(flood_state, dict):
            raise Phase2Error("flood rule state is missing")
        flood_state_object = cast(dict[str, Any], flood_state)
        if (
            flood_state_object.get("active") is not True
            or int(flood_state_object.get("evaluationCount", 0)) < 2
            or int(flood_state_object.get("dedupCount", 0)) < 1
        ):
            raise Phase2Error(
                "flood rule state does not report active evaluation and dedup telemetry: "
                f"{flood_state_object}"
            )

        update_conflict = client.put(
            "/api/risk-rules/bb-p2-event-rule", headers=csrf_headers, json={"version": 99}
        )
        if update_conflict.status_code != 422:
            raise Phase2Error("rule update with an invalid version was not rejected with 422")
        updated_rule = _json_object(
            client.put("/api/risk-rules/bb-p2-event-rule", headers=csrf_headers, json={"version": 2}),
            "update event rule",
            200,
        )
        if cast(dict[str, Any], updated_rule.get("rule", {})).get("version") != 2:
            raise Phase2Error("risk rule update did not advance the version")

        _stop_runtime(config, env)
        started = False
        _start_runtime(config, env, run_dir)
        started = True
        _wait_for_health(client, config.startup_timeout_seconds)
        if client.get("/api/me").status_code != 200:
            raise Phase2Error("root session did not survive runtime restart")

        recovered_state = _json_object(
            client.get("/api/risk-rules/bb-p2-flood-rule/state"), "recovered flood rule state", 200
        ).get("state")
        if not isinstance(recovered_state, dict):
            raise Phase2Error("recovered rule state is missing")
        recovered = cast(dict[str, Any], recovered_state)
        if (
            recovered.get("active") is not False
            or int(recovered.get("recoveryFailures", 0)) < 1
            or recovered.get("lastErrorCode") != "RESTART_RESET"
        ):
            raise Phase2Error(f"restart did not safely reset active rule state: {recovered}")

        send(water_message("bb-p2-water-4", 88.0, base_epoch + 120, 4), "post-restart water ingress 1")
        send(water_message("bb-p2-water-5", 89.0, base_epoch + 123, 5), "post-restart water ingress 2")
        if len(_triggers(client, "bb-p2-flood-rule")) != 1:
            raise Phase2Error("runtime restart allowed a duplicate trigger inside the dedup window")

        query_from = _iso_from_epoch(base_epoch - 10)
        query_to = _iso_from_epoch(base_epoch + 130)
        before_ids = _sample_ids(client, [water_id, pump_id], query_from, query_to)
        flood_trigger = _triggers(client, "bb-p2-flood-rule")[0]
        cross_trigger = _triggers(client, "bb-p2-cross-rule")[0]
        referenced_ids = {
            str(item)
            for trigger in (flood_trigger, cross_trigger)
            for item in cast(list[Any], trigger.get("sampleIds", []))
        }
        if len(before_ids) < 7 or len(referenced_ids) < 3:
            raise Phase2Error("telemetry retention fixtures are incomplete")

        cleanup_as_of = datetime.now(timezone.utc).replace(microsecond=0) + timedelta(days=2)
        cleanup_request = {
            "telemetryRetentionDays": 1,
            "ingressRetentionDays": 1,
            "asOf": cleanup_as_of.isoformat(timespec="seconds").replace("+00:00", "Z"),
        }
        dry_cleanup = _json_object(
            client.post(
                "/api/telemetry/retention/cleanup",
                headers=csrf_headers,
                json={**cleanup_request, "dryRun": True},
            ),
            "retention cleanup dry run",
            200,
        )
        if int(dry_cleanup.get("telemetryDeleted", 0)) < 1:
            raise Phase2Error("retention cleanup dry run did not identify expired samples")
        cleanup = _json_object(
            client.post("/api/telemetry/retention/cleanup", headers=csrf_headers, json=cleanup_request),
            "retention cleanup",
            200,
        )
        if int(cleanup.get("telemetryDeleted", 0)) < 1 or int(cleanup.get("retainedRiskTriggers", 0)) < 3:
            raise Phase2Error("retention cleanup did not report safe deletion and trigger retention")

        after_ids = _sample_ids(client, [water_id, pump_id], query_from, query_to)
        if len(after_ids) >= len(before_ids) or not referenced_ids.issubset(set(after_ids)):
            raise Phase2Error("retention cleanup deleted trigger-referenced telemetry or kept all expired samples")
        if len(_triggers(client, "bb-p2-flood-rule")) != 1 or len(_triggers(client, "bb-p2-cross-rule")) != 1:
            raise Phase2Error("retention cleanup removed risk trigger history")

        audit_response = client.get("/api/audit", params={"limit": "1000"})
        _json_object(audit_response, "audit query", 200)
        if raw_marker in audit_response.text:
            raise Phase2Error("raw event payload leaked through the audit query")
        source_list = client.get("/api/sources")
        _json_object(source_list, "source list", 200)
        for secret in (water_secret, pump_secret, fire_secret):
            if secret in audit_response.text or secret in source_list.text:
                raise Phase2Error("Source secret leaked through audit or source query")

        _scan_tree_for_needles(
            [data_dir, run_dir],
            [water_secret, pump_secret, fire_secret, *signatures],
            "Source secret or ingress signature",
        )
        _scan_tree_for_needles([run_dir], [raw_marker], "raw event payload")

        return {
            "processes": 8,
            "rules": len(rule_list),
            "triggers": 3,
            "telemetryDeleted": int(cleanup.get("telemetryDeleted", 0)),
            "telemetryRetained": len(after_ids),
            "restartRecovery": True,
            "dedupWindowPreserved": True,
            "secretLeaks": 0,
        }
    finally:
        if client is not None:
            client.close()
        if started:
            try:
                _stop_runtime(config, env)
            except Phase2Error:
                pass
        if config.keep_runtime:
            print(f"runtime preserved at {temp.name}")
        else:
            temp.cleanup()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo-root", type=Path, default=REPO_ROOT)
    parser.add_argument("--bin-root", type=Path, default=REPO_ROOT / "test" / "build" / "linux")
    parser.add_argument("--keep-runtime", action="store_true")
    args = parser.parse_args()
    config = Phase2Config(
        repo_root=args.repo_root.resolve(),
        bin_root=args.bin_root.resolve(),
        keep_runtime=args.keep_runtime,
    )
    try:
        summary = run_phase2_blackbox(config)
    except Phase2Error as exc:
        print(f"Phase 2 black-box failed: {exc}", file=sys.stderr)
        return 1
    print(json.dumps(summary, ensure_ascii=False, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
