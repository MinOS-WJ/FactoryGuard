from __future__ import annotations

import os
from pathlib import Path
from typing import Any

from simulators.stability_test import (
    hls_sample_ok,
    process_stats,
    sample_processes_ok,
    stability_failures,
)


def test_process_stats_reads_current_linux_process() -> None:
    stats = process_stats(os.getpid())

    assert stats["available"] == 1
    assert stats["workingSetBytes"] > 0
    assert stats["handleCount"] > 0


def test_process_stats_handles_missing_process(tmp_path: Path) -> None:
    stats = process_stats(999_999_999, proc_root=tmp_path)

    assert stats == {"available": 0, "workingSetBytes": 0, "handleCount": 0}


def test_hls_sample_ok_accepts_complete_channel_samples() -> None:
    sample = {
        "ch-1": {"playlist": 200, "segment": 200},
        "ch-2": 200,
    }

    assert hls_sample_ok(sample) is True


def test_hls_sample_ok_rejects_playlist_or_segment_failures() -> None:
    assert hls_sample_ok({}) is False
    assert hls_sample_ok({"ch-1": 404}) is False
    assert hls_sample_ok({"ch-1": {"playlist": 200, "segment": 404}}) is False
    assert hls_sample_ok({"ch-1": "ConnectError"}) is False
    assert (
        hls_sample_ok(
            {
                "ch-1": {"playlist": 200, "segment": 200},
                "ch-2": {"playlist": 200, "segment": 200},
            },
            expected_channels=4,
        )
        is False
    )


def _healthy_sample() -> dict[str, Any]:
    names = [
        "factoryguard-supervisor",
        "fg-core",
        "fg-data",
        "fg-discovery",
        "fg-media",
        "fg-ops",
        "fg-egress",
        "fg-agent",
    ]
    pids = {name: index + 100 for index, name in enumerate(names)}
    processes = {
        name: {"available": 1, "workingSetBytes": 1024, "handleCount": 4}
        for name in names
    }
    return {
        "healthStatus": "READY",
        "opsStatus": 200,
        "agentReport": 200,
        "hls": {
            "ch-1": {"playlist": 200, "segment": 200},
            "ch-2": {"playlist": 200, "segment": 200},
        },
        "processPids": pids,
        "processes": processes,
    }


def test_sample_processes_requires_all_eight_observable_processes() -> None:
    sample = _healthy_sample()

    assert sample_processes_ok(sample) is True
    sample["processes"]["fg-media"] = {
        "available": 1,
        "workingSetBytes": 1024,
        "handleCount": -1,
    }
    assert sample_processes_ok(sample) is False

    sample = _healthy_sample()
    sample["processes"]["fg-core"]["handleCount"] = "4"
    assert sample_processes_ok(sample) is False


def test_stability_failures_accepts_fully_healthy_run() -> None:
    failures = stability_failures(
        [_healthy_sample()],
        evidence_status="READY",
        evidence_download_bytes=4096,
        integrity={"factoryguard": "ok", "agentScheduler": "ok"},
        backup={"factoryguard": True, "agentScheduler": True},
        expected_hls_channels=2,
        pid_changes={name: 0 for name in _healthy_sample()["processPids"]},
    )

    assert failures == []


def test_stability_failures_reports_health_hls_and_process_failures() -> None:
    sample = _healthy_sample()
    sample["healthStatus"] = "DEGRADED"
    sample["hls"] = {"ch-1": 503}
    sample["processes"] = {}

    failures = stability_failures(
        [sample],
        evidence_status="FAILED",
        evidence_download_bytes=-1,
        integrity={"factoryguard": "corrupt", "agentScheduler": "ok"},
        backup={"factoryguard": False, "agentScheduler": True},
        expected_hls_channels=4,
        pid_changes={"fg-core": 1},
    )

    assert any("health sample" in failure for failure in failures)
    assert any("HLS sample" in failure for failure in failures)
    assert any("product processes" in failure for failure in failures)
    assert any("evidence status" in failure for failure in failures)
    assert any("integrity" in failure for failure in failures)
    assert any("online backup" in failure for failure in failures)
    assert any("PIDs changed" in failure for failure in failures)


def test_stability_failures_reports_agent_failure() -> None:
    sample = _healthy_sample()
    sample["agentReport"] = 502

    failures = stability_failures(
        [sample],
        evidence_status="READY",
        evidence_download_bytes=4096,
        integrity={"factoryguard": "ok", "agentScheduler": "ok"},
        backup={"factoryguard": True, "agentScheduler": True},
        expected_hls_channels=2,
    )

    assert any("Agent observation" in failure for failure in failures)


def test_stability_failures_requires_an_agent_observation() -> None:
    sample = _healthy_sample()
    sample.pop("agentReport")
    failures = stability_failures(
        [sample],
        evidence_status="READY",
        evidence_download_bytes=4096,
        integrity={"factoryguard": "ok", "agentScheduler": "ok"},
        backup={"factoryguard": True, "agentScheduler": True},
        expected_hls_channels=2,
    )

    assert failures == ["no Agent observations were collected"]
