from __future__ import annotations

import atexit
import json
import os
import socket
import threading
from collections.abc import Callable
from typing import Any

from app.ipc.client import local_ipc_dir

REPORT_METHOD = "agent.report.run"


def _recv_exact(connection: socket.socket, size: int) -> bytes:
    chunks = bytearray()
    while len(chunks) < size:
        data = connection.recv(size - len(chunks))
        if not data:
            raise ConnectionError("agent socket closed while reading")
        chunks.extend(data)
    return bytes(chunks)


def _respond(
    handler: Callable[[dict[str, Any]], dict[str, Any]],
    request: dict[str, Any],
    handler_lock: threading.Lock,
) -> dict[str, Any]:
    if request.get("method") != REPORT_METHOD:
        return {
            "jsonrpc": "2.0",
            "id": request.get("id"),
            "result": None,
            "error": {"code": "BAD_REQUEST", "message": "unknown agent method", "retryable": False},
        }
    try:
        with handler_lock:
            result = handler(request.get("params") or {})
        return {"jsonrpc": "2.0", "id": request.get("id"), "result": result, "error": None}
    except ValueError as exc:
        return {
            "jsonrpc": "2.0",
            "id": request.get("id"),
            "result": None,
            "error": {"code": "BAD_REQUEST", "message": str(exc), "retryable": False},
        }
    except Exception as exc:
        print(f"agent report handler error: {type(exc).__name__}", flush=True)
        return {
            "jsonrpc": "2.0",
            "id": request.get("id"),
            "result": None,
            "error": {"code": "INTERNAL", "message": type(exc).__name__, "retryable": True},
        }


def _serve_socket(
    connection: socket.socket,
    handler: Callable[[dict[str, Any]], dict[str, Any]],
    handler_lock: threading.Lock,
) -> None:
    try:
        size = int.from_bytes(_recv_exact(connection, 4), "little")
        if size == 0 or size > 1024 * 1024:
            raise ValueError("invalid agent IPC frame")
        request = json.loads(_recv_exact(connection, size).decode("utf-8"))
        raw = json.dumps(
            _respond(handler, request, handler_lock),
            ensure_ascii=False,
            separators=(",", ":"),
        ).encode("utf-8")
        connection.sendall(len(raw).to_bytes(4, "little") + raw)
    except (ConnectionError, ValueError, json.JSONDecodeError) as exc:
        print(f"agent socket transport warning: {type(exc).__name__}", flush=True)
    except Exception as exc:
        print(f"agent socket server error: {type(exc).__name__}", flush=True)
    finally:
        connection.close()


def start_report_server(handler: Callable[[dict[str, Any]], dict[str, Any]]) -> list[threading.Thread]:
    runtime_dir = local_ipc_dir()
    runtime_dir.mkdir(parents=True, exist_ok=True)
    os.chmod(runtime_dir, 0o700)
    endpoint = runtime_dir / "factoryguard-agent.sock"
    if endpoint.exists():
        probe = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            probe.connect(str(endpoint))
        except OSError:
            endpoint.unlink(missing_ok=True)
        else:
            raise RuntimeError("agent socket is already in use")
        finally:
            probe.close()
    server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    server.bind(str(endpoint))
    os.chmod(endpoint, 0o600)
    server.listen(16)
    atexit.register(lambda: endpoint.unlink(missing_ok=True))
    handler_lock = threading.Lock()

    def accept_loop() -> None:
        while True:
            connection, _ = server.accept()
            threading.Thread(
                target=_serve_socket,
                args=(connection, handler, handler_lock),
                daemon=True,
            ).start()

    thread = threading.Thread(target=accept_loop, name="factoryguard-agent-socket", daemon=True)
    thread.start()
    return [thread]
