#!/usr/bin/env python3
"""Phase 1 black-box validation for the eight-process FactoryGuard runtime."""

from __future__ import annotations

import argparse
import concurrent.futures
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
import threading
import time
from collections.abc import Mapping
from dataclasses import dataclass
from datetime import datetime, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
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


class Phase1Error(RuntimeError):
    """A failed Phase 1 acceptance assertion."""


@dataclass(frozen=True)
class Phase1Config:
    repo_root: Path = REPO_ROOT
    bin_root: Path = REPO_ROOT / "test" / "build" / "linux"
    host: str = "127.0.0.1"
    rate_limit_per_minute: int = 40
    startup_timeout_seconds: float = 45.0
    keep_runtime: bool = False


class MockProviderHandler(BaseHTTPRequestHandler):
    authorization_headers: list[str] = []
    paths: list[str] = []

    def do_POST(self) -> None:  # noqa: N802 - BaseHTTPRequestHandler API
        length = int(self.headers.get("Content-Length", "0"))
        _ = self.rfile.read(length)
        self.paths.append(self.path)
        self.authorization_headers.append(self.headers.get("Authorization", ""))
        payload = json.dumps({"choices": [{"message": {"content": "OK"}}]}).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    def log_message(self, format: str, *args: Any) -> None:  # noqa: A002
        _ = (format, args)


class MockProvider:
    def __init__(self) -> None:
        MockProviderHandler.authorization_headers = []
        MockProviderHandler.paths = []
        self.server = ThreadingHTTPServer(("127.0.0.1", 0), MockProviderHandler)
        self.port = int(self.server.server_address[1])
        self.thread = threading.Thread(target=self.server.serve_forever, name="fg-phase1-provider", daemon=True)

    def start(self) -> None:
        self.thread.start()

    def stop(self) -> None:
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=5.0)


def _free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


def _json_object(response: httpx.Response, label: str, expected_status: int | None = None) -> dict[str, Any]:
    if expected_status is not None and response.status_code != expected_status:
        raise Phase1Error(f"{label}: expected HTTP {expected_status}, got {response.status_code}: {response.text[:500]}")
    try:
        payload = response.json()
    except ValueError as exc:
        raise Phase1Error(f"{label}: response is not JSON") from exc
    if not isinstance(payload, dict):
        raise Phase1Error(f"{label}: response JSON is not an object")
    return cast(dict[str, Any], payload)


def _error_code(response: httpx.Response) -> str:
    body = response.json()
    if not isinstance(body, dict):
        return ""
    error = body.get("error")
    if not isinstance(error, dict):
        return ""
    code = error.get("code")
    return code if isinstance(code, str) else ""


def _now_utc() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def _unique(prefix: str) -> str:
    return f"{prefix}-{secrets.token_hex(8)}"


def _sign(secret: str, timestamp: str, nonce: str, source_id: str, credential_id: str, raw_body: bytes) -> str:
    material = b"\n".join(
        [timestamp.encode(), nonce.encode(), source_id.encode(), credential_id.encode(), raw_body]
    )
    return hmac.new(secret.encode("utf-8"), material, hashlib.sha256).hexdigest()


def _ingress_headers(
    source_id: str,
    credential_id: str,
    secret: str,
    raw_body: bytes,
    *,
    timestamp: str | None = None,
    nonce: str | None = None,
    signature_override: str | None = None,
) -> dict[str, str]:
    ts = timestamp if timestamp is not None else str(int(time.time()))
    nonce_value = nonce if nonce is not None else _unique("nonce")
    signature = (
        signature_override
        if signature_override is not None
        else _sign(secret, ts, nonce_value, source_id, credential_id, raw_body)
    )
    return {
        "Content-Type": "application/json",
        "X-FG-Source-Id": source_id,
        "X-FG-Credential-Id": credential_id,
        "X-FG-Timestamp": ts,
        "X-FG-Nonce": nonce_value,
        "X-FG-Signature": signature,
    }


def _encode_body(body: Mapping[str, Any] | bytes) -> bytes:
    if isinstance(body, bytes):
        return body
    return json.dumps(body, separators=(",", ":"), ensure_ascii=False).encode("utf-8")


