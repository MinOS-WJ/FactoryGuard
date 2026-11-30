from __future__ import annotations

import os
import subprocess
import time
from pathlib import Path

from simulators.rtsp_source import SimulatorRuntime


def _wait_for_file(path: Path, timeout: float = 3.0) -> int:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if path.exists() and path.read_text(encoding="ascii").strip():
            return int(path.read_text(encoding="ascii").strip())
        time.sleep(0.02)
    raise AssertionError(f"timed out waiting for {path}")


def _exists(pid: int) -> bool:
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    return True


def test_terminate_reaps_process_group(tmp_path: Path) -> None:
    child_pid_file = tmp_path / "child.pid"
    parent = subprocess.Popen(
        [
            "bash",
            "-c",
            'sleep 60 & child=$!; printf "%s\\n" "$child" > "$1"; wait "$child"',
            "cleanup-test",
            str(child_pid_file),
        ],
        start_new_session=True,
    )
    child_pid = _wait_for_file(child_pid_file)
    assert parent.pid != child_pid
    assert _exists(child_pid)

    SimulatorRuntime._terminate(parent, timeout=1)

    assert parent.poll() is not None
    assert not _exists(child_pid)
