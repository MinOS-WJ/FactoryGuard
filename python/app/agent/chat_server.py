from __future__ import annotations

import atexit
import ctypes
import json
import os
import socket
import sys
import threading
import time
from collections.abc import Callable
from typing import Any

from app.ipc.client import local_ipc_dir

PIPE_ACCESS_DUPLEX = 0x00000003
PIPE_TYPE_BYTE = 0x00000000
PIPE_READMODE_BYTE = 0x00000000
PIPE_WAIT = 0x00000000
PIPE_REJECT_REMOTE_CLIENTS = 0x00000008
PIPE_MAX_INSTANCES = 8
PIPE_WORKERS = 4
INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
PIPE_NAME = r"\\.\pipe\factoryguard-agent"
IS_WINDOWS = sys.platform == "win32"

kernel32: Any
if IS_WINDOWS:
    kernel32 = getattr(ctypes, "WinDLL")("kernel32", use_last_error=True)
    kernel32.CreateNamedPipeW.argtypes = [ctypes.c_wchar_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p]
    kernel32.CreateNamedPipeW.restype = ctypes.c_void_p
    kernel32.ConnectNamedPipe.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
    kernel32.ConnectNamedPipe.restype = ctypes.c_int
    kernel32.DisconnectNamedPipe.argtypes = [ctypes.c_void_p]
    kernel32.DisconnectNamedPipe.restype = ctypes.c_int
    kernel32.ReadFile.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint32, ctypes.POINTER(ctypes.c_uint32), ctypes.c_void_p]
    kernel32.ReadFile.restype = ctypes.c_int
    kernel32.WriteFile.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint32, ctypes.POINTER(ctypes.c_uint32), ctypes.c_void_p]
    kernel32.WriteFile.restype = ctypes.c_int
    kernel32.FlushFileBuffers.argtypes = [ctypes.c_void_p]
    kernel32.FlushFileBuffers.restype = ctypes.c_int
    kernel32.CloseHandle.argtypes = [ctypes.c_void_p]
    kernel32.CloseHandle.restype = ctypes.c_int
else:
    kernel32 = None


