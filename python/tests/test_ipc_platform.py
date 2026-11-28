from __future__ import annotations

import sys
from pathlib import Path

from app.ipc.client import IS_WINDOWS, local_endpoint, local_ipc_dir


def test_local_endpoint_matches_platform() -> None:
    endpoint = local_endpoint("data")
    if IS_WINDOWS:
        assert endpoint == r"\\.\pipe\factoryguard-data"
    else:
        assert isinstance(endpoint, Path)
        assert endpoint.name == "factoryguard-data.sock"
        assert sys.platform != "win32"


def test_ipc_dir_override(monkeypatch, tmp_path: Path) -> None:
    monkeypatch.setenv("FG_IPC_DIR", str(tmp_path / "factoryguard-ipc"))
    assert local_ipc_dir() == (tmp_path / "factoryguard-ipc").resolve()
