from __future__ import annotations

import sys
from pathlib import Path

from dotenv import load_dotenv

FROZEN = bool(getattr(sys, "frozen", False))
ROOT = Path(sys.executable).resolve().parent if FROZEN else Path(__file__).resolve().parents[1]
load_dotenv(ROOT / ".env")

from simulators.rtsp_source import main  # noqa: E402, I001


if __name__ == "__main__":
    raise SystemExit(main())
