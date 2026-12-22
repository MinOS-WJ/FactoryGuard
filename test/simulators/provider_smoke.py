#!/usr/bin/env python3
"""Verify a configured external LLM provider against a fresh C++ runtime."""

from __future__ import annotations

import argparse
import json
import os
import re
import secrets
import sqlite3
import stat
import sys
import time
from pathlib import Path
from typing import Any, cast

import httpx

DEFAULT_BASE_URL = "http://127.0.0.1:19996"
DEFAULT_PROVIDER_URL = "https://api.deepseek.com/v1"
DEFAULT_MODEL = "deepseek-flash"
SECRET_ENV = "FG_LLM_API_KEY"


class ProviderSmokeError(RuntimeError):
    """A sanitized provider smoke-test failure."""


def _json_object(response: httpx.Response, label: str) -> dict[str, Any]:
    try:
        payload = response.json()
    except ValueError as exc:
        raise ProviderSmokeError(f"{label}: response is not JSON") from exc
    if not isinstance(payload, dict):
        raise ProviderSmokeError(f"{label}: response is not a JSON object")
    return cast(dict[str, Any], payload)


def _require_status(response: httpx.Response, expected: int, label: str) -> dict[str, Any]:
    if response.status_code != expected:
        code = "unknown"
        try:
            body = response.json()
            if isinstance(body, dict):
                error = body.get("error")
                if isinstance(error, dict) and isinstance(error.get("code"), str):
                    code = error["code"]
        except ValueError:
            pass
        raise ProviderSmokeError(f"{label}: HTTP {response.status_code}, code={code}")
    return _json_object(response, label)


def _require_error(response: httpx.Response, expected_status: int, expected_code: str, label: str) -> dict[str, Any]:
    body = _require_status(response, expected_status, label)
    error = body.get("error")
    if not isinstance(error, dict) or error.get("code") != expected_code:
        raise ProviderSmokeError(f"{label}: expected sanitized error code {expected_code}")
    return body


def _wait_ready(client: httpx.Client, timeout: float) -> None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            response = client.get("/health")
            if response.status_code == 200:
                body = _json_object(response, "health")
                if body.get("status") == "READY":
                    return
        except httpx.HTTPError:
            pass
        time.sleep(0.5)
    raise ProviderSmokeError("runtime did not become READY")


def _bootstrap_and_login(client: httpx.Client, data_dir: Path) -> tuple[str, dict[str, str]]:
    key_path = data_dir / ".bootstrap-key"
    if not key_path.is_file():
        raise ProviderSmokeError("fresh runtime bootstrap key is missing")
    bootstrap_key = key_path.read_text(encoding="utf-8").strip()
    if re.fullmatch(r"[0-9a-fA-F]{32}", bootstrap_key) is None:
        raise ProviderSmokeError("fresh runtime bootstrap key has an invalid format")

    status = _require_status(client.get("/api/bootstrap/status"), 200, "bootstrap status")
    if status.get("initialized") is not False:
        raise ProviderSmokeError("provider smoke requires a fresh, uninitialized runtime")

    password = secrets.token_urlsafe(24) + "Aa1!"
    _require_status(
        client.post(
            "/api/bootstrap/root",
            headers={"X-FactoryGuard-Setup": "1"},
            json={
                "username": "root",
                "displayName": "FactoryGuard Provider Smoke",
                "password": password,
                "bootstrapKey": bootstrap_key,
            },
        ),
        200,
        "bootstrap root",
    )
    login = _require_status(
        client.post("/api/auth/login", json={"username": "root", "password": password}),
        200,
        "root login",
    )
    csrf_token = login.get("csrfToken")
    if not isinstance(csrf_token, str) or not csrf_token:
        raise ProviderSmokeError("root login did not return a CSRF token")
    return csrf_token, {"X-CSRF-Token": csrf_token}


def _assert_no_secret(body: bytes, secret: bytes, label: str) -> None:
    if secret in body:
        raise ProviderSmokeError(f"{label} contains the provider API key")


def _scan_runtime_files(paths: list[Path], secret: bytes) -> int:
    scanned = 0
    for root in paths:
        if not root.exists():
            continue
        for path in root.rglob("*"):
            if not path.is_file() or path.stat().st_size > 64 * 1024 * 1024:
                continue
            if secret in path.read_bytes():
                raise ProviderSmokeError(f"provider API key leaked into runtime file {path.name}")
            scanned += 1
    return scanned


