from __future__ import annotations

import json

import pytest

from simulators.mock_llm_provider import (
    MAX_LLM_CONTENT_BYTES,
    MockProviderError,
    build_mock_incident_assist,
    build_mock_report,
    completion_exchange,
    completion_payload,
    extract_prompt,
    snapshot_from_prompt,
)


def snapshot() -> dict[str, object]:
    return {
        "schemaVersion": "agent-snapshot/v1",
        "snapshotId": "snapshot-e2e",
        "facts": [{"factId": "incident:e2e", "type": "incident", "data": {}}],
        "coverage": {"complete": True, "missingSources": [], "notes": []},
    }


def test_extract_prompt_supports_both_provider_modes() -> None:
    assert (
        extract_prompt({"messages": [{"role": "user", "content": "chat prompt"}]}, "/v1/chat/completions")
        == "chat prompt"
    )
    assert extract_prompt({"input": "responses prompt"}, "/v1/responses") == "responses prompt"



def test_build_mock_incident_assist_returns_single_paragraph() -> None:
    context = {
        "incident": {
            "incidentId": "inc-1",
            "relatedNodes": [{"id": "n1"}],
            "relatedScenarios": [{"id": "s1"}],
        }
    }
    prompt = "incident-assist-llm/v1 CONTEXT_BEGIN\n" + json.dumps(context) + "\nCONTEXT_END"
    payload = build_mock_incident_assist(prompt)
    assert payload["schemaVersion"] == "incident-assist-llm/v1"
    assert isinstance(payload["advice"], str) and "。" in payload["advice"]
    assert "\n" not in payload["advice"]


def test_build_mock_report_uses_snapshot_fact() -> None:
    report = build_mock_report(snapshot())
    assert report["snapshotId"] == "snapshot-e2e"
    assert report["generatedBy"] == "llm"
    assert report["findings"][0]["factIds"] == ["incident:e2e"]
    assert report["citations"] == [{"factId": "incident:e2e", "label": "自动化测试事实"}]


@pytest.mark.parametrize("path", ["/v1/chat/completions", "/v1/responses"])
def test_completion_payload_returns_connectivity_probe(path: str) -> None:
    payload = completion_payload(path, "Reply with exactly OK. Do not add any other text.")
    if path.endswith("/responses"):
        assert payload == {"output_text": "OK"}
    else:
        assert payload == {"choices": [{"message": {"content": "OK"}}]}


def test_report_completion_contains_valid_snapshot_report() -> None:
    prompt = "instructions\nSNAPSHOT_BEGIN\n" + json.dumps(snapshot()) + "\nSNAPSHOT_END"
    parsed = snapshot_from_prompt(prompt)
    assert parsed["snapshotId"] == "snapshot-e2e"

    payload = completion_payload("/v1/chat/completions", prompt)
    content = payload["choices"][0]["message"]["content"]
    report = json.loads(content)
    assert report["generatedBy"] == "llm"
    assert report["citations"][0]["factId"] == "incident:e2e"


@pytest.mark.parametrize(
    ("path", "scenario"),
    [
        ("/v1/chat/completions", "parts"),
        ("/v1/chat/completions", "multiple"),
        ("/v1/chat/completions", "unknown_fields"),
        ("/v1/responses", "parts"),
        ("/v1/responses", "multiple"),
        ("/v1/responses", "unknown_fields"),
    ],
)
def test_completion_payload_openai_compatibility_scenarios(path: str, scenario: str) -> None:
    prompt = "instructions\nSNAPSHOT_BEGIN\n" + json.dumps(snapshot()) + "\nSNAPSHOT_END"
    payload = completion_payload(path, prompt, scenario)
    if path.endswith("/responses"):
        assert "output" in payload
    else:
        assert "choices" in payload


def test_bom_and_malformed_exchange_are_raw_fixtures() -> None:
    prompt = "instructions\nSNAPSHOT_BEGIN\n" + json.dumps(snapshot()) + "\nSNAPSHOT_END"
    status, body = completion_exchange("/v1/chat/completions", prompt, "bom_utf8")
    assert status == 200
    assert body.startswith(b"\xef\xbb\xbf")

    status, body = completion_exchange("/v1/chat/completions", prompt, "malformed_json")
    assert status == 200
    assert body == b"{not-json"


@pytest.mark.parametrize(
    ("scenario", "status"),
    [("http_429", 429), ("http_500", 500)],
)
def test_upstream_failure_scenarios_are_deterministic(scenario: str, status: int) -> None:
    prompt = "instructions\nSNAPSHOT_BEGIN\n" + json.dumps(snapshot()) + "\nSNAPSHOT_END"
    actual_status, body = completion_exchange("/v1/chat/completions", prompt, scenario)
    assert actual_status == status
    assert json.loads(body)["error"]["code"] == scenario


def test_oversized_content_exceeds_product_limit() -> None:
    prompt = "instructions\nSNAPSHOT_BEGIN\n" + json.dumps(snapshot()) + "\nSNAPSHOT_END"
    payload = completion_payload("/v1/chat/completions", prompt, "oversized_content")
    content = payload["choices"][0]["message"]["content"]
    assert len(content.encode("utf-8")) == MAX_LLM_CONTENT_BYTES + 1


@pytest.mark.parametrize(
    ("path", "scenario"),
    [
        ("/v1/chat/completions", "empty_content"),
        ("/v1/chat/completions", "truncated"),
        ("/v1/responses", "empty_content"),
        ("/v1/responses", "truncated"),
    ],
)
def test_reasoning_only_and_truncated_fixtures(path: str, scenario: str) -> None:
    prompt = "instructions\nSNAPSHOT_BEGIN\n" + json.dumps(snapshot()) + "\nSNAPSHOT_END"
    payload = completion_payload(path, prompt, scenario)
    if path.endswith("/responses"):
        if scenario == "truncated":
            assert payload["status"] == "incomplete"
            assert payload["incomplete_details"]["reason"] == "max_output_tokens"
        else:
            assert payload["status"] == "completed"
        assert payload["output"][0]["content"][0]["type"] == "reasoning"
    else:
        choice = payload["choices"][0]
        assert choice["message"]["content"] == ""
        assert choice["message"]["reasoning_content"]
        assert choice["finish_reason"] == ("length" if scenario == "truncated" else "stop")


def test_missing_snapshot_or_fact_is_rejected() -> None:
    with pytest.raises(MockProviderError, match="SNAPSHOT"):
        snapshot_from_prompt("not an agent prompt")

    without_facts = snapshot()
    without_facts["facts"] = []
    with pytest.raises(MockProviderError, match="no factId"):
        build_mock_report(without_facts)
