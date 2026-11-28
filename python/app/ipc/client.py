from __future__ import annotations

import ctypes
import json
import time
import uuid
from dataclasses import dataclass
from typing import Any

import anyio

GENERIC_READ = 0x80000000
GENERIC_WRITE = 0x40000000
OPEN_EXISTING = 3
INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
ERROR_PIPE_BUSY = 231
ERROR_FILE_NOT_FOUND = 2
ERROR_SEM_TIMEOUT = 121

kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
kernel32.CreateFileW.argtypes = [ctypes.c_wchar_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p]
kernel32.CreateFileW.restype = ctypes.c_void_p
kernel32.ReadFile.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint32, ctypes.POINTER(ctypes.c_uint32), ctypes.c_void_p]
kernel32.ReadFile.restype = ctypes.c_int
kernel32.WriteFile.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint32, ctypes.POINTER(ctypes.c_uint32), ctypes.c_void_p]
kernel32.WriteFile.restype = ctypes.c_int
kernel32.CloseHandle.argtypes = [ctypes.c_void_p]
kernel32.CloseHandle.restype = ctypes.c_int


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
        self.pipe_name = pipe_name or rf"\\.\pipe\factoryguard-{module}"
        self.timeout_ms = timeout_ms

    def _connect(self) -> int:
        deadline = time.monotonic() + max(0.1, self.timeout_ms / 1000)
        while True:
            handle = kernel32.CreateFileW(self.pipe_name, GENERIC_READ | GENERIC_WRITE, 0, None, OPEN_EXISTING, 0, None)
            if handle != INVALID_HANDLE_VALUE:
                return handle
            err = ctypes.get_last_error()
            if err not in (ERROR_PIPE_BUSY, ERROR_FILE_NOT_FOUND) or time.monotonic() >= deadline:
                raise IpcError("UNAVAILABLE", f"cannot connect to {self.module} pipe ({err})", True)
            time.sleep(0.05)

    @staticmethod
    def _read_exact(handle: int, size: int) -> bytes:
        buf = ctypes.create_string_buffer(size)
        offset = 0
        while offset < size:
            read = ctypes.c_uint32()
            ptr = ctypes.cast(ctypes.byref(buf, offset), ctypes.c_void_p)
            if not kernel32.ReadFile(handle, ptr, size - offset, ctypes.byref(read), None) or read.value == 0:
                raise IpcError("UNAVAILABLE", "IPC connection closed while reading", True)
            offset += read.value
        return buf.raw[:size]

    @staticmethod
    def _write_exact(handle: int, data: bytes) -> None:
        buf = ctypes.create_string_buffer(data)
        offset = 0
        while offset < len(data):
            written = ctypes.c_uint32()
            ptr = ctypes.cast(ctypes.byref(buf, offset), ctypes.c_void_p)
            if not kernel32.WriteFile(handle, ptr, len(data) - offset, ctypes.byref(written), None) or written.value == 0:
                raise IpcError("UNAVAILABLE", "IPC connection closed while writing", True)
            offset += written.value

    def _write_frame(self, handle: int, payload: bytes) -> None:
        if len(payload) > 1024 * 1024:
            raise IpcError("BAD_REQUEST", "IPC control frame exceeds 1 MiB")
        self._write_exact(handle, len(payload).to_bytes(4, "little") + payload)

    def _read_frame(self, handle: int, max_size: int = 1024 * 1024) -> bytes:
        size = int.from_bytes(self._read_exact(handle, 4), "little")
        if size == 0 or size > max_size:
            raise IpcError("BAD_REQUEST", f"invalid IPC frame size {size}")
        return self._read_exact(handle, size)

    def call(self, method: str, params: dict[str, Any] | None = None, *, meta: dict[str, Any] | None = None) -> IpcResult:
        handle = self._connect()
        try:
            request = {
                "jsonrpc": "2.0",
                "id": str(uuid.uuid4()),
                "method": method,
                "params": params or {},
                "meta": {"trace_id": str(uuid.uuid4()), "schema_version": "1.0", **(meta or {})},
            }
            self._write_frame(handle, json.dumps(request, separators=(",", ":"), ensure_ascii=False).encode("utf-8"))
            response = json.loads(self._read_frame(handle).decode("utf-8"))
            error = response.get("error")
            if error:
                raise IpcError(error.get("code", "INTERNAL"), error.get("message", "IPC error"), bool(error.get("retryable")), error.get("details") or {})
            result = response.get("result") or {}
            binary = b""
            binary_length = int(result.get("binaryLength") or 0)
            if binary_length:
                binary = self._read_frame(handle, max_size=max(binary_length, 1024 * 1024))
                if len(binary) != binary_length:
                    raise IpcError("INTERNAL", "media binary frame length mismatch")
            return IpcResult(result=result, binary=binary)
        finally:
            kernel32.CloseHandle(handle)

    async def acall(self, method: str, params: dict[str, Any] | None = None, *, meta: dict[str, Any] | None = None) -> IpcResult:
        return await anyio.to_thread.run_sync(lambda: self.call(method, params, meta=meta))


agent = PipeClient("agent", pipe_name=r"\\.\pipe\factoryguard-agent", timeout_ms=60_000)
data = PipeClient("data", timeout_ms=15_000)
device = PipeClient("device")
media = PipeClient("media", timeout_ms=90_000)
ops = PipeClient("ops")
