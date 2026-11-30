from __future__ import annotations

import json
import os
import socket
import tempfile
import time
import uuid
from dataclasses import dataclass
from pathlib import Path
from typing import Any

import anyio


def local_ipc_dir() -> Path:
    configured = os.environ.get("FG_IPC_DIR")
    if configured:
        return Path(configured).expanduser().resolve()
    runtime = os.environ.get("XDG_RUNTIME_DIR")
    if runtime:
        return Path(runtime).expanduser().resolve() / "factoryguard"
    return Path(tempfile.gettempdir()).resolve() / f"factoryguard-{os.getuid()}"


def local_endpoint(module: str) -> Path:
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


class IpcClient:
    def __init__(self, module: str, endpoint: str | Path | None = None, timeout_ms: int = 10_000):
        self.module = module
        self.endpoint = Path(endpoint) if endpoint else local_endpoint(module)
        self.timeout_ms = timeout_ms

    def _connect(self) -> socket.socket:
        deadline = time.monotonic() + max(0.1, self.timeout_ms / 1000)
        while True:
            client = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            try:
                client.connect(str(self.endpoint))
                return client
            except OSError as exc:
                client.close()
                if time.monotonic() >= deadline:
                    raise IpcError("UNAVAILABLE", f"cannot connect to {self.module} socket: {exc}", True) from exc
                time.sleep(0.05)

    @staticmethod
    def _read_exact(connection: socket.socket, size: int) -> bytes:
        chunks = bytearray()
        while len(chunks) < size:
            data = connection.recv(size - len(chunks))
            if not data:
                raise IpcError("UNAVAILABLE", "IPC connection closed while reading", True)
            chunks.extend(data)
        return bytes(chunks)

    @staticmethod
    def _write_exact(connection: socket.socket, data: bytes) -> None:
        offset = 0
        while offset < len(data):
            written = connection.send(data[offset:])
            if written <= 0:
                raise IpcError("UNAVAILABLE", "IPC connection closed while writing", True)
            offset += written

    def _write_frame(self, connection: socket.socket, payload: bytes) -> None:
        if len(payload) > 1024 * 1024:
            raise IpcError("BAD_REQUEST", "IPC control frame exceeds 1 MiB")
        self._write_exact(connection, len(payload).to_bytes(4, "little") + payload)

    def _read_frame(self, connection: socket.socket, max_size: int = 1024 * 1024) -> bytes:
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
            connection.close()

    async def acall(self, method: str, params: dict[str, Any] | None = None, *, meta: dict[str, Any] | None = None) -> IpcResult:
        return await anyio.to_thread.run_sync(lambda: self.call(method, params, meta=meta))


agent = IpcClient("agent", timeout_ms=60_000)
data = IpcClient("data", timeout_ms=15_000)
device = IpcClient("device")
media = IpcClient("media", timeout_ms=90_000)
ops = IpcClient("ops")
