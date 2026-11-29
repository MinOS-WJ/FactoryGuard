from __future__ import annotations

import os
import sys
import threading
import traceback
from pathlib import Path
from types import TracebackType
from typing import TextIO

import uvicorn
from dotenv import load_dotenv

FROZEN = bool(getattr(sys, "frozen", False))
ROOT = Path(sys.executable).resolve().parent if FROZEN else Path(__file__).resolve().parents[1]
if FROZEN:
    # Conda's Tcl build does not accept an explicitly overridden TCL_LIBRARY
    # even when the directory contains init.tcl. Let the Tcl runtime use the
    # relative lib/tcl8.6 and lib/tk8.6 copies shipped next to the executable.
    os.environ.pop("TCL_LIBRARY", None)
    os.environ.pop("TK_LIBRARY", None)
_STREAM_HANDLES: list[TextIO] = []


def _frozen_mode() -> str:
    for mode in ("--agent", "--simulator", "--launcher", "--service"):
        if mode in sys.argv:
            return mode
    return "--launcher" if FROZEN and len(sys.argv) == 1 else "--service"


def _open_boot_log(mode: str, suffix: str) -> TextIO:
    log_dir = ROOT / "logs"
    log_dir.mkdir(parents=True, exist_ok=True)
    handle = (log_dir / f"{mode.lstrip('-')}.{suffix}.log").open(
        "a", encoding="utf-8", errors="replace", buffering=1
    )
    _STREAM_HANDLES.append(handle)
    return handle


def _configure_frozen_runtime(mode: str) -> None:
    if not FROZEN:
        return
    # PyInstaller's windowed bootloader can expose None or closed standard
    # streams. Uvicorn and background workers expect writable streams during
    # logging setup, so give every non-GUI mode a durable file-backed stream.
    if mode != "--launcher":
        if sys.stdout is None or sys.stdout.closed:
            sys.stdout = _open_boot_log(mode, "stdout")
        if sys.stderr is None or sys.stderr.closed:
            sys.stderr = _open_boot_log(mode, "stderr")

    def excepthook(
        exc_type: type[BaseException],
        exc_value: BaseException,
        exc_tb: TracebackType | None,
    ) -> None:
        try:
            with _open_boot_log(mode, "fatal") as fatal:
                traceback.print_exception(exc_type, exc_value, exc_tb, file=fatal)
        finally:
            # A background worker must not leave a modal "Unhandled exception"
            # window behind. The launcher reports the failed worker and points
            # the operator to this fatal log.
            raise SystemExit(1)

    def thread_excepthook(args: threading.ExceptHookArgs) -> None:
        try:
            with _open_boot_log(mode, "fatal") as fatal:
                fatal.write(f"thread={args.thread.name if args.thread else '-'}\n")
                traceback.print_exception(args.exc_type, args.exc_value, args.exc_traceback, file=fatal)
        finally:
            os._exit(1)

    sys.excepthook = excepthook
    threading.excepthook = thread_excepthook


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
    _configure_frozen_runtime(_frozen_mode())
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
