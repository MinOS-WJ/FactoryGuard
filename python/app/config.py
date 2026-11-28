from __future__ import annotations

import os
from dataclasses import dataclass
from pathlib import Path


@dataclass(frozen=True)
class Settings:
    repo_root: Path
    data_dir: Path
    build_dir: Path
    host: str
    port: int
    sim_token: str
    root_username: str
    root_password: str
    operator_password: str

    @classmethod
    def load(cls) -> Settings:
        root = Path(os.environ.get("FG_REPO_ROOT", Path(__file__).resolve().parents[2])).resolve()
        return cls(
            repo_root=root,
            data_dir=Path(os.environ.get("FG_DATA_DIR", root / "data")).resolve(),
            build_dir=Path(os.environ.get("FG_BUILD_DIR", root / "build")).resolve(),
            host=os.environ.get("FG_HOST", "127.0.0.1"),
            port=int(os.environ.get("FG_PORT", "9995")),
            sim_token=os.environ.get("FG_SIMULATOR_TOKEN", ""),
            root_username=os.environ.get("FG_ROOT_USERNAME", "root"),
            root_password=os.environ.get("FG_ROOT_PASSWORD", ""),
            operator_password=os.environ.get("FG_OPERATOR_PASSWORD", ""),
        )


settings = Settings.load()


