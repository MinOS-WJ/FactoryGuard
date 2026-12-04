from __future__ import annotations

import os
from pathlib import Path

from simulators.stability_test import hls_sample_ok, process_stats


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
    assert hls_sample_ok({"ch-1": 404}) is False
    assert hls_sample_ok({"ch-1": {"playlist": 200, "segment": 404}}) is False
    assert hls_sample_ok({"ch-1": "ConnectError"}) is False
