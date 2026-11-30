from __future__ import annotations

import atexit
import os
import signal
import subprocess
import sys
import threading
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

from app.config import settings
from app.ipc.client import IpcError, data, device, media, ops


@dataclass
class ModuleRuntime:
    name: str
    client: Any
    process: subprocess.Popen[Any] | None = None
    doctor: dict[str, Any] = field(default_factory=dict)
    action: str = ""


MODULE_SPECS: dict[str, tuple[str, list[str]]] = {
    "data": ("fg-data", []),
    "ops": ("fg-ops", []),
    "device": ("fg-device", []),
    "media": ("fg-media", ["--data-dir", str(settings.data_dir / "media")]),
}


class ModuleManager:
    def __init__(self) -> None:
        self.lock = threading.RLock()
        self.modules: dict[str, ModuleRuntime] = {
            "data": ModuleRuntime("data", data), "ops": ModuleRuntime("ops", ops),
            "device": ModuleRuntime("device", device), "media": ModuleRuntime("media", media),
        }
        self.agent_process: subprocess.Popen[Any] | None = None
        self.started = False
        atexit.register(self.stop_all)

    def _spawn(self, argv: list[str], cwd: Path, env: dict[str, str], name: str) -> subprocess.Popen[Any]:
        log_dir = settings.repo_root / "logs"
        log_dir.mkdir(parents=True, exist_ok=True)
        options: dict[str, Any] = {"start_new_session": True}
        with (log_dir / f"{name}.out.log").open("ab") as stdout, (log_dir / f"{name}.err.log").open("ab") as stderr:
            proc = subprocess.Popen(argv, cwd=str(cwd), env=env, stdin=subprocess.DEVNULL,
                                    stdout=stdout, stderr=stderr, **options)
        return proc

    @staticmethod
    def _kill_process(proc: subprocess.Popen[Any]) -> None:
        if proc.poll() is not None:
            return
        try:
            os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
        except ProcessLookupError:
            return

    def _terminate_process(self, proc: subprocess.Popen[Any], timeout: float = 4) -> None:
        if proc.poll() is not None:
            return
        try:
            os.killpg(os.getpgid(proc.pid), signal.SIGTERM)
        except ProcessLookupError:
            return
        try:
            proc.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            self._kill_process(proc)
            proc.wait(timeout=3)

    def _start_cpp(self, name: str) -> None:
        exe_name, extra = MODULE_SPECS[name]
        exe = settings.build_dir / exe_name / exe_name
        if not exe.exists():
            raise RuntimeError(f"module binary not found: {exe}")
        env = os.environ.copy()
        env["FG_DATA_DIR"] = str(settings.data_dir)
        env["FG_SECRET_KEY_FILE"] = str(settings.secret_key_file)
        env["FG_BOOTSTRAP_KEY_HASH"] = settings.bootstrap_key_hash
        if settings.ipc_dir:
            env["FG_IPC_DIR"] = str(settings.ipc_dir)
        env["FG_OPERATOR_PASSWORD"] = settings.operator_password
        argv = [str(exe), *extra]
        if name == "data":
            argv.extend(["--data-dir", str(settings.data_dir)])
        runtime = self.modules[name]
        runtime.process = self._spawn(argv, settings.repo_root, env, exe_name)
        deadline = time.monotonic() + 15
        last_error = ""
        while time.monotonic() < deadline:
            if runtime.process.poll() is not None:
                raise RuntimeError(f"{name} exited with code {runtime.process.returncode}")
            try:
                runtime.doctor = runtime.client.call("doctor.get").result
                if runtime.doctor.get("status") in {"READY", "DEGRADED"}:
                    return
            except Exception as exc:
                last_error = str(exc)
            time.sleep(0.15)
        raise RuntimeError(f"{name} did not become ready: {last_error}")

    def start_all(self) -> None:
        with self.lock:
            if self.started:
                return
            for name in ("data", "ops", "device", "media"):
                self._start_cpp(name)
            env = os.environ.copy()
            env["FG_DATA_DIR"] = str(settings.data_dir)
            env["FG_SECRET_KEY_FILE"] = str(settings.secret_key_file)
            env["FG_BOOTSTRAP_KEY_HASH"] = settings.bootstrap_key_hash
            if settings.ipc_dir:
                env["FG_IPC_DIR"] = str(settings.ipc_dir)
            if getattr(sys, "frozen", False):
                agent_argv = [sys.executable, "--agent"]
                agent_cwd = settings.repo_root
            else:
                env["PYTHONPATH"] = str(settings.repo_root / "python")
                agent_argv = [sys.executable, "-m", "app.agent.runner"]
                agent_cwd = settings.repo_root / "python"
            self.agent_process = self._spawn(agent_argv, agent_cwd, env, "agent")
            self.started = True

    def restart(self, name: str) -> dict[str, Any]:
        if name not in MODULE_SPECS:
            raise ValueError(f"unknown module {name}")
        with self.lock:
            runtime = self.modules[name]
            if runtime.process and runtime.process.poll() is None:
                try:
                    runtime.client.call("shutdown")
                except IpcError:
                    pass
                try:
                    runtime.process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    self._terminate_process(runtime.process, timeout=3)
            self._start_cpp(name)
            return {"module": name, "status": "READY", "doctor": runtime.doctor}

    def health(self) -> list[dict[str, Any]]:
        result = []
        for name, runtime in self.modules.items():
            status = "UNAVAILABLE"
            try:
                runtime.doctor = runtime.client.call("doctor.get").result
                status = runtime.doctor.get("status", "UNKNOWN")
            except Exception:
                pass
            running = runtime.process is not None and runtime.process.poll() is None
            result.append({"name": name, "running": running, "status": status, **runtime.doctor})
        if self.agent_process:
            result.append({"name": "agent", "pid": self.agent_process.pid,
                           "running": self.agent_process.poll() is None,
                           "status": "READY" if self.agent_process.poll() is None else "FAILED"})
        return result

    def doctor_snapshot(self) -> dict[str, Any]:
        snapshot = {}
        for name, runtime in self.modules.items():
            try:
                snapshot[name] = runtime.client.call("doctor.get").result
            except Exception as exc:
                snapshot[name] = {"module": f"fg-{name}", "status": "UNAVAILABLE", "last_error": str(exc)}
        return snapshot

    def stop_all(self) -> None:
        with self.lock:
            if not self.started and not self.agent_process:
                return
            for name in ("device", "media", "ops", "data"):
                runtime = self.modules[name]
                if runtime.process and runtime.process.poll() is None:
                    try:
                        runtime.client.call("shutdown")
                    except Exception:
                        pass
            for runtime in self.modules.values():
                if runtime.process and runtime.process.poll() is None:
                    self._terminate_process(runtime.process)
            if self.agent_process and self.agent_process.poll() is None:
                self._terminate_process(self.agent_process)
            self.started = False


manager = ModuleManager()
