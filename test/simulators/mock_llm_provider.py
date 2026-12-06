#!/usr/bin/env python3
"""Loopback-only OpenAI-compatible Provider fixture for automated tests."""

from __future__ import annotations

import argparse
import json
import os
import re
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any, cast

SNAPSHOT_BEGIN = "SNAPSHOT_BEGIN\n"
SNAPSHOT_END = "\nSNAPSHOT_END"
CONNECTIVITY_PROMPT = "Reply with exactly OK. Do not add any other text."
MAX_REQUEST_BYTES = 2 * 1024 * 1024


class MockProviderError(RuntimeError):
    """A deterministic fixture error safe to print."""


def _json_object(value: Any, label: str) -> dict[str, Any]:
    if not isinstance(value, dict):
        raise MockProviderError(f"{label} must be a JSON object")
    return cast(dict[str, Any], value)


def extract_prompt(body: dict[str, Any], path: str) -> str:
    if path.endswith("/responses"):
        prompt = body.get("input")
        if not isinstance(prompt, str) or not prompt:
            raise MockProviderError("responses input must be a non-empty string")
        return prompt

    messages = body.get("messages")
    if not isinstance(messages, list) or not messages:
        raise MockProviderError("chat_completions messages must be a non-empty array")
    first = _json_object(messages[0], "chat_completions first message")
    prompt = first.get("content")
    if not isinstance(prompt, str) or not prompt:
        raise MockProviderError("chat_completions content must be a non-empty string")
    return prompt


def snapshot_from_prompt(prompt: str) -> dict[str, Any]:
    begin = prompt.find(SNAPSHOT_BEGIN)
    end = prompt.rfind(SNAPSHOT_END)
    if begin < 0 or end <= begin:
        raise MockProviderError("Agent prompt is missing SNAPSHOT markers")
    payload = prompt[begin + len(SNAPSHOT_BEGIN) : end]
    try:
        parsed = json.loads(payload)
    except json.JSONDecodeError as exc:
        raise MockProviderError("Agent snapshot is not valid JSON") from exc
    return _json_object(parsed, "Agent snapshot")


def build_mock_report(snapshot: dict[str, Any]) -> dict[str, Any]:
    snapshot_id = snapshot.get("snapshotId")
    if not isinstance(snapshot_id, str) or not snapshot_id:
        raise MockProviderError("Agent snapshot snapshotId is missing")
    facts = snapshot.get("facts")
    if not isinstance(facts, list):
        raise MockProviderError("Agent snapshot facts must be an array")

    fact_id = ""
    for raw_fact in facts:
        if not isinstance(raw_fact, dict):
            continue
        candidate = raw_fact.get("factId")
        if isinstance(candidate, str) and candidate:
            fact_id = candidate
            break
    if not fact_id:
        raise MockProviderError("Agent snapshot has no factId for citation coverage")

    return {
        "schemaVersion": "agent-report/v1",
        "reportType": "situation",
        "snapshotId": snapshot_id,
        "riskLevel": "high",
        "summary": "AI 自动化测试生成的态势摘要。",
        "findings": [
            {
                "findingId": "ai-e2e-finding",
                "severity": "high",
                "type": "AUTOMATION_TEST",
                "title": "自动化测试发现",
                "detail": "该结论引用当前固定快照事实。",
                "factIds": [fact_id],
            }
        ],
        "recommendations": [
            {
                "text": "请人工核对当前快照中的异常。",
                "factIds": [fact_id],
            }
        ],
        "citations": [{"factId": fact_id, "label": "自动化测试事实"}],
        "generatedBy": "llm",
    }


def completion_payload(path: str, prompt: str) -> dict[str, Any]:
    if prompt.strip() == CONNECTIVITY_PROMPT:
        content = "OK"
    else:
        content = json.dumps(
            build_mock_report(snapshot_from_prompt(prompt)),
            ensure_ascii=False,
            separators=(",", ":"),
        )
    if path.endswith("/responses"):
        return {"output_text": content}
    return {"choices": [{"message": {"content": content}}]}


class MockProviderServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def __init__(self, address: tuple[str, int], secret: str, ready_file: Path | None) -> None:
        super().__init__(address, MockProviderHandler)
        self.secret = secret
        self.ready_file = ready_file
        self.completion_requests = 0
        self.post_requests = 0
        self.metrics_lock = threading.Lock()

    def record_post(self) -> None:
        with self.metrics_lock:
            self.post_requests += 1

    def record_completion(self) -> None:
        with self.metrics_lock:
            self.completion_requests += 1

    def post_count(self) -> int:
        with self.metrics_lock:
            return self.post_requests

    def completion_count(self) -> int:
        with self.metrics_lock:
            return self.completion_requests

    def publish_ready(self) -> None:
        if self.ready_file is None:
            return
        payload = {
            "baseUrl": f"http://127.0.0.1:{self.server_port}/v1",
            "port": self.server_port,
        }
        temporary = self.ready_file.with_suffix(f"{self.ready_file.suffix}.tmp")
        temporary.write_text(json.dumps(payload), encoding="utf-8")
        os.replace(temporary, self.ready_file)


class MockProviderHandler(BaseHTTPRequestHandler):
    server: MockProviderServer

    def log_message(self, format: str, *args: object) -> None:
        # Request paths and headers are intentionally not logged. Tests must
        # never persist the Provider credential or fixed-snapshot prompt.
        del format, args

    def _send_json(self, status: int, payload: dict[str, Any]) -> None:
        body = json.dumps(payload, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _send_error(self, status: int, code: str, message: str) -> None:
        self._send_json(status, {"error": {"code": code, "message": message}})

    def do_GET(self) -> None:  # noqa: N802 - BaseHTTPRequestHandler API
        if self.path == "/healthz":
            self._send_json(
                200,
                {
                    "status": "ok",
                    "postRequests": self.server.post_count(),
                    "completionRequests": self.server.completion_count(),
                },
            )
            return
        self._send_error(404, "not_found", "unknown mock Provider route")

    def do_POST(self) -> None:  # noqa: N802 - BaseHTTPRequestHandler API
        if self.path.rstrip("/") not in {"/v1/chat/completions", "/v1/responses"}:
            self._send_error(404, "not_found", "unknown mock Provider route")
            return
        self.server.record_post()

        authorization = self.headers.get("Authorization", "")
        if authorization != f"Bearer {self.server.secret}":
            self._send_error(401, "unauthorized", "invalid bearer credential")
            return

        raw_length = self.headers.get("Content-Length", "")
        if not re.fullmatch(r"[0-9]+", raw_length):
            self._send_error(400, "bad_request", "Content-Length is required")
            return
        length = int(raw_length)
        if length <= 0 or length > MAX_REQUEST_BYTES:
            self._send_error(413, "request_too_large", "request size is invalid")
            return

        try:
            request_body = _json_object(json.loads(self.rfile.read(length)), "request body")
            prompt = extract_prompt(request_body, self.path.rstrip("/"))
            response = completion_payload(self.path.rstrip("/"), prompt)
        except json.JSONDecodeError, UnicodeDecodeError:
            self._send_error(400, "bad_request", "request body is not valid JSON")
            return
        except MockProviderError as exc:
            self._send_error(400, "invalid_fixture_request", str(exc))
            return
        self.server.record_completion()
        self._send_json(200, response)


def _parse_args(argv: list[str] | None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=0)
    parser.add_argument("--secret", default=os.environ.get("FG_MOCK_LLM_API_KEY", ""))
    parser.add_argument("--ready-file", type=Path)
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = _parse_args(argv)
    secret = str(args.secret)
    if not secret:
        raise MockProviderError("a non-empty mock API key is required")
    if args.host not in {"127.0.0.1", "::1", "localhost"}:
        raise MockProviderError("mock Provider only binds to loopback")
    if args.port < 0 or args.port > 65535:
        raise MockProviderError("mock Provider port is invalid")

    ready_file = cast(Path | None, args.ready_file)
    server = MockProviderServer((str(args.host), int(args.port)), secret, ready_file)
    server.publish_ready()
    print(
        f"mock LLM Provider ready on http://127.0.0.1:{server.server_port}/v1",
        flush=True,
    )
    try:
        server.serve_forever(poll_interval=0.1)
    except KeyboardInterrupt:
        return 0
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except MockProviderError as exc:
        print(f"mock LLM Provider failed: {exc}", file=sys.stderr)
        raise SystemExit(1) from None
