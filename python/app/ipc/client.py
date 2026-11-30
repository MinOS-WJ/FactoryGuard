from __future__ import annotations

import ctypes
import json
import os
import socket
import sys
import tempfile
import time
import uuid
from dataclasses import dataclass
from pathlib import Path
from typing import Any

import anyio

IS_WINDOWS = sys.platform == "win32"
GENERIC_READ = 0x80000000
GENERIC_WRITE = 0x40000000
OPEN_EXISTING = 3
INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
ERROR_PIPE_BUSY = 231
ERROR_FILE_NOT_FOUND = 2
ERROR_SEM_TIMEOUT = 121

kernel32: Any
if IS_WINDOWS:
    kernel32 = getattr(ctypes, "WinDLL")("kernel32", use_last_error=True)
    kernel32.CreateFileW.argtypes = [ctypes.c_wchar_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p]
    kernel32.CreateFileW.restype = ctypes.c_void_p
    kernel32.ReadFile.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint32, ctypes.POINTER(ctypes.c_uint32), ctypes.c_void_p]
    kernel32.ReadFile.restype = ctypes.c_int
    kernel32.WriteFile.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint32, ctypes.POINTER(ctypes.c_uint32), ctypes.c_void_p]
    kernel32.WriteFile.restype = ctypes.c_int
    kernel32.CloseHandle.argtypes = [ctypes.c_void_p]
    kernel32.CloseHandle.restype = ctypes.c_int
else:
    kernel32 = None


def local_ipc_dir() -> Path:
    configured = os.environ.get("FG_IPC_DIR")
    if configured:
        return Path(configured).expanduser().resolve()
    runtime = os.environ.get("XDG_RUNTIME_DIR")
    if runtime:
        return Path(runtime).expanduser().resolve() / "factoryguard"
    getuid = getattr(os, "getuid", lambda: 0)
    return Path(tempfile.gettempdir()).resolve() / f"factoryguard-{getuid()}"


def local_endpoint(module: str) -> str | Path:
    if IS_WINDOWS:
        return rf"\\.\pipe\factoryguard-{module}"
    return local_ipc_dir() / f"factoryguard-{module}.sock"


class IpcError(RuntimeError):
    def __init__(self, code: str, message: str, retryable: bool = False, details: dict[str, Any] | None = None):
        super().__init__(f"{code}: {message}")
        self.code = code
        self.message = message
        self.retryable = retryable
        self.details = details or {}


@dataclass(frozen=True)
class IpcResult:
    result: dict[str, Any]
    binary: bytes = b""


