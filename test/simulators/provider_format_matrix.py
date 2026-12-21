#!/usr/bin/env python3
"""Exercise OpenAI-compatible response shapes through the real eight-process runtime."""

from __future__ import annotations

import argparse
import json
import os
import secrets
import sys
from pathlib import Path
from typing import Any, cast
from urllib.parse import urlsplit, urlunsplit

import httpx

from simulators.provider_smoke import (
    DEFAULT_BASE_URL,
    DEFAULT_MODEL,
    DEFAULT_PROVIDER_URL,
    SECRET_ENV,
    ProviderSmokeError,
    _assert_no_secret,
    _assert_provider_secret_at_rest,
    _bootstrap_and_login,
    _require_status,
    _scan_runtime_files,
    _wait_ready,
)

SCENARIOS: tuple[tuple[str, str], ...] = (
    ("parts", "llm"),
    ("multiple", "llm"),
    ("unknown_fields", "llm"),
    ("bom_utf8", "llm"),
    ("invalid_report", "rules"),
    ("empty_content", "rules"),
    ("truncated", "rules"),
    ("malformed_json", "rules"),
    ("http_429", "rules"),
    ("http_500", "rules"),
    ("oversized_content", "rules"),
    ("default", "llm"),
)

EXPECTED_DEGRADATION_CODES = {
    "invalid_report": "LLM_REPORT_INVALID",
    "empty_content": "EMPTY_LLM_CONTENT",
    "truncated": "PROVIDER_OUTPUT_TRUNCATED",
    "malformed_json": "UPSTREAM_INVALID_RESPONSE",
    "http_429": "UPSTREAM_REJECTED",
    "http_500": "UPSTREAM_REJECTED",
    "oversized_content": "UPSTREAM_INVALID_RESPONSE",
}


class ProviderFormatError(ProviderSmokeError):
    """A sanitized response-format matrix failure."""


def _health_url(control_url: str) -> str:
    parsed = urlsplit(control_url)
    return urlunsplit((parsed.scheme, parsed.netloc, "/healthz", "", ""))


def _set_scenario(
    client: httpx.Client, control_url: str, secret: str, scenario: str
) -> None:
    response = client.post(
        control_url,
        headers={"Authorization": f"Bearer {secret}"},
        json={"scenario": scenario},
    )
    body = _require_status(response, 200, f"set provider scenario {scenario}")
    if body.get("scenario") != scenario:
        raise ProviderFormatError(f"provider did not accept scenario {scenario}")


def _assert_report_mode(body: dict[str, Any], expected_mode: str, scenario: str) -> None:
    report = body.get("report")
    degradation = body.get("degradation")
    if body.get("mode") != expected_mode:
        raise ProviderFormatError(
            f"scenario {scenario}: mode={body.get('mode')!r}, expected {expected_mode!r}"
        )
    if not isinstance(report, dict):
        raise ProviderFormatError(f"scenario {scenario}: report payload is missing")
    if report.get("generatedBy") != expected_mode:
        raise ProviderFormatError(f"scenario {scenario}: generatedBy does not match mode")
    if not isinstance(report.get("coverage"), dict):
        raise ProviderFormatError(f"scenario {scenario}: report coverage is missing")
    if not isinstance(report.get("id"), str) or not report.get("id"):
        raise ProviderFormatError(f"scenario {scenario}: report id is missing")
    if expected_mode == "llm":
        if degradation is not None:
            raise ProviderFormatError(f"scenario {scenario}: unexpected degradation metadata")
        return
    expected_code = EXPECTED_DEGRADATION_CODES.get(scenario)
    if not isinstance(degradation, dict) or degradation.get("code") != expected_code:
        raise ProviderFormatError(
            f"scenario {scenario}: degradation code={degradation!r}, expected {expected_code!r}"
        )
    if not isinstance(degradation.get("message"), str) or not degradation["message"]:
        raise ProviderFormatError(f"scenario {scenario}: degradation message is missing")


