from __future__ import annotations

import os
import sys
from pathlib import Path

import uvicorn
from dotenv import load_dotenv

FROZEN = bool(getattr(sys, "frozen", False))
ROOT = Path(sys.executable).resolve().parent if FROZEN else Path(__file__).resolve().parents[1]
load_dotenv(ROOT / ".env")
os.environ.setdefault("FG_REPO_ROOT", str(ROOT))
if FROZEN:
    os.environ.setdefault("FG_BUILD_DIR", str(ROOT / "bin"))
    os.environ.setdefault("FG_DATA_DIR", str(ROOT / "data"))
elif str(ROOT / "python") not in sys.path:
    sys.path.insert(0, str(ROOT / "python"))

from app.config import settings  # noqa: E402


def _strip_mode(argument: str) -> None:
    sys.argv = [sys.argv[0], *[value for value in sys.argv[1:] if value != argument]]


def main() -> None:
    if "--agent" in sys.argv:
        _strip_mode("--agent")
        from app.agent.runner import main as agent_main

        agent_main()
        return
    if "--simulator" in sys.argv:
        _strip_mode("--simulator")
        from simulators.rtsp_source import main as simulator_main

        raise SystemExit(simulator_main())

    from app.main import app

    uvicorn.run(app, host=settings.host, port=settings.port, log_level=os.environ.get("FG_LOG_LEVEL", "info"), access_log=True)


if __name__ == "__main__":
    main()
