from __future__ import annotations

import ctypes
import json
import threading
import time
from collections.abc import Callable
from typing import Any

PIPE_ACCESS_DUPLEX = 0x00000003
PIPE_TYPE_BYTE = 0x00000000
PIPE_READMODE_BYTE = 0x00000000
PIPE_WAIT = 0x00000000
PIPE_REJECT_REMOTE_CLIENTS = 0x00000008
PIPE_MAX_INSTANCES = 8
PIPE_WORKERS = 4
INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
PIPE_NAME = r"\\.\pipe\factoryguard-agent"

kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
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


def _read_exact(handle: int, size: int) -> bytes:
    buffer = ctypes.create_string_buffer(size)
    offset = 0
    while offset < size:
        received = ctypes.c_uint32()
        pointer = ctypes.cast(ctypes.byref(buffer, offset), ctypes.c_void_p)
        if not kernel32.ReadFile(handle, pointer, size - offset, ctypes.byref(received), None) or received.value == 0:
            raise ConnectionError("agent pipe closed while reading")
        offset += received.value
    return buffer.raw[:size]


def _write_exact(handle: int, payload: bytes) -> None:
    buffer = ctypes.create_string_buffer(payload)
    offset = 0
    while offset < len(payload):
        sent = ctypes.c_uint32()
        pointer = ctypes.cast(ctypes.byref(buffer, offset), ctypes.c_void_p)
        if not kernel32.WriteFile(handle, pointer, len(payload) - offset, ctypes.byref(sent), None) or sent.value == 0:
            raise ConnectionError("agent pipe closed while writing")
        offset += sent.value


def _read_frame(handle: int) -> dict[str, Any]:
    size = int.from_bytes(_read_exact(handle, 4), "little")
    if size == 0 or size > 1024 * 1024:
        raise ValueError("invalid agent IPC frame")
    return json.loads(_read_exact(handle, size).decode("utf-8"))


def _write_frame(handle: int, payload: dict[str, Any]) -> None:
    raw = json.dumps(payload, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    _write_exact(handle, len(raw).to_bytes(4, "little") + raw)


def start_chat_server(handler: Callable[[dict[str, Any]], dict[str, Any]], workers: int = PIPE_WORKERS) -> list[threading.Thread]:
    handler_lock = threading.Lock()

    def serve() -> None:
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
                print(f"agent chat pipe unavailable: {ctypes.get_last_error()}", flush=True)
                time.sleep(1)
                continue
            try:
                connected = kernel32.ConnectNamedPipe(handle, None)
                if not connected:
                    connect_error = ctypes.get_last_error()
                    if connect_error != 535:
                        print(f"agent chat connect warning: {connect_error}", flush=True)
                        continue
                request = _read_frame(handle)
                if request.get("method") != "agent.query":
                    response = {"jsonrpc": "2.0", "id": request.get("id"), "result": None,
                                "error": {"code": "BAD_REQUEST", "message": "unknown agent method", "retryable": False}}
                else:
                    try:
                        with handler_lock:
                            result = handler(request.get("params") or {})
                        response = {"jsonrpc": "2.0", "id": request.get("id"), "result": result, "error": None}
                    except Exception as exc:
                        print(f"agent query handler error: {type(exc).__name__}", flush=True)
                        response = {"jsonrpc": "2.0", "id": request.get("id"), "result": None,
                                    "error": {"code": "INTERNAL", "message": type(exc).__name__, "retryable": True}}
                _write_frame(handle, response)
                kernel32.FlushFileBuffers(handle)
            except (ConnectionError, ValueError, json.JSONDecodeError) as exc:
                print(f"agent chat transport warning: {type(exc).__name__}", flush=True)
            except Exception as exc:
                print(f"agent chat server error: {type(exc).__name__}", flush=True)
            finally:
                kernel32.DisconnectNamedPipe(handle)
                kernel32.CloseHandle(handle)

    threads = []
    for index in range(max(1, workers)):
        thread = threading.Thread(target=serve, name=f"factoryguard-agent-chat-{index}", daemon=True)
        thread.start()
        threads.append(thread)
    return threads
