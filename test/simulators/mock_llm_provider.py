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
MAX_LLM_CONTENT_BYTES = 128 * 1024
SUPPORTED_SCENARIOS = frozenset(
    {
        "default",
        "parts",
        "multiple",
        "unknown_fields",
        "bom_utf8",
        "invalid_report",
        "empty_content",
        "truncated",
        "malformed_json",
        "http_429",
        "http_500",
        "oversized_content",
    }
)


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


def _report_content(prompt: str) -> str:
    return json.dumps(
        build_mock_report(snapshot_from_prompt(prompt)),
        ensure_ascii=False,
        separators=(",", ":"),
    )


def build_mock_dialogue(prompt: str) -> dict[str, Any]:
    snapshot = snapshot_from_prompt(prompt)
    snapshot_id = snapshot.get("snapshotId")
    if not isinstance(snapshot_id, str) or not snapshot_id:
        raise MockProviderError("Agent snapshot snapshotId is missing")
    facts = snapshot.get("facts")
    if not isinstance(facts, list):
        raise MockProviderError("Agent snapshot facts must be an array")
    module_health = snapshot.get("moduleHealth")
    if isinstance(module_health, list):
        facts = [*facts, *module_health]
    selected: list[dict[str, Any]] = []
    preferred_types = {"risk_trigger", "telemetry_summary", "incident", "source_health"}
    for raw_fact in facts:
        if not isinstance(raw_fact, dict):
            continue
        if raw_fact.get("type") in preferred_types:
            selected.append(raw_fact)
        if len(selected) >= 2:
            break
    if not selected:
        for raw_fact in facts:
            if isinstance(raw_fact, dict) and isinstance(raw_fact.get("factId"), str):
                selected.append(raw_fact)
                break
    fact_ids = [str(fact["factId"]) for fact in selected if fact.get("factId")]
    citations = [
        {
            "factId": fact_id,
            "label": "自动化测试事实",
        }
        for fact_id in fact_ids
    ]
    if fact_ids:
        answer = (
            "根据当前授权快照，系统观察到需要关注的多源态势事实。"
            "请值班人员结合对应区域、数据源和规则触发时间进行人工核对；"
            "本回答只描述快照中已经记录的情况，不表示已完成处置。"
        )
    else:
        answer = "当前授权快照没有可引用的事实，未覆盖数据不等同于正常。"
    return {
        "schemaVersion": "agent-dialogue-llm/v2",
        "snapshotId": snapshot_id,
        "answer": answer,
        "factIds": fact_ids,
        "citations": citations,
        "generatedBy": "llm",
    }


def build_mock_incident_assist(prompt: str) -> dict[str, Any]:
    begin = prompt.find("CONTEXT_BEGIN\n")
    end = prompt.rfind("\nCONTEXT_END")
    if begin < 0 or end <= begin:
        raise MockProviderError("incident assist prompt is missing CONTEXT markers")
    try:
        context = _json_object(json.loads(prompt[begin + len("CONTEXT_BEGIN\n") : end]), "incident assist context")
    except json.JSONDecodeError as exc:
        raise MockProviderError("incident assist context is not valid JSON") from exc
    incident = _json_object(context.get("incident"), "incident")
    related_nodes = incident.get("relatedNodes")
    scenarios = incident.get("relatedScenarios")
    node_count = len(related_nodes) if isinstance(related_nodes, list) else 0
    scenario_count = len(scenarios) if isinstance(scenarios, list) else 0
    title = incident.get("title") or "当前险情"
    advice = (
        f"“{title}”已关联 {node_count} 个设备网络节点和 {scenario_count} 个场景闭包，"
        "建议值班人员先核对报警点位、视频与遥测趋势是否同向变化，再沿拓扑关系检查相邻测点和通信链路；"
        "若主测点突变而关联测点保持平稳，应把传感器漂移或采样链路异常作为待核实的可能，先做现场校验，暂不扩大处置范围。"
    )
    return {
        "schemaVersion": "incident-assist-llm/v1",
        "advice": advice,
        "factIds": [],
        "generatedBy": "llm",
    }


