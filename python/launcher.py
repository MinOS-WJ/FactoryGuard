from __future__ import annotations

import os
import sys
import threading
import traceback
from pathlib import Path
from types import TracebackType

import uvicorn
from dotenv import load_dotenv

FROZEN = bool(getattr(sys, "frozen", False))
ROOT = Path(sys.executable).resolve().parent if FROZEN else Path(__file__).resolve().parents[1]
load_dotenv(ROOT / ".env")
os.environ.setdefault("FG_REPO_ROOT", str(ROOT))
if FROZEN:
    os.environ.setdefault("FG_BUILD_DIR", str(ROOT / "bin"))
    os.environ.setdefault("FG_DATA_DIR", str(ROOT / "data"))
else:
    for path in (ROOT / "python", ROOT):
        if str(path) not in sys.path:
            sys.path.insert(0, str(path))

from app.config import settings  # noqa: E402


def _mode() -> str:
    for value in ("--agent", "--simulator", "--launcher", "--service"):
        if value in sys.argv:
            return value
    return "--launcher" if FROZEN and len(sys.argv) == 1 else "--service"


def _install_excepthooks(mode: str) -> None:
    def excepthook(exc_type: type[BaseException], exc_value: BaseException, exc_tb: TracebackType | None) -> None:
        try:
            logs = ROOT / "logs"
            logs.mkdir(parents=True, exist_ok=True)
            with (logs / f"{mode.lstrip('-')}.fatal.log").open("a", encoding="utf-8") as handle:
                traceback.print_exception(exc_type, exc_value, exc_tb, file=handle)
        finally:
            raise SystemExit(1)

    def thread_excepthook(args: threading.ExceptHookArgs) -> None:
        try:
            logs = ROOT / "logs"
            logs.mkdir(parents=True, exist_ok=True)
            with (logs / f"{mode.lstrip('-')}.fatal.log").open("a", encoding="utf-8") as handle:
                handle.write(f"thread={args.thread.name if args.thread else '-'}\n")
                traceback.print_exception(args.exc_type, args.exc_value, args.exc_traceback, file=handle)
        finally:
            os._exit(1)

    sys.excepthook = excepthook
    threading.excepthook = thread_excepthook


def _strip_mode(argument: str) -> None:
    sys.argv = [sys.argv[0], *[value for value in sys.argv[1:] if value != argument]]


def main() -> None:
    mode = _mode()
    _install_excepthooks(mode)
    if "--agent" in sys.argv:
        _strip_mode("--agent")
        from app.agent.runner import main as agent_main
        agent_main()
        return
    if "--simulator" in sys.argv:
        _strip_mode("--simulator")
        from simulators.rtsp_source import main as simulator_main  # type: ignore[import-not-found]
        raise SystemExit(simulator_main())
    if "--launcher" in sys.argv or (FROZEN and len(sys.argv) == 1):
        _strip_mode("--launcher")
        from app.launcher_ui import main as launcher_main
        launcher_main(ROOT)
        return
    _strip_mode("--service")
    from app.main import app
    uvicorn.run(app, host=settings.host, port=settings.port, log_level=os.environ.get("FG_LOG_LEVEL", "info"), access_log=True)


if __name__ == "__main__":
    main()