def _envelope(
    source_id: str,
    source_type: str,
    source_type_version: int,
    message_id: str,
    message_kind: str,
    payload: Mapping[str, Any],
    *,
    site_id: str = "site-demo",
    area_id: str = "area-east",
    extensions: Mapping[str, Any] | None = None,
) -> dict[str, Any]:
    body: dict[str, Any] = {
        "schemaVersion": "factoryguard.ingress/v1",
        "messageId": message_id,
        "messageKind": message_kind,
        "sourceId": source_id,
        "sourceType": source_type,
        "sourceTypeVersion": source_type_version,
        "siteId": site_id,
        "areaId": area_id,
        "observedAt": _now_utc(),
        "sequence": 1,
        "payload": dict(payload),
    }
    if extensions is not None:
        body["extensions"] = dict(extensions)
    return body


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
                        raise Phase1Error("health modules is not a list")
                    names = {str(item.get("name")) for item in modules if isinstance(item, dict)}
                    if names != EXPECTED_MODULES:
                        raise Phase1Error(f"health module set is incomplete: {sorted(names)}")
                    return payload
                last_error = f"health status={payload.get('status')}"
        except (httpx.HTTPError, Phase1Error) as exc:
            last_error = str(exc)
        time.sleep(0.25)
    raise Phase1Error(f"runtime health did not become READY: {last_error}")


