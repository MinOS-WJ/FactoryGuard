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

IS_WINDOWS = sys.platform == "win32"
CREATE_NO_WINDOW = 0x08000000
JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE = 0x00002000
JobObjectExtendedLimitInformation = 9

if IS_WINDOWS:
    import ctypes

    kernel32 = getattr(ctypes, "WinDLL")("kernel32", use_last_error=True)
    kernel32.CreateJobObjectW.argtypes = [ctypes.c_void_p, ctypes.c_wchar_p]
    kernel32.CreateJobObjectW.restype = ctypes.c_void_p
    kernel32.SetInformationJobObject.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_void_p, ctypes.c_uint32]
    kernel32.SetInformationJobObject.restype = ctypes.c_int
    kernel32.AssignProcessToJobObject.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
    kernel32.AssignProcessToJobObject.restype = ctypes.c_int
    kernel32.CloseHandle.argtypes = [ctypes.c_void_p]
    kernel32.CloseHandle.restype = ctypes.c_int

    class IO_COUNTERS(ctypes.Structure):
        _fields_ = [
            ("ReadOperationCount", ctypes.c_ulonglong), ("WriteOperationCount", ctypes.c_ulonglong),
            ("OtherOperationCount", ctypes.c_ulonglong), ("ReadTransferCount", ctypes.c_ulonglong),
            ("WriteTransferCount", ctypes.c_ulonglong), ("OtherTransferCount", ctypes.c_ulonglong),
        ]

    class JOBOBJECT_BASIC_LIMIT_INFORMATION(ctypes.Structure):
        _fields_ = [
            ("PerProcessUserTimeLimit", ctypes.c_int64), ("PerJobUserTimeLimit", ctypes.c_int64),
            ("LimitFlags", ctypes.c_uint32), ("MinimumWorkingSetSize", ctypes.c_size_t),
            ("MaximumWorkingSetSize", ctypes.c_size_t), ("ActiveProcessLimit", ctypes.c_uint32),
            ("Affinity", ctypes.c_size_t), ("PriorityClass", ctypes.c_uint32), ("SchedulingClass", ctypes.c_uint32),
        ]

    class JOBOBJECT_EXTENDED_LIMIT_INFORMATION(ctypes.Structure):
        _fields_ = [
            ("BasicLimitInformation", JOBOBJECT_BASIC_LIMIT_INFORMATION), ("IoInfo", IO_COUNTERS),
            ("ProcessMemoryLimit", ctypes.c_size_t), ("JobMemoryLimit", ctypes.c_size_t),
            ("PeakProcessMemoryUsed", ctypes.c_size_t), ("PeakJobMemoryUsed", ctypes.c_size_t),
        ]

    class _WindowsProcessJob:
        def __init__(self) -> None:
            self.handle = kernel32.CreateJobObjectW(None, None)
            if not self.handle:
                raise OSError(getattr(ctypes, "get_last_error")(), "CreateJobObjectW failed")
            info = JOBOBJECT_EXTENDED_LIMIT_INFORMATION()
            info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
            if not kernel32.SetInformationJobObject(self.handle, JobObjectExtendedLimitInformation, ctypes.byref(info), ctypes.sizeof(info)):
                raise OSError(getattr(ctypes, "get_last_error")(), "SetInformationJobObject failed")

        def assign(self, process: subprocess.Popen[Any]) -> None:
            if not kernel32.AssignProcessToJobObject(self.handle, ctypes.c_void_p(process._handle)):  # type: ignore[attr-defined]
                raise OSError(getattr(ctypes, "get_last_error")(), f"AssignProcessToJobObject failed for pid {process.pid}")

        def close(self) -> None:
            if self.handle:
                kernel32.CloseHandle(self.handle)
                self.handle = None

else:
    class _PosixProcessJob:
        def assign(self, process: subprocess.Popen[Any]) -> None:
            return

        def close(self) -> None:
            return


@dataclass
class ModuleRuntime:
    name: str
    client: Any
    process: subprocess.Popen[Any] | None = None
    doctor: dict[str, Any] = field(default_factory=dict)
    action: str = ""


ProcessJob = _WindowsProcessJob if IS_WINDOWS else _PosixProcessJob

MODULE_SPECS: dict[str, tuple[str, list[str]]] = {
    "data": ("fg-data", []),
    "ops": ("fg-ops", []),
    "device": ("fg-device", []),
    "media": ("fg-media", ["--data-dir", str(settings.data_dir / "media")]),
}


class ModuleManager:
    def __init__(self) -> None:
        self.job = ProcessJob()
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
        options: dict[str, Any] = {}
        if IS_WINDOWS:
            options["creationflags"] = CREATE_NO_WINDOW
        else:
            options["start_new_session"] = True
        with (log_dir / f"{name}.out.log").open("ab") as stdout, (log_dir / f"{name}.err.log").open("ab") as stderr:
            proc = subprocess.Popen(argv, cwd=str(cwd), env=env, stdin=subprocess.DEVNULL,
                                    stdout=stdout, stderr=stderr, **options)
        self.job.assign(proc)
        return proc

    @staticmethod
    def _kill_process(proc: subprocess.Popen[Any]) -> None:
        if proc.poll() is not None:
            return
        if IS_WINDOWS:
            proc.kill()
            return
        try:
            killpg = getattr(os, "killpg", None)
            getpgid = getattr(os, "getpgid", None)
            if killpg and getpgid:
                killpg(getpgid(proc.pid), getattr(signal, "SIGKILL", signal.SIGTERM))
        except ProcessLookupError:
            return

    def _terminate_process(self, proc: subprocess.Popen[Any], timeout: float = 4) -> None:
        if proc.poll() is not None:
            return
        if IS_WINDOWS:
            proc.terminate()
        else:
            try:
                killpg = getattr(os, "killpg", None)
                getpgid = getattr(os, "getpgid", None)
                if killpg and getpgid:
                    killpg(getpgid(proc.pid), getattr(signal, "SIGTERM", 15))
            except ProcessLookupError:
                return
        try:
            proc.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            self._kill_process(proc)
            proc.wait(timeout=3)

    def _start_cpp(self, name: str) -> None:
        exe_name, extra = MODULE_SPECS[name]
        binary_name = f"{exe_name}.exe" if IS_WINDOWS else exe_name
        exe = settings.build_dir / exe_name / binary_name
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
                self.job.close()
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
            self.job.close()


manager = ModuleManager()