def _agent_content(prompt: str) -> str:
    if "incident-assist-llm/v1" in prompt:
        return json.dumps(
            build_mock_incident_assist(prompt),
            ensure_ascii=False,
            separators=(",", ":"),
        )
    if "agent-dialogue-llm/v2" in prompt or "QUESTION_BEGIN" in prompt:
        return json.dumps(
            build_mock_dialogue(prompt),
            ensure_ascii=False,
            separators=(",", ":"),
        )
    return _report_content(prompt)


def _split_text_parts(text: str) -> list[str]:
    if len(text) < 3:
        return [text]
    first = len(text) // 3
    second = (len(text) * 2) // 3
    return [text[:first], text[first:second], text[second:]]


def _wrapped_content(path: str, content: str) -> dict[str, Any]:
    if path.endswith("/responses"):
        return {"output_text": content}
    return {"choices": [{"message": {"content": content}}]}


def _formatted_payload(path: str, content: str, scenario: str) -> dict[str, Any]:
    parts = _split_text_parts(content)
    if scenario == "parts":
        if path.endswith("/responses"):
            return {
                "output": [
                    {
                        "type": "message",
                        "content": [
                            {"type": "output_text", "text": part}
                            for part in parts
                        ]
                        + [{"type": "image_url", "image_url": {"url": "ignored"}}],
                    }
                ]
            }
        return {
            "choices": [
                {
                    "message": {
                        "content": [
                            {"type": "text", "text": part}
                            for part in parts
                        ]
                        + [{"type": "image_url", "image_url": {"url": "ignored"}}],
                    }
                }
            ]
        }

    if scenario == "multiple":
        if path.endswith("/responses"):
            return {
                "output": [
                    {"type": "message", "content": []},
                    {
                        "type": "message",
                        "content": [
                            {"type": "output_text", "text": part}
                            for part in parts
                        ],
                    },
                ]
            }
        return {
            "choices": [
                {"message": {"content": []}},
                {
                    "message": {
                        "content": [
                            {"type": "text", "text": part}
                            for part in parts
                        ]
                    }
                },
            ]
        }

    if scenario == "unknown_fields":
        payload = _wrapped_content(path, content)
        payload["provider_extension"] = {"trace": "ignored"}
        payload["usage"] = {"prompt_tokens": 1, "completion_tokens": 1}
        if path.endswith("/responses"):
            payload["output"] = [
                {
                    "type": "message",
                    "unknown_output_field": True,
                    "content": [
                        {
                            "type": "output_text",
                            "text": content,
                            "annotations": [{"type": "url_citation"}],
                        }
                    ],
                }
            ]
        else:
            payload["choices"][0]["finish_reason"] = "stop"
            payload["choices"][0]["message"]["role"] = "assistant"
            payload["choices"][0]["message"]["content"] = [
                {
                    "type": "text",
                    "text": content,
                    "unknown_part_field": "ignored",
                }
            ]
        return payload

    if scenario == "empty_content":
        if path.endswith("/responses"):
            return {
                "status": "completed",
                "output": [
                    {
                        "content": [
                            {"type": "reasoning", "text": "only reasoning"},
                            {"type": "output_text", "text": ""},
                        ]
                    }
                ],
            }
        return {
            "choices": [
                {
                    "finish_reason": "stop",
                    "message": {
                        "content": "",
                        "reasoning_content": "only reasoning",
                    },
                }
            ]
        }

    if scenario == "truncated":
        if path.endswith("/responses"):
            return {
                "status": "incomplete",
                "incomplete_details": {"reason": "max_output_tokens"},
                "output": [{"content": [{"type": "reasoning", "text": "budget exhausted"}]}],
            }
        return {
            "choices": [
                {
                    "finish_reason": "length",
                    "message": {
                        "content": "",
                        "reasoning_content": "reasoning used the entire output budget",
                    },
                }
            ],
            "usage": {
                "prompt_tokens": 2006,
                "completion_tokens": 1200,
                "completion_tokens_details": {"reasoning_tokens": 1200},
            },
        }

    if scenario == "invalid_report":
        return _wrapped_content(path, "not an agent report")

    if scenario == "oversized_content":
        return _wrapped_content(path, "x" * (MAX_LLM_CONTENT_BYTES + 1))

    if scenario == "default":
        return _wrapped_content(path, content)
    raise MockProviderError(f"unsupported response scenario: {scenario}")


