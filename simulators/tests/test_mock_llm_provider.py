from __future__ import annotations

import json

import pytest

from simulators.mock_llm_provider import (
    MockProviderError,
    build_mock_report,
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


def test_missing_snapshot_or_fact_is_rejected() -> None:
    with pytest.raises(MockProviderError, match="SNAPSHOT"):
        snapshot_from_prompt("not an agent prompt")

    without_facts = snapshot()
    without_facts["facts"] = []
    with pytest.raises(MockProviderError, match="no factId"):
        build_mock_report(without_facts)
