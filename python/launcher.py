from __future__ import annotations

import os
import sys
from pathlib import Path

import uvicorn
from dotenv import load_dotenv

ROOT = Path(__file__).resolve().parents[1]
load_dotenv(ROOT / ".env")
if str(ROOT / "python") not in sys.path:
    sys.path.insert(0, str(ROOT / "python"))

from app.config import settings  # noqa: E402
from app.main import app  # noqa: E402


def main() -> None:
    os.environ.setdefault("FG_REPO_ROOT", str(ROOT))
    uvicorn.run(app, host=settings.host, port=settings.port, log_level=os.environ.get("FG_LOG_LEVEL", "info"), access_log=True)


if __name__ == "__main__":
    main()