def _bootstrap_and_login(client: httpx.Client, data_dir: Path) -> str:
    bootstrap_key = (data_dir / ".bootstrap-key").read_text(encoding="utf-8").strip()
    if not re.fullmatch(r"[0-9a-fA-F]{32}", bootstrap_key):
        raise Phase1Error("bootstrap key file is missing or invalid")
    status = _json_object(client.get("/api/bootstrap/status"), "bootstrap status", 200)
    if status.get("initialized") is not False:
        raise Phase1Error("fresh runtime unexpectedly has a root user")
    password = secrets.token_urlsafe(24) + "Aa1!"
    _json_object(
        client.post(
            "/api/bootstrap/root",
            headers={"X-FactoryGuard-Setup": "1"},
            json={
                "username": "root",
                "displayName": "Phase 1 Root",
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
        raise Phase1Error("root login did not return a CSRF token")
    return csrf


def _custom_gas_manifest() -> dict[str, Any]:
    return {
        "sourceType": "gas_monitor",
        "version": 1,
        "displayName": "气体监测",
        "capabilities": ["telemetry", "heartbeat"],
        "points": [
            {
                "code": "gas_ppm",
                "displayName": "气体浓度",
                "dataType": "number",
                "unit": "ppm",
                "minimum": 0,
                "maximum": 1000,
            }
        ],
        "eventMappings": [],
        "defaultRules": [],
        "display": {"category": "safety", "order": 60},
        "extensions": {
            "siteTag": {"dataType": "string", "maxLength": 8},
        },
    }


def _create_source(
    client: httpx.Client,
    csrf_headers: Mapping[str, str],
    *,
    source_id: str,
    source_type: str,
    version: int,
    display_name: str,
    credential: Mapping[str, Any] | None = None,
) -> dict[str, Any]:
    body: dict[str, Any] = {
        "sourceId": source_id,
        "sourceType": source_type,
        "sourceTypeVersion": version,
        "siteId": "site-demo",
        "areaId": "area-east",
        "displayName": display_name,
    }
    if credential is not None:
        body["credential"] = dict(credential)
    response = client.post("/api/sources", headers=csrf_headers, json=body)
    result = _json_object(response, f"create source {source_id}", 200)
    if result.get("created") is not True:
        raise Phase1Error(f"create source {source_id} did not report created=true")
    return result


def _send_ingress(
    client: httpx.Client,
    path: str,
    source_id: str,
    credential_id: str,
    secret: str,
    body: Mapping[str, Any] | bytes,
    *,
    timestamp: str | None = None,
    nonce: str | None = None,
    signature_override: str | None = None,
) -> tuple[httpx.Response, bytes, dict[str, str]]:
    raw = _encode_body(body)
    headers = _ingress_headers(
        source_id,
        credential_id,
        secret,
        raw,
        timestamp=timestamp,
        nonce=nonce,
        signature_override=signature_override,
    )
    response = client.post(path, content=raw, headers=headers)
    return response, raw, headers


def _source_receipt_headers(source_id: str, credential_id: str, secret: str) -> dict[str, str]:
    return _ingress_headers(source_id, credential_id, secret, b"")


def _scan_tree_for_needles(roots: list[Path], needles: list[str]) -> None:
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
                    raise Phase1Error(f"secret material was persisted in runtime file {path.name}")


def _assert_secret_absent(response: httpx.Response, *secrets: str) -> None:
    text = response.text
    for secret in secrets:
        if secret and secret in text:
            raise Phase1Error("a Source/Provider secret leaked through a query response")


def run_phase1_blackbox(config: Phase1Config) -> dict[str, Any]:
    provider = MockProvider()
    provider.start()
    temp = tempfile.TemporaryDirectory(prefix="fg31-phase1-")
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
            "FG_WEB_ROOT": str(config.repo_root / "web"),
            "FG_DISCOVERY_SIMULATOR_FALLBACK": "1",
            "FG_EGRESS_ALLOWED_ORIGINS": f"http://127.0.0.1:{provider.port}",
            "FG_INGRESS_RATE_LIMIT_PER_MINUTE": str(config.rate_limit_per_minute),
            "FG_INGRESS_RATE_WINDOW_SECONDS": "60",
            "FG_INGRESS_TIME_WINDOW_SECONDS": "300",
        }
    )
    start_script = config.repo_root / "scripts" / "start_linux.sh"
    stop_script = config.repo_root / "scripts" / "stop_linux.sh"
    started = False
    client: httpx.Client | None = None
    try:
        start_result = subprocess.run(
            [str(start_script)],
            env=env,
            cwd=config.repo_root,
            capture_output=True,
            text=True,
            check=False,
        )
        if start_result.returncode != 0:
            logs = run_dir / "supervisor.out.log"
            detail = logs.read_text(encoding="utf-8", errors="replace") if logs.exists() else ""
            raise Phase1Error(
                f"runtime failed to start (exit {start_result.returncode}): "
                f"{start_result.stderr[-1000:]} {detail[-2000:]}"
            )
        started = True
        client = httpx.Client(base_url=base_url, timeout=30.0, follow_redirects=False)
        _wait_for_health(client, config.startup_timeout_seconds)
        csrf = _bootstrap_and_login(client, data_dir)
        csrf_headers = {"X-CSRF-Token": csrf}

        source_types = _json_object(client.get("/api/source-types"), "source types", 200)
        source_type_rows = cast(list[dict[str, Any]], source_types.get("sourceTypes", []))
        if not {"water_level", "fire_alarm", "camera", "manual_report"} <= {
            str(row.get("sourceType")) for row in source_type_rows
        }:
            raise Phase1Error("built-in SourceTypes are incomplete")
        _json_object(
            client.post("/api/source-types", headers=csrf_headers, json=_custom_gas_manifest()),
            "create custom SourceType",
            200,
        )

        water_id = "bb-water-01"
        water = _create_source(
            client,
            csrf_headers,
            source_id=water_id,
            source_type="water_level",
            version=1,
            display_name="Phase 1 水位计",
            credential={"allowedCidrs": ["127.0.0.1/32"]},
        )
        water_secret = str(water.get("secret", ""))
        water_credential = str(cast(dict[str, Any], water.get("credential", {})).get("credentialId", ""))
        if not water_secret or not water_credential:
            raise Phase1Error("water Source create did not return a one-time credential")
        if "secret" in cast(dict[str, Any], water.get("credential", {})):
            raise Phase1Error("credential summary unexpectedly included plaintext secret")

        gas = _create_source(
            client,
            csrf_headers,
            source_id="bb-gas-01",
            source_type="gas_monitor",
            version=1,
            display_name="Phase 1 气体监测",
        )
        gas_secret = str(gas.get("secret", ""))
        gas_credential = str(cast(dict[str, Any], gas.get("credential", {})).get("credentialId", ""))
        fire = _create_source(
            client,
            csrf_headers,
            source_id="bb-fire-01",
            source_type="fire_alarm",
            version=1,
            display_name="Phase 1 消防主机",
        )
        fire_secret = str(fire.get("secret", ""))
        fire_credential = str(cast(dict[str, Any], fire.get("credential", {})).get("credentialId", ""))

        manual = _create_source(
            client,
            csrf_headers,
            source_id="bb-manual-01",
            source_type="manual_report",
            version=1,
            display_name="Phase 1 人工上报",
        )
        if manual.get("secret"):
            raise Phase1Error("manual_report unexpectedly received an ingress secret")
        manual_credential = client.post(
            "/api/sources/bb-manual-01/credentials", headers=csrf_headers, json={}
        )
        if manual_credential.status_code != 422:
            raise Phase1Error(f"manual_report credential creation returned {manual_credential.status_code}")

        for path in (
            "/api/sources",
            "/api/sources/bb-water-01",
            "/api/sources/bb-water-01/health",
            "/api/sources/bb-water-01/credentials",
        ):
            _assert_secret_absent(client.get(path), water_secret)

        discovered = _json_object(
            client.post("/api/sources/discover", headers=csrf_headers, json={}),
            "discover Sources",
            200,
        )
        candidates = discovered.get("sources")
        if not isinstance(candidates, list) or not candidates or not any(
            isinstance(item, dict) and item.get("renameable") is True for item in candidates
        ):
            raise Phase1Error("Source discovery did not return renameable candidates")

        telemetry = _envelope(
            water_id,
            "water_level",
            1,
            "bb-msg-telemetry-1",
            "telemetry",
            {
                "points": [
                    {"code": "water_level", "value": 82.4, "unit": "cm", "quality": "GOOD"},
                    {"code": "pump_status", "value": "ON", "quality": "GOOD"},
                ]
            },
        )
        first, raw_telemetry, first_headers = _send_ingress(
            client, "/api/ingress/v1/messages", water_id, water_credential, water_secret, telemetry
        )
        first_body = _json_object(first, "first ingress message", 202)
        receipt_id = str(first_body.get("receiptId", ""))
        if not receipt_id or first_body.get("processingStatus") != "PROCESSED":
            raise Phase1Error("accepted ingress message did not return a processed receipt")
        last_signature = first_headers["X-FG-Signature"]

        receipt = _json_object(
            client.get(f"/api/ingress/v1/receipts/{receipt_id}"), "root receipt query", 200
        )
        if receipt.get("status") != "PROCESSED" or receipt.get("messageId") != "bb-msg-telemetry-1":
            raise Phase1Error("receipt query returned an unexpected status")
        _assert_secret_absent(client.get(f"/api/ingress/v1/receipts/{receipt_id}"), water_secret)

        source_receipt = httpx.get(
            f"{base_url}/api/ingress/v1/receipts/{receipt_id}",
            headers=_source_receipt_headers(water_id, water_credential, water_secret),
            timeout=10.0,
        )
        _json_object(source_receipt, "Source receipt query", 200)
        foreign_receipt = httpx.get(
            f"{base_url}/api/ingress/v1/receipts/{receipt_id}",
            headers=_source_receipt_headers("bb-fire-01", fire_credential, fire_secret),
            timeout=10.0,
        )
        if foreign_receipt.status_code != 404:
            raise Phase1Error(f"cross-Source receipt query returned {foreign_receipt.status_code}")

        duplicate, _, _ = _send_ingress(
            client, "/api/ingress/v1/messages", water_id, water_credential, water_secret, telemetry
        )
        duplicate_body = _json_object(duplicate, "legal retry", 200)
        if (
            duplicate_body.get("duplicate") is not True
            or duplicate_body.get("receiptId") != receipt_id
            or duplicate_body.get("processingStatus") != "PROCESSED"
        ):
            raise Phase1Error("legal retry did not return the original receipt")

        conflict_body = json.loads(raw_telemetry.decode("utf-8"))
        conflict_body["payload"]["points"][0]["value"] = 83.1
        conflict, _, _ = _send_ingress(
            client, "/api/ingress/v1/messages", water_id, water_credential, water_secret, conflict_body
        )
        if conflict.status_code != 409 or _error_code(conflict) != "CONFLICT":
            raise Phase1Error("messageId conflict was not reported as 409 CONFLICT")

        wrong_signature, _, _ = _send_ingress(
            client,
            "/api/ingress/v1/messages",
            water_id,
            water_credential,
            water_secret,
            _envelope(water_id, "water_level", 1, "bb-msg-bad-sig", "heartbeat", {"status": "ONLINE"}),
            signature_override="0" * 64,
        )
        if wrong_signature.status_code != 401:
            raise Phase1Error("wrong signature was not rejected with 401")

        expired, _, _ = _send_ingress(
            client,
            "/api/ingress/v1/messages",
            water_id,
            water_credential,
            water_secret,
            _envelope(water_id, "water_level", 1, "bb-msg-expired", "heartbeat", {"status": "ONLINE"}),
            timestamp=str(int(time.time()) - 1000),
        )
        if expired.status_code != 401:
            raise Phase1Error("expired timestamp was not rejected with 401")

        fixed_nonce = _unique("nonce")
        nonce_first, _, _ = _send_ingress(
            client,
            "/api/ingress/v1/messages",
            water_id,
            water_credential,
            water_secret,
            _envelope(water_id, "water_level", 1, "bb-msg-nonce-1", "heartbeat", {"status": "ONLINE"}),
            nonce=fixed_nonce,
        )
        _json_object(nonce_first, "nonce fixture message", 202)
        nonce_second, _, _ = _send_ingress(
            client,
            "/api/ingress/v1/messages",
            water_id,
            water_credential,
            water_secret,
            _envelope(water_id, "water_level", 1, "bb-msg-nonce-2", "heartbeat", {"status": "ONLINE"}),
            nonce=fixed_nonce,
        )
        if nonce_second.status_code != 401:
            raise Phase1Error("replayed nonce was not rejected with 401")

        fire_event = _envelope(
            "bb-fire-01",
            "fire_alarm",
            1,
            "bb-msg-event-1",
            "event",
            {
                "eventType": "smoke_alarm",
                "severity": "critical",
                "sourceEventId": "bb-evt-1",
                "attributes": {"zoneCode": "A-03"},
            },
        )
        event_response, _, _ = _send_ingress(
            client, "/api/ingress/v1/messages", "bb-fire-01", fire_credential, fire_secret, fire_event
        )
        _json_object(event_response, "valid event ingress", 202)
        fire_status = _envelope(
            "bb-fire-01", "fire_alarm", 1, "bb-msg-status-1", "status", {"status": "DEGRADED"}
        )
        status_response, _, _ = _send_ingress(
            client, "/api/ingress/v1/messages", "bb-fire-01", fire_credential, fire_secret, fire_status
        )
        _json_object(status_response, "valid status ingress", 202)

        for message_id, payload, expected_status, label in (
            (
                "bb-msg-unknown-point",
                {"points": [{"code": "missing_point", "value": 1}]},
                422,
                "undeclared Point",
            ),
            (
                "bb-msg-wrong-unit",
                {"points": [{"code": "water_level", "value": 10, "unit": "mm"}]},
                422,
                "wrong unit",
            ),
            (
                "bb-msg-out-of-range",
                {"points": [{"code": "water_level", "value": 999, "unit": "cm"}]},
                422,
                "out-of-range value",
            ),
        ):
            bad_message = _envelope(water_id, "water_level", 1, message_id, "telemetry", payload)
            bad_response, _, _ = _send_ingress(
                client, "/api/ingress/v1/messages", water_id, water_credential, water_secret, bad_message
            )
            if bad_response.status_code != expected_status:
                raise Phase1Error(f"{label} returned {bad_response.status_code}")

        unknown_field = _envelope(
            water_id, "water_level", 1, "bb-msg-unknown-field", "heartbeat", {"status": "ONLINE"}
        )
        unknown_field["actions"] = ["close_incident"]
        unknown_field_response, _, _ = _send_ingress(
            client, "/api/ingress/v1/messages", water_id, water_credential, water_secret, unknown_field
        )
        if unknown_field_response.status_code != 400:
            raise Phase1Error("unknown top-level ingress field was not rejected with 400")

        cross_site = _envelope(
            water_id,
            "water_level",
            1,
            "bb-msg-cross-site",
            "heartbeat",
            {"status": "ONLINE"},
            site_id="site-other",
            area_id="area-other",
        )
        cross_site_response, _, _ = _send_ingress(
            client, "/api/ingress/v1/messages", water_id, water_credential, water_secret, cross_site
        )
        if cross_site_response.status_code != 403:
            raise Phase1Error("cross-Site ingress was not rejected with 403")

        overlong_extension = _envelope(
            "bb-gas-01",
            "gas_monitor",
            1,
            "bb-msg-long-extension",
            "telemetry",
            {"points": [{"code": "gas_ppm", "value": 10, "unit": "ppm"}]},
            extensions={"siteTag": "123456789"},
        )
        extension_response, _, _ = _send_ingress(
            client, "/api/ingress/v1/messages", "bb-gas-01", gas_credential, gas_secret, overlong_extension
        )
        if extension_response.status_code != 422:
            raise Phase1Error("overlong extension value was not rejected with 422")

        batch_payload = {
            "schemaVersion": "factoryguard.ingress/batch-v1",
            "messages": [
                _envelope(
                    water_id, "water_level", 1, "bb-msg-batch-ok", "heartbeat", {"status": "ONLINE"}
                ),
                _envelope(
                    water_id,
                    "water_level",
                    1,
                    "bb-msg-batch-bad",
                    "telemetry",
                    {"points": [{"code": "water_level", "value": 10, "unit": "mm"}]},
                ),
            ],
        }
        batch, _, _ = _send_ingress(
            client, "/api/ingress/v1/batches", water_id, water_credential, water_secret, batch_payload
        )
        batch_body = _json_object(batch, "batch partial success", 200)
        results = batch_body.get("results")
        if not isinstance(results, list) or len(results) != 2:
            raise Phase1Error("batch response did not contain two results")
        if (
            cast(dict[str, Any], results[0]).get("status") != "ACCEPTED"
            or cast(dict[str, Any], results[0]).get("processingStatus") != "PROCESSED"
            or cast(dict[str, Any], results[1]).get("status") != "REJECTED"
            or cast(dict[str, Any], results[1]).get("errorCode") != "VALIDATION_FAILED"
        ):
            raise Phase1Error("batch partial success result is incorrect")

        empty_batch = {"schemaVersion": "factoryguard.ingress/batch-v1", "messages": []}
        invalid_batch, _, _ = _send_ingress(
            client, "/api/ingress/v1/batches", water_id, water_credential, water_secret, empty_batch
        )
        if invalid_batch.status_code != 400:
            raise Phase1Error("empty batch was not rejected with 400")

        unsupported = httpx.post(
            f"{base_url}/api/ingress/v1/messages",
            content=raw_telemetry,
            headers={"Content-Type": "text/plain"},
            timeout=10.0,
        )
        if unsupported.status_code != 415:
            raise Phase1Error("unsupported ingress Content-Type was not rejected with 415")

        deep_json = b'{"x":' + b"[" * 20 + b"0" + b"]" * 20 + b"}"
        too_deep, _, _ = _send_ingress(
            client, "/api/ingress/v1/messages", water_id, water_credential, water_secret, deep_json
        )
        if too_deep.status_code != 400:
            raise Phase1Error("overly deep ingress JSON was not rejected with 400")

        baseline = _json_object(
            client.get(f"/api/sources/{water_id}/health"), "baseline source health", 200
        )
        baseline_health = cast(dict[str, Any], baseline.get("health", {}))
        baseline_accepted = int(baseline_health.get("acceptedMessages", 0))
        baseline_duplicates = int(baseline_health.get("duplicateMessages", 0))

        concurrent_envelope = _envelope(
            water_id, "water_level", 1, "bb-msg-concurrent", "heartbeat", {"status": "ONLINE"}
        )
        concurrent_raw = _encode_body(concurrent_envelope)

        def concurrent_call() -> tuple[int, dict[str, Any]]:
            with httpx.Client(base_url=base_url, timeout=30.0, follow_redirects=False) as worker:
                response, _, _ = _send_ingress(
                    worker,
                    "/api/ingress/v1/messages",
                    water_id,
                    water_credential,
                    water_secret,
                    concurrent_raw,
                )
                return response.status_code, _json_object(response, "concurrent ingress")

        with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
            concurrent_results = list(pool.map(lambda _: concurrent_call(), range(8)))
        statuses = [status for status, _ in concurrent_results]
        if statuses.count(202) != 1 or statuses.count(200) != 7:
            raise Phase1Error(f"concurrent same-messageId statuses were not 1x202 + 7x200: {statuses}")
        receipt_ids = {str(body.get("receiptId")) for _, body in concurrent_results}
        if len(receipt_ids) != 1:
            raise Phase1Error("concurrent same-messageId requests returned multiple receipts")
        after = _json_object(client.get(f"/api/sources/{water_id}/health"), "post-concurrency health", 200)
        after_health = cast(dict[str, Any], after.get("health", {}))
        if int(after_health.get("acceptedMessages", 0)) - baseline_accepted != 1:
            raise Phase1Error("concurrent same-messageId inserted more than one accepted message")
        if int(after_health.get("duplicateMessages", 0)) - baseline_duplicates != 7:
            raise Phase1Error("concurrent same-messageId did not record seven duplicates")

        rotate = _create_source(
            client,
            csrf_headers,
            source_id="bb-rotate-01",
            source_type="water_level",
            version=1,
            display_name="Phase 1 轮换测试",
        )
        old_secret = str(rotate.get("secret", ""))
        old_credential = str(cast(dict[str, Any], rotate.get("credential", {})).get("credentialId", ""))
        rotated = _json_object(
            client.post("/api/sources/bb-rotate-01/rotate-credential", headers=csrf_headers, json={}),
            "rotate credential",
            200,
        )
        new_secret = str(rotated.get("secret", ""))
        new_credential = str(cast(dict[str, Any], rotated.get("credential", {})).get("credentialId", ""))
        if not new_secret or not new_credential:
            raise Phase1Error("credential rotation did not return a one-time secret")
        old_attempt, _, _ = _send_ingress(
            client,
            "/api/ingress/v1/messages",
            "bb-rotate-01",
            old_credential,
            old_secret,
            _envelope("bb-rotate-01", "water_level", 1, "bb-msg-old-cred", "heartbeat", {"status": "ONLINE"}),
        )
        if old_attempt.status_code != 401:
            raise Phase1Error("rotated old credential still authenticated")
        new_attempt, _, _ = _send_ingress(
            client,
            "/api/ingress/v1/messages",
            "bb-rotate-01",
            new_credential,
            new_secret,
            _envelope("bb-rotate-01", "water_level", 1, "bb-msg-new-cred", "heartbeat", {"status": "ONLINE"}),
        )
        _json_object(new_attempt, "new rotated credential", 202)

        disabled = _create_source(
            client,
            csrf_headers,
            source_id="bb-disable-01",
            source_type="water_level",
            version=1,
            display_name="Phase 1 停用测试",
        )
        disable_secret = str(disabled.get("secret", ""))
        disable_credential = str(
            cast(dict[str, Any], disabled.get("credential", {})).get("credentialId", "")
        )
        _json_object(
            client.post("/api/sources/bb-disable-01/disable", headers=csrf_headers, json={}),
            "disable source",
            200,
        )
        disabled_attempt, _, _ = _send_ingress(
            client,
            "/api/ingress/v1/messages",
            "bb-disable-01",
            disable_credential,
            disable_secret,
            _envelope("bb-disable-01", "water_level", 1, "bb-msg-disabled", "heartbeat", {"status": "ONLINE"}),
        )
        if disabled_attempt.status_code != 401:
            raise Phase1Error("disabled Source still accepted ingress")

        rate_source = _create_source(
            client,
            csrf_headers,
            source_id="bb-rate-01",
            source_type="water_level",
            version=1,
            display_name="Phase 1 限流测试",
        )
        rate_secret = str(rate_source.get("secret", ""))
        rate_credential = str(
            cast(dict[str, Any], rate_source.get("credential", {})).get("credentialId", "")
        )
        rate_statuses: list[int] = []
        for index in range(config.rate_limit_per_minute + 5):
            response, _, _ = _send_ingress(
                client,
                "/api/ingress/v1/messages",
                "bb-rate-01",
                rate_credential,
                rate_secret,
                _envelope(
                    "bb-rate-01",
                    "water_level",
                    1,
                    f"bb-msg-rate-{index}",
                    "heartbeat",
                    {"status": "ONLINE"},
                ),
            )
            rate_statuses.append(response.status_code)
        if rate_statuses.count(429) < 1 or rate_statuses.count(202) != config.rate_limit_per_minute:
            raise Phase1Error(f"per-Source rate limit did not return 429 after threshold: {rate_statuses}")

        provider_secret = "provider-lease-secret-for-phase1-test"
        provider_save = _json_object(
            client.put(
                "/api/agent/provider",
                headers=csrf_headers,
                json={
                    "providerMode": "chat_completions",
                    "baseUrl": f"http://127.0.0.1:{provider.port}/v1",
                    "model": "mock-chat-model",
                    "apiKey": provider_secret,
                    "timeoutSeconds": 5,
                    "maxOutputTokens": 32,
                    "enabled": True,
                },
            ),
            "save provider config",
            200,
        )
        if provider_save.get("hasApiKey") is not True:
            raise Phase1Error("provider config did not persist the API key")
        provider_get = client.get("/api/agent/provider")
        _json_object(provider_get, "provider config query", 200)
        _assert_secret_absent(provider_get, provider_secret)
        provider_test = _json_object(
            client.post("/api/agent/provider/test", headers=csrf_headers, json={}),
            "provider secret lease test",
            200,
        )
        if provider_test.get("ok") is not True:
            raise Phase1Error("provider test through fg-egress did not succeed")
        if MockProviderHandler.authorization_headers != [f"Bearer {provider_secret}"]:
            raise Phase1Error("fg-egress did not receive the leased provider secret for the outbound request")

        report_headers = dict(csrf_headers)
        report_headers["Idempotency-Key"] = "phase1-report-run-0001"
        report_run = _json_object(
            client.post(
                "/api/agent/reports/run",
                headers=report_headers,
                json={"reportType": "situation", "siteId": "site-demo"},
            ),
            "standalone fg-agent report run",
            200,
        )
        if not report_run.get("reportId") or not isinstance(report_run.get("report"), dict):
            raise Phase1Error("standalone fg-agent did not return a persisted situation report")

        audit_response = client.get("/api/audit?limit=1000")
        _json_object(audit_response, "audit query", 200)
        for secret in (water_secret, provider_secret):
            if secret in audit_response.text:
                raise Phase1Error("secret leaked through audit query")
        if last_signature in audit_response.text:
            raise Phase1Error("ingress signature leaked through audit query")

        _scan_tree_for_needles([data_dir, run_dir], [water_secret, provider_secret, last_signature])
        return {
            "processes": 8,
            "sourceTypes": len(source_type_rows),
            "candidateCount": int(discovered.get("candidateCount", 0)),
            "concurrentDuplicates": 7,
            "rateLimited": rate_statuses.count(429),
            "providerLease": True,
        }
    finally:
        if client is not None:
            client.close()
        if started:
            subprocess.run(
                [str(stop_script)],
                env=env,
                cwd=config.repo_root,
                capture_output=True,
                text=True,
                check=False,
            )
        provider.stop()
        if config.keep_runtime:
            print(f"runtime preserved at {temp.name}")
        else:
            temp.cleanup()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo-root", type=Path, default=REPO_ROOT)
    parser.add_argument("--bin-root", type=Path, default=REPO_ROOT / "test" / "build" / "linux")
    parser.add_argument("--rate-limit", type=int, default=40)
    parser.add_argument("--keep-runtime", action="store_true")
    args = parser.parse_args()
    config = Phase1Config(
        repo_root=args.repo_root.resolve(),
        bin_root=args.bin_root.resolve(),
        rate_limit_per_minute=args.rate_limit,
        keep_runtime=args.keep_runtime,
    )
    try:
        summary = run_phase1_blackbox(config)
    except Phase1Error as exc:
        print(f"Phase 1 black-box failed: {exc}", file=sys.stderr)
        return 1
    print(json.dumps(summary, ensure_ascii=False, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