class PipeClient:
    def __init__(self, module: str, pipe_name: str | None = None, timeout_ms: int = 10_000):
        self.module = module
        self.endpoint = pipe_name if IS_WINDOWS and pipe_name else local_endpoint(module)
        self.timeout_ms = timeout_ms

    def _connect(self) -> Any:
        deadline = time.monotonic() + max(0.1, self.timeout_ms / 1000)
        if IS_WINDOWS:
            while True:
                handle = kernel32.CreateFileW(str(self.endpoint), GENERIC_READ | GENERIC_WRITE, 0, None, OPEN_EXISTING, 0, None)
                if handle != INVALID_HANDLE_VALUE:
                    return handle
                err = getattr(ctypes, "get_last_error")()
                if err not in (ERROR_PIPE_BUSY, ERROR_FILE_NOT_FOUND) or time.monotonic() >= deadline:
                    raise IpcError("UNAVAILABLE", f"cannot connect to {self.module} pipe ({err})", True)
                time.sleep(0.05)
        while True:
            unix_family = getattr(socket, "AF_UNIX", 1)
            client = socket.socket(unix_family, socket.SOCK_STREAM)
            try:
                client.connect(str(self.endpoint))
                return client
            except OSError as exc:
                client.close()
                if time.monotonic() >= deadline:
                    raise IpcError("UNAVAILABLE", f"cannot connect to {self.module} socket: {exc}", True) from exc
                time.sleep(0.05)

    def _close(self, connection: Any) -> None:
        if IS_WINDOWS:
            kernel32.CloseHandle(connection)
        else:
            connection.close()

    def _read_exact(self, connection: Any, size: int) -> bytes:
        chunks = bytearray()
        while len(chunks) < size:
            if IS_WINDOWS:
                buffer = ctypes.create_string_buffer(size - len(chunks))
                received = ctypes.c_uint32()
                if not kernel32.ReadFile(connection, buffer, size - len(chunks), ctypes.byref(received), None) or received.value == 0:
                    raise IpcError("UNAVAILABLE", "IPC connection closed while reading", True)
                chunks.extend(buffer.raw[:received.value])
            else:
                data = connection.recv(size - len(chunks))
                if not data:
                    raise IpcError("UNAVAILABLE", "IPC connection closed while reading", True)
                chunks.extend(data)
        return bytes(chunks)

    def _write_exact(self, connection: Any, data: bytes) -> None:
        offset = 0
        while offset < len(data):
            if IS_WINDOWS:
                buffer = ctypes.create_string_buffer(data[offset:])
                written = ctypes.c_uint32()
                if not kernel32.WriteFile(connection, buffer, len(data) - offset, ctypes.byref(written), None) or written.value == 0:
                    raise IpcError("UNAVAILABLE", "IPC connection closed while writing", True)
                offset += written.value
            else:
                written = connection.send(data[offset:])
                if written <= 0:
                    raise IpcError("UNAVAILABLE", "IPC connection closed while writing", True)
                offset += written

    def _write_frame(self, connection: Any, payload: bytes) -> None:
        if len(payload) > 1024 * 1024:
            raise IpcError("BAD_REQUEST", "IPC control frame exceeds 1 MiB")
        self._write_exact(connection, len(payload).to_bytes(4, "little") + payload)

    def _read_frame(self, connection: Any, max_size: int = 1024 * 1024) -> bytes:
        size = int.from_bytes(self._read_exact(connection, 4), "little")
        if size == 0 or size > max_size:
            raise IpcError("BAD_REQUEST", f"invalid IPC frame size {size}")
        return self._read_exact(connection, size)

    def call(self, method: str, params: dict[str, Any] | None = None, *, meta: dict[str, Any] | None = None) -> IpcResult:
        connection = self._connect()
        try:
            request = {
                "jsonrpc": "2.0",
                "id": str(uuid.uuid4()),
                "method": method,
                "params": params or {},
                "meta": {"trace_id": str(uuid.uuid4()), "schema_version": "1.0", **(meta or {})},
            }
            self._write_frame(connection, json.dumps(request, separators=(",", ":"), ensure_ascii=False).encode("utf-8"))
            response = json.loads(self._read_frame(connection).decode("utf-8"))
            error = response.get("error")
            if error:
                raise IpcError(error.get("code", "INTERNAL"), error.get("message", "IPC error"), bool(error.get("retryable")), error.get("details") or {})
            result = response.get("result") or {}
            binary = b""
            binary_length = int(result.get("binaryLength") or 0)
            if binary_length:
                binary = self._read_frame(connection, max_size=max(binary_length, 1024 * 1024))
                if len(binary) != binary_length:
                    raise IpcError("INTERNAL", "media binary frame length mismatch")
            return IpcResult(result=result, binary=binary)
        finally:
            self._close(connection)

    async def acall(self, method: str, params: dict[str, Any] | None = None, *, meta: dict[str, Any] | None = None) -> IpcResult:
        return await anyio.to_thread.run_sync(lambda: self.call(method, params, meta=meta))


agent = PipeClient("agent", timeout_ms=60_000)
data = PipeClient("data", timeout_ms=15_000)
device = PipeClient("device")
media = PipeClient("media", timeout_ms=90_000)
ops = PipeClient("ops")