def completion_payload(path: str, prompt: str, scenario: str = "default") -> dict[str, Any]:
    if scenario not in SUPPORTED_SCENARIOS or scenario in {
        "malformed_json",
        "http_429",
        "http_500",
        "bom_utf8",
    }:
        raise MockProviderError(f"unsupported JSON response scenario: {scenario}")
    if prompt.strip() == CONNECTIVITY_PROMPT:
        return _formatted_payload(path, "OK", "default")
    return _formatted_payload(path, _agent_content(prompt), scenario)


def completion_exchange(path: str, prompt: str, scenario: str) -> tuple[int, bytes]:
    if scenario == "malformed_json":
        return 200, b"{not-json"
    if scenario in {"http_429", "http_500"}:
        status = 429 if scenario == "http_429" else 500
        payload = {"error": {"code": scenario, "message": "deterministic upstream failure"}}
        return status, json.dumps(payload, separators=(",", ":")).encode("utf-8")

    if scenario == "bom_utf8":
        content = "OK" if prompt.strip() == CONNECTIVITY_PROMPT else _agent_content(prompt)
        payload = _wrapped_content(path, content)
    else:
        payload = completion_payload(path, prompt, scenario)
    body = json.dumps(payload, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    if scenario == "bom_utf8":
        body = b"\xef\xbb\xbf" + body
    return 200, body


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
        self.scenario = "default"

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

    def set_scenario(self, scenario: str) -> None:
        with self.metrics_lock:
            self.scenario = scenario

    def current_scenario(self) -> str:
        with self.metrics_lock:
            return self.scenario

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
        self._send_body(status, body)

    def _send_body(self, status: int, body: bytes) -> None:
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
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
                    "scenario": self.server.current_scenario(),
                },
            )
            return
        self._send_error(404, "not_found", "unknown mock Provider route")

    def do_POST(self) -> None:  # noqa: N802 - BaseHTTPRequestHandler API
        if self.path.rstrip("/") == "/control/scenario":
            self._handle_scenario_control()
            return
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
            status, response_body = completion_exchange(
                self.path.rstrip("/"), prompt, self.server.current_scenario()
            )
        except json.JSONDecodeError, UnicodeDecodeError:
            self._send_error(400, "bad_request", "request body is not valid JSON")
            return
        except MockProviderError as exc:
            self._send_error(400, "invalid_fixture_request", str(exc))
            return
        if 200 <= status < 300:
            self.server.record_completion()
        self._send_body(status, response_body)

    def _handle_scenario_control(self) -> None:
        authorization = self.headers.get("Authorization", "")
        if authorization != f"Bearer {self.server.secret}":
            self._send_error(401, "unauthorized", "invalid bearer credential")
            return

        raw_length = self.headers.get("Content-Length", "")
        if not re.fullmatch(r"[0-9]+", raw_length):
            self._send_error(400, "bad_request", "Content-Length is required")
            return
        length = int(raw_length)
        if length <= 0 or length > 64 * 1024:
            self._send_error(413, "request_too_large", "request size is invalid")
            return
        try:
            body = _json_object(json.loads(self.rfile.read(length)), "control body")
        except json.JSONDecodeError, UnicodeDecodeError:
            self._send_error(400, "bad_request", "request body is not valid JSON")
            return
        except MockProviderError as exc:
            self._send_error(400, "invalid_fixture_request", str(exc))
            return
        scenario = body.get("scenario")
        if not isinstance(scenario, str) or scenario not in SUPPORTED_SCENARIOS:
            self._send_error(400, "invalid_scenario", "scenario is not supported")
            return
        self.server.set_scenario(scenario)
        self._send_json(200, {"scenario": scenario})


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