def _assert_provider_secret_at_rest(data_dir: Path, secret: bytes) -> int:
    db_path = data_dir / "factoryguard.db"
    key_path = data_dir / ".factoryguard.key"
    if not db_path.is_file():
        raise ProviderSmokeError("provider database is missing")
    if not key_path.is_file():
        raise ProviderSmokeError("provider master key is missing")

    key_status = key_path.stat()
    if not stat.S_ISREG(key_status.st_mode):
        raise ProviderSmokeError("provider master key is not a regular file")
    if stat.S_IMODE(key_status.st_mode) != 0o600:
        raise ProviderSmokeError("provider master key does not have mode 0600")
    if key_status.st_size != 32:
        raise ProviderSmokeError("provider master key does not contain exactly 32 bytes")

    try:
        connection = sqlite3.connect(f"file:{db_path}?mode=ro", uri=True)
        try:
            row = connection.execute(
                "SELECT secret_cipher FROM provider_config WHERE id='provider-default'"
            ).fetchone()
        finally:
            connection.close()
    except sqlite3.Error as exc:
        raise ProviderSmokeError("provider database cannot be inspected") from exc
    if row is None or not isinstance(row[0], (bytes, bytearray, memoryview)):
        raise ProviderSmokeError("provider secret ciphertext is missing")
    ciphertext = bytes(row[0])
    if not ciphertext.startswith(b"FGA1"):
        raise ProviderSmokeError("provider secret is not stored in an FGA1 envelope")
    if secret in ciphertext:
        raise ProviderSmokeError("provider secret ciphertext contains the plaintext key")
    if secret in db_path.read_bytes():
        raise ProviderSmokeError("provider database file contains the plaintext API key")
    return 5