def _parse_args(argv: list[str] | None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base-url", default=DEFAULT_BASE_URL)
    parser.add_argument("--data-dir", type=Path, required=True)
    parser.add_argument("--run-dir", type=Path, required=True)
    parser.add_argument("--provider-url", default=DEFAULT_PROVIDER_URL)
    parser.add_argument("--control-url", required=True)
    parser.add_argument("--model", default=DEFAULT_MODEL)
    parser.add_argument("--provider-mode", choices=("chat_completions", "responses"), required=True)
    parser.add_argument("--secret-env", default=SECRET_ENV)
    parser.add_argument("--startup-timeout", type=float, default=30.0)
    parser.add_argument("--json", action="store_true")
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = _parse_args(argv)
    secret = os.environ.get(str(args.secret_env), "")
    if not secret:
        raise ProviderFormatError(f"set {args.secret_env} in the process environment")
    secret_bytes = secret.encode("utf-8")
    responses: list[bytes] = []
    llm_scenarios: list[str] = []
    fallback_scenarios: list[str] = []

    with httpx.Client(base_url=str(args.base_url), timeout=150.0, follow_redirects=False) as client:
        _wait_ready(client, float(args.startup_timeout))
        initial_health = _require_status(
            client.get(_health_url(str(args.control_url))), 200, "initial mock provider health"
        )
        initial_posts = initial_health.get("postRequests")
        initial_completions = initial_health.get("completionRequests")
        if not isinstance(initial_posts, int) or not isinstance(initial_completions, int):
            raise ProviderFormatError(f"initial provider counters are invalid: {initial_health}")
        if initial_health.get("scenario") != "default":
            raise ProviderFormatError("format matrix requires the default provider scenario")
        csrf_token, csrf_headers = _bootstrap_and_login(client, cast(Path, args.data_dir))
        session_headers = {"X-CSRF-Token": csrf_token}
        headers = {"Content-Type": "application/json", **csrf_headers}
        provider_config = {
            "providerMode": str(args.provider_mode),
            "baseUrl": str(args.provider_url),
            "model": str(args.model),
            "apiKey": secret,
            "timeoutSeconds": 120,
            "maxOutputTokens": 4096,
            "enabled": True,
        }
        saved = client.put("/api/agent/provider", headers=headers, json=provider_config)
        responses.append(saved.content)
        saved_body = _require_status(saved, 200, "save provider for format matrix")
        if saved_body.get("saved") is not True or saved_body.get("hasApiKey") is not True:
            raise ProviderFormatError("provider save did not persist the API key")

        configured = client.get("/api/agent/provider", headers=session_headers)
        responses.append(configured.content)
        configured_body = _require_status(configured, 200, "read provider for format matrix")
        if configured_body.get("enabled") is not True or configured_body.get("hasApiKey") is not True:
            raise ProviderFormatError("provider is not enabled with a persisted key")

        for scenario, expected_mode in SCENARIOS:
            _set_scenario(client, str(args.control_url), secret, scenario)
            report_key = f"format:{scenario}:{secrets.token_hex(8)}"
            report = client.post(
                "/api/agent/reports/run",
                headers={**headers, "Idempotency-Key": report_key},
                json={"reportType": "situation", "siteId": "site-demo"},
            )
            responses.append(report.content)
            report_body = _require_status(report, 200, f"provider format scenario {scenario}")
            _assert_report_mode(report_body, expected_mode, scenario)
            if scenario == "truncated":
                replay = client.post(
                    "/api/agent/reports/run",
                    headers={**headers, "Idempotency-Key": report_key},
                    json={"reportType": "situation", "siteId": "site-demo"},
                )
                responses.append(replay.content)
                replay_body = _require_status(replay, 200, "truncated fallback replay")
                if (
                    replay_body.get("replayed") is not True
                    or replay_body.get("mode") != "rules"
                    or replay_body.get("degradation") != report_body.get("degradation")
                ):
                    raise ProviderFormatError(
                        "truncated fallback replay did not preserve degradation metadata"
                    )
            if expected_mode == "llm":
                llm_scenarios.append(scenario)
            else:
                fallback_scenarios.append(scenario)

        health_response = client.get(_health_url(str(args.control_url)))
        health = _require_status(health_response, 200, "mock provider health")
        # The mock counts every HTTP 2xx completion response. malformed_json
        # deliberately returns a 2xx body that fails later JSON parsing.
        expected_completions = sum(
            scenario not in {"http_429", "http_500"}
            for scenario, _ in SCENARIOS
        )
        if health.get("postRequests") != initial_posts + len(SCENARIOS):
            raise ProviderFormatError(f"unexpected provider request count: {health}")
        if health.get("completionRequests") != initial_completions + expected_completions:
            raise ProviderFormatError(f"unexpected provider completion count: {health}")
        if health.get("scenario") != "default":
            raise ProviderFormatError("provider scenario did not recover to default")

    for index, body in enumerate(responses):
        _assert_no_secret(body, secret_bytes, f"HTTP response {index + 1}")
    at_rest_checks = _assert_provider_secret_at_rest(cast(Path, args.data_dir), secret_bytes)
    scanned = _scan_runtime_files(
        [cast(Path, args.data_dir), cast(Path, args.run_dir)], secret_bytes
    )
    summary = {
        "providerMode": str(args.provider_mode),
        "scenarioCount": len(SCENARIOS),
        "llmScenarios": llm_scenarios,
        "fallbackScenarios": fallback_scenarios,
        "postRequests": len(SCENARIOS),
        "completionRequests": expected_completions,
        "baselinePostRequests": initial_posts,
        "baselineCompletionRequests": initial_completions,
        "secretAtRestChecks": at_rest_checks,
        "secretLeakChecks": len(responses) + scanned + at_rest_checks,
    }
    if bool(args.json):
        print(json.dumps(summary, ensure_ascii=False))
    else:
        print(
            "Provider format matrix passed: "
            f"mode={summary['providerMode']} scenarios={summary['scenarioCount']} "
            f"llm={len(llm_scenarios)} fallback={len(fallback_scenarios)} "
            f"leakChecks={summary['secretLeakChecks']}"
        )
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except ProviderSmokeError as exc:
        print(f"provider format matrix failed: {exc}", file=sys.stderr)
        raise SystemExit(1) from None
