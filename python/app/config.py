from __future__ import annotations

import os
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path


@dataclass(frozen=True)
class Settings:
    repo_root: Path
    data_dir: Path
    build_dir: Path
    host: str
    port: int
    ipc_dir: Path | None
    secret_key_file: Path
    sim_token: str
    root_username: str
    root_password: str
    operator_password: str

    @classmethod
    def load(cls) -> Settings:
        root = Path(os.environ.get("FG_REPO_ROOT", Path(__file__).resolve().parents[2])).resolve()
        data_dir = Path(os.environ.get("FG_DATA_DIR", root / "data")).resolve()
        configured_ipc = os.environ.get("FG_IPC_DIR")
        if configured_ipc:
            ipc_dir: Path | None = Path(configured_ipc).expanduser().resolve()
        elif sys.platform == "win32":
            ipc_dir = None
        else:
            runtime = os.environ.get("XDG_RUNTIME_DIR")
            if runtime:
                ipc_dir = Path(runtime).expanduser().resolve() / "factoryguard"
            else:
                ipc_dir = Path(tempfile.gettempdir()).resolve() / f"factoryguard-{os.getuid()}"
        secret_key_file = Path(os.environ.get("FG_SECRET_KEY_FILE", data_dir / ".factoryguard.key")).expanduser().resolve()
        return cls(
            repo_root=root,
            data_dir=data_dir,
            build_dir=Path(os.environ.get("FG_BUILD_DIR", root / "build")).resolve(),
            host=os.environ.get("FG_HOST", "127.0.0.1"),
            port=int(os.environ.get("FG_PORT", "9995")),
            ipc_dir=ipc_dir,
            secret_key_file=secret_key_file,
            sim_token=os.environ.get("FG_SIMULATOR_TOKEN", ""),
            root_username=os.environ.get("FG_ROOT_USERNAME", "root"),
            root_password=os.environ.get("FG_ROOT_PASSWORD", ""),
            operator_password=os.environ.get("FG_OPERATOR_PASSWORD", ""),
        )


settings = Settings.load()
