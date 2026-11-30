from __future__ import annotations

from pathlib import Path

from app.ipc.client import local_endpoint, local_ipc_dir


def test_local_endpoint_is_unix_socket() -> None:
    endpoint = local_endpoint("data")
    assert isinstance(endpoint, Path)
    assert endpoint.name == "factoryguard-data.sock"


def test_ipc_dir_override(monkeypatch, tmp_path: Path) -> None:
    monkeypatch.setenv("FG_IPC_DIR", str(tmp_path / "factoryguard-ipc"))
    assert local_ipc_dir() == (tmp_path / "factoryguard-ipc").resolve()