def _write_frame(handle: int, payload: dict[str, Any]) -> None:
    raw = json.dumps(payload, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    data = len(raw).to_bytes(4, "little") + raw
    offset = 0
    while offset < len(data):
        sent = ctypes.c_uint32()
        buffer = ctypes.create_string_buffer(data[offset:])
        if not kernel32.WriteFile(handle, buffer, len(data) - offset, ctypes.byref(sent), None) or sent.value == 0:
            raise ConnectionError("agent pipe closed while writing")
        offset += sent.value


def _read_frame(handle: int) -> dict[str, Any]:
    raw_size = ctypes.create_string_buffer(4)
    total = 0
    while total < 4:
        received = ctypes.c_uint32()
        pointer = ctypes.cast(ctypes.byref(raw_size, total), ctypes.c_void_p)
        if not kernel32.ReadFile(handle, pointer, 4 - total, ctypes.byref(received), None) or received.value == 0:
            raise ConnectionError("agent pipe closed while reading")
        total += received.value
    size = int.from_bytes(raw_size.raw, "little")
    if size == 0 or size > 1024 * 1024:
        raise ValueError("invalid agent IPC frame")
    payload = ctypes.create_string_buffer(size)
    total = 0
    while total < size:
        received = ctypes.c_uint32()
        pointer = ctypes.cast(ctypes.byref(payload, total), ctypes.c_void_p)
        if not kernel32.ReadFile(handle, pointer, size - total, ctypes.byref(received), None) or received.value == 0:
            raise ConnectionError("agent pipe closed while reading")
        total += received.value
    return json.loads(payload.raw.decode("utf-8"))


def _respond(handler: Callable[[dict[str, Any]], dict[str, Any]], request: dict[str, Any], handler_lock: threading.Lock) -> dict[str, Any]:
    if request.get("method") != "agent.query":
        return {"jsonrpc": "2.0", "id": request.get("id"), "result": None,
                "error": {"code": "BAD_REQUEST", "message": "unknown agent method", "retryable": False}}
    try:
        with handler_lock:
            result = handler(request.get("params") or {})
        return {"jsonrpc": "2.0", "id": request.get("id"), "result": result, "error": None}
    except Exception as exc:
        print(f"agent query handler error: {type(exc).__name__}", flush=True)
        return {"jsonrpc": "2.0", "id": request.get("id"), "result": None,
                "error": {"code": "INTERNAL", "message": type(exc).__name__, "retryable": True}}


def _serve_windows(handler: Callable[[dict[str, Any]], dict[str, Any]], handler_lock: threading.Lock) -> None:
    while True:
        handle = kernel32.CreateNamedPipeW(
            PIPE_NAME,
            PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            PIPE_MAX_INSTANCES,
            1024 * 1024,
            1024 * 1024,
            5000,
            None,
        )
        if handle == INVALID_HANDLE_VALUE:
            print(f"agent chat pipe unavailable: {getattr(ctypes, 'get_last_error')()}", flush=True)
            time.sleep(1)
            continue
        try:
            connected = kernel32.ConnectNamedPipe(handle, None)
            if not connected and getattr(ctypes, "get_last_error")() != 535:
                continue
            request = _read_frame(handle)
            _write_frame(handle, _respond(handler, request, handler_lock))
            kernel32.FlushFileBuffers(handle)
        except (ConnectionError, ValueError, json.JSONDecodeError) as exc:
            print(f"agent chat transport warning: {type(exc).__name__}", flush=True)
        except Exception as exc:
            print(f"agent chat server error: {type(exc).__name__}", flush=True)
        finally:
            kernel32.DisconnectNamedPipe(handle)
            kernel32.CloseHandle(handle)


def _recv_exact(connection: socket.socket, size: int) -> bytes:
    chunks = bytearray()
    while len(chunks) < size:
        data = connection.recv(size - len(chunks))
        if not data:
            raise ConnectionError("agent socket closed while reading")
        chunks.extend(data)
    return bytes(chunks)


def _serve_socket(connection: socket.socket, handler: Callable[[dict[str, Any]], dict[str, Any]], handler_lock: threading.Lock) -> None:
    try:
        size = int.from_bytes(_recv_exact(connection, 4), "little")
        if size == 0 or size > 1024 * 1024:
            raise ValueError("invalid agent IPC frame")
        request = json.loads(_recv_exact(connection, size).decode("utf-8"))
        raw = json.dumps(_respond(handler, request, handler_lock), ensure_ascii=False, separators=(",", ":")).encode("utf-8")
        connection.sendall(len(raw).to_bytes(4, "little") + raw)
    except (ConnectionError, ValueError, json.JSONDecodeError) as exc:
        print(f"agent socket transport warning: {type(exc).__name__}", flush=True)
    except Exception as exc:
        print(f"agent socket server error: {type(exc).__name__}", flush=True)
    finally:
        connection.close()


def _start_unix_server(handler: Callable[[dict[str, Any]], dict[str, Any]], handler_lock: threading.Lock) -> list[threading.Thread]:
    runtime_dir = local_ipc_dir()
    runtime_dir.mkdir(parents=True, exist_ok=True)
    os.chmod(runtime_dir, 0o700)
    endpoint = runtime_dir / "factoryguard-agent.sock"
    if endpoint.exists():
        unix_family = getattr(socket, "AF_UNIX", 1)
        probe = socket.socket(unix_family, socket.SOCK_STREAM)
        try:
            probe.connect(str(endpoint))
        except OSError:
            endpoint.unlink(missing_ok=True)
        else:
            probe.close()
            raise RuntimeError("agent socket is already in use")
        finally:
            probe.close()
    unix_family = getattr(socket, "AF_UNIX", 1)
    server = socket.socket(unix_family, socket.SOCK_STREAM)
    server.bind(str(endpoint))
    os.chmod(endpoint, 0o600)
    server.listen(16)
    atexit.register(lambda: endpoint.unlink(missing_ok=True))

    def accept_loop() -> None:
        while True:
            connection, _ = server.accept()
            threading.Thread(target=_serve_socket, args=(connection, handler, handler_lock), daemon=True).start()

    thread = threading.Thread(target=accept_loop, name="factoryguard-agent-socket", daemon=True)
    thread.start()
    return [thread]


def start_chat_server(handler: Callable[[dict[str, Any]], dict[str, Any]], workers: int = PIPE_WORKERS) -> list[threading.Thread]:
    handler_lock = threading.Lock()
    if not IS_WINDOWS:
        return _start_unix_server(handler, handler_lock)
    threads = []
    for index in range(max(1, workers)):
        thread = threading.Thread(target=_serve_windows, args=(handler, handler_lock), name=f"factoryguard-agent-pipe-{index}", daemon=True)
        thread.start()
        threads.append(thread)
    return threads