def _parse_args(argv: list[str] | None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description=(
            "Run a sanitized DeepSeek/OpenAI-compatible Provider smoke test against "
            "a fresh eight-process FactoryGuard runtime."
        )
    )
    parser.add_argument("--base-url", default=DEFAULT_BASE_URL)
    parser.add_argument("--data-dir", type=Path, required=True)
    parser.add_argument("--run-dir", type=Path, required=True)
    parser.add_argument("--provider-url", default=DEFAULT_PROVIDER_URL)
    parser.add_argument("--model", default=DEFAULT_MODEL)
    parser.add_argument(
        "--provider-mode",
        choices=("chat_completions", "responses"),
        default="chat_completions",
        help="OpenAI-compatible request/response schema to exercise",
    )
    parser.add_argument("--secret-env", default=SECRET_ENV)
    parser.add_argument("--startup-timeout", type=float, default=30.0)
    parser.add_argument(
        "--exercise-failure",
        action="store_true",
        help="prove upstream rejection, rules fallback and recovery after restoring the key",
    )
    parser.add_argument("--json", action="store_true")
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = _parse_args(argv)
    secret = os.environ.get(str(args.secret_env), "")
    if not secret:
        raise ProviderSmokeError(f"set {args.secret_env} in the process environment")
    secret_bytes = secret.encode("utf-8")
    responses: list[bytes] = []

    with httpx.Client(base_url=str(args.base_url), timeout=150.0, follow_redirects=False) as client:
        _wait_ready(client, float(args.startup_timeout))
        csrf_token, csrf_headers = _bootstrap_and_login(client, cast(Path, args.data_dir))
        headers = {"Content-Type": "application/json", **csrf_headers}
        session_headers = {"X-CSRF-Token": csrf_token}
        provider_config = {
            "providerMode": str(args.provider_mode),
            "baseUrl": str(args.provider_url),
            "model": str(args.model),
            "apiKey": secret,
            "timeoutSeconds": 120,
            "maxOutputTokens": 4096,
            "enabled": True,
        }

        saved = client.put(
            "/api/agent/provider",
            headers=headers,
            json=provider_config,
        )
        responses.append(saved.content)
        saved_body = _require_status(saved, 200, "save provider")
        if saved_body.get("saved") is not True or saved_body.get("hasApiKey") is not True:
            raise ProviderSmokeError("provider save did not report persisted API key state")

        configured = client.get("/api/agent/provider", headers=session_headers)
        responses.append(configured.content)
        configured_body = _require_status(configured, 200, "read provider")
        if configured_body.get("enabled") is not True or configured_body.get("hasApiKey") is not True:
            raise ProviderSmokeError("provider read-back is not configured and enabled")

        probe = client.post("/api/agent/provider/test", headers=headers, json={})
        responses.append(probe.content)
        probe_body = _require_status(probe, 200, "provider connectivity test")
        if probe_body.get("ok") is not True:
            raise ProviderSmokeError("provider connectivity test did not report ok=true")

        report_key = f"provider-smoke:{secrets.token_hex(12)}"
        report_headers = {**headers, "Idempotency-Key": report_key}
        report = client.post(
            "/api/agent/reports/run",
            headers=report_headers,
            json={"reportType": "situation", "siteId": "site-demo"},
        )
        responses.append(report.content)
        report_body = _require_status(report, 200, "provider report run")
        report_id = report_body.get("reportId")
        mode = report_body.get("mode")
        payload = report_body.get("report")
        if not isinstance(report_id, str) or not report_id:
            raise ProviderSmokeError("provider report run did not return reportId")
        if mode != "llm":
            raise ProviderSmokeError(f"provider report run used mode={mode!r}, expected 'llm'")
        if not isinstance(payload, dict) or payload.get("generatedBy") != "llm":
            raise ProviderSmokeError("provider report was not generated by the LLM renderer")
        run_id = report_body.get("runId")
        if payload.get("id") != report_id or payload.get("runId") != run_id:
            raise ProviderSmokeError("initial provider report has inconsistent identity")
        if payload.get("siteId") != "site-demo" or payload.get("reportType") != "situation":
            raise ProviderSmokeError("initial provider report has inconsistent scope")
        if payload.get("status") != "PUBLISHED" or not isinstance(payload.get("coverage"), dict):
            raise ProviderSmokeError("initial provider report is missing persisted fields")
        if report_body.get("replayed") is not False:
            raise ProviderSmokeError("initial provider report was marked as replayed")

        replay = client.post(
            "/api/agent/reports/run",
            headers=report_headers,
            json={"reportType": "situation", "siteId": "site-demo"},
        )
        responses.append(replay.content)
        replay_body = _require_status(replay, 200, "provider report replay")
        if replay_body.get("replayed") is not True:
            raise ProviderSmokeError("provider report replay was not marked as replayed")
        if replay_body.get("runId") != report_body.get("runId"):
            raise ProviderSmokeError("provider report replay changed runId")
        if replay_body.get("reportId") != report_id or replay_body.get("mode") != "llm":
            raise ProviderSmokeError("provider report replay changed report identity or mode")
        if replay_body.get("report") != payload:
            raise ProviderSmokeError("provider report replay changed the persisted report view")

        persisted = client.get(f"/api/agent/reports/{report_id}", headers=session_headers)
        responses.append(persisted.content)
        _require_status(persisted, 200, "persisted provider report")

        natural_chat = client.post(
            "/api/agent/chat",
            headers=csrf_headers,
            json={"siteId": "site-demo", "question": "请说明当前安全态势发生了什么，以及需要人工核对什么。"},
        )
        responses.append(natural_chat.content)
        natural_chat_body = _require_status(natural_chat, 200, "natural LLM chat")
        if (
            natural_chat_body.get("schemaVersion") != "agent-dialogue/v2"
            or "intent" in natural_chat_body
            or natural_chat_body.get("generatedBy") != "llm"
            or not isinstance(natural_chat_body.get("answer"), str)
            or not natural_chat_body.get("answer", "").strip()
            or not isinstance(natural_chat_body.get("citations"), list)
            or not natural_chat_body.get("citations")
        ):
            raise ProviderSmokeError("natural chat did not return a grounded LLM dialogue")

        failure_path = False
        chat_during_failure = False
        recovery_path = False
        if bool(args.exercise_failure):
            invalid_secret = f"{secret}-invalid"
            invalid_config = {**provider_config, "apiKey": invalid_secret}
            invalid_saved = client.put("/api/agent/provider", headers=headers, json=invalid_config)
            responses.append(invalid_saved.content)
            _require_status(invalid_saved, 200, "save invalid provider credential")

            rejected_probe = client.post("/api/agent/provider/test", headers=headers, json={})
            responses.append(rejected_probe.content)
            _require_error(rejected_probe, 502, "UPSTREAM_REJECTED", "invalid provider probe")

            fallback_key = f"provider-fallback:{secrets.token_hex(12)}"
            fallback = client.post(
                "/api/agent/reports/run",
                headers={**headers, "Idempotency-Key": fallback_key},
                json={"reportType": "situation", "siteId": "site-demo"},
            )
            responses.append(fallback.content)
            fallback_body = _require_status(fallback, 200, "provider failure fallback")
            fallback_report = fallback_body.get("report")
            if (
                fallback_body.get("mode") != "rules"
                or not isinstance(fallback_report, dict)
                or fallback_report.get("generatedBy") != "rules"
            ):
                raise ProviderSmokeError("provider failure did not produce a rules fallback")
            degradation = fallback_body.get("degradation")
            if (
                not isinstance(degradation, dict)
                or degradation.get("code") != "UPSTREAM_REJECTED"
                or not isinstance(degradation.get("message"), str)
                or not degradation["message"]
            ):
                raise ProviderSmokeError("provider fallback did not expose a sanitized degradation reason")

            chat = client.post(
                "/api/agent/chat",
                headers=csrf_headers,
                json={"siteId": "site-demo", "question": "当前总体态势如何？"},
            )
            responses.append(chat.content)
            chat_body = _require_status(chat, 200, "natural chat during provider failure")
            chat_degradation = chat_body.get("degradation")
            if (
                chat_body.get("schemaVersion") != "agent-dialogue/v2"
                or "intent" in chat_body
                or chat_body.get("generatedBy") != "rules"
                or not isinstance(chat_body.get("coverage"), dict)
                or not isinstance(chat_body.get("answer"), str)
                or not chat_body.get("answer", "").strip()
                or not isinstance(chat_body.get("citations"), list)
                or not isinstance(chat_degradation, dict)
                or chat_degradation.get("code") != "UPSTREAM_REJECTED"
            ):
                raise ProviderSmokeError(
                    "natural chat did not degrade to a grounded rules summary"
                )
            chat_during_failure = True
            failure_path = True

            restored = client.put("/api/agent/provider", headers=headers, json=provider_config)
            responses.append(restored.content)
            _require_status(restored, 200, "restore provider credential")

            recovered_probe = client.post("/api/agent/provider/test", headers=headers, json={})
            responses.append(recovered_probe.content)
            recovered_probe_body = _require_status(recovered_probe, 200, "provider recovery probe")
            if recovered_probe_body.get("ok") is not True:
                raise ProviderSmokeError("provider did not recover after restoring the key")

            recovered_key = f"provider-recovered:{secrets.token_hex(12)}"
            recovered = client.post(
                "/api/agent/reports/run",
                headers={**headers, "Idempotency-Key": recovered_key},
                json={"reportType": "situation", "siteId": "site-demo"},
            )
            responses.append(recovered.content)
            recovered_body = _require_status(recovered, 200, "provider recovery report")
            recovered_report = recovered_body.get("report")
            if (
                recovered_body.get("mode") != "llm"
                or not isinstance(recovered_report, dict)
                or recovered_report.get("generatedBy") != "llm"
            ):
                raise ProviderSmokeError("provider recovery did not return to the LLM path")
            recovery_path = True

    for index, body in enumerate(responses):
        _assert_no_secret(body, secret_bytes, f"HTTP response {index + 1}")
    at_rest_checks = _assert_provider_secret_at_rest(cast(Path, args.data_dir), secret_bytes)
    scanned = _scan_runtime_files([cast(Path, args.data_dir), cast(Path, args.run_dir)], secret_bytes)

    summary = {
        "providerMode": str(args.provider_mode),
        "model": str(args.model),
        "connectivity": "ok",
        "reportMode": "llm",
        "reportId": report_id,
        "riskLevel": payload.get("riskLevel"),
        "failurePath": failure_path,
        "chatDuringFailure": chat_during_failure,
        "recoveryPath": recovery_path,
        "secretAtRestChecks": at_rest_checks,
        "secretLeakChecks": len(responses) + scanned + at_rest_checks,
    }
    if bool(args.json):
        print(json.dumps(summary, ensure_ascii=False))
    else:
        print(
            "Provider smoke passed: "
            f"model={summary['model']} reportMode=llm "
            f"risk={summary['riskLevel']} leakChecks={summary['secretLeakChecks']}"
        )
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except ProviderSmokeError as exc:
        print(f"provider smoke failed: {exc}", file=sys.stderr)
        raise SystemExit(1) from None
