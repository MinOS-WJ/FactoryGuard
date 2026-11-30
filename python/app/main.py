from __future__ import annotations

import asyncio
import contextlib
import copy
import json
import os
import secrets
import time
import uuid
from collections import defaultdict, deque
from contextlib import asynccontextmanager
from typing import Any, Literal
from urllib.parse import urlparse

import httpx
from fastapi import Depends, FastAPI, HTTPException, Request, WebSocket, WebSocketDisconnect
from fastapi.responses import FileResponse, Response
from fastapi.staticfiles import StaticFiles
from pydantic import BaseModel, ConfigDict, Field

from app.config import settings
from app.ipc.client import IpcError, data, device, media, ops
from app.ipc.client import agent as agent_client
from app.network.security import LlmError, call_llm, verify_hmac
from app.services.manager import manager

HLS_SESSIONS: dict[str, dict[str, Any]] = {}
HLS_LOCK = asyncio.Lock()
WS_CLIENTS: set[WebSocket] = set()
OPS_TASK: asyncio.Task[Any] | None = None
OUTBOX_TASK: asyncio.Task[Any] | None = None
ROOT_ACTOR = "user-root"
LOGIN_FAILURES: dict[str, deque[float]] = defaultdict(deque)
TITLE_BY_EVENT = {"intrusion": "区域入侵", "line_crossing": "越界告警", "motion": "画面活动", "tamper": "视频遮挡", "fire": "火情告警", "offline": "设备离线", "manual": "人工上报"}


def _http_error(exc: IpcError) -> HTTPException:
    status = {"BAD_REQUEST": 400, "UNAUTHORIZED": 401, "FORBIDDEN": 403, "NOT_FOUND": 404,
              "CONFLICT": 409, "RATE_LIMITED": 429, "TIMEOUT": 504, "UNAVAILABLE": 503}.get(exc.code, 500)
    return HTTPException(status_code=status, detail={"code": exc.code, "message": exc.message, "retryable": exc.retryable})


async def _current_user(request: Request) -> dict[str, Any]:
    token = request.cookies.get("fg_session")
    if not token:
        raise HTTPException(status_code=401, detail={"code": "UNAUTHORIZED", "message": "login required"})
    try:
        return (await data.acall("auth.validate", {"token": token})).result
    except IpcError as exc:
        raise _http_error(exc) from exc


def _check_csrf(request: Request) -> None:
    cookie = request.cookies.get("fg_csrf", "")
    header = request.headers.get("X-CSRF-Token", "")
    if not cookie or not header or cookie != header:
        raise HTTPException(status_code=403, detail={"code": "FORBIDDEN", "message": "CSRF validation failed"})


def _has_permission(ctx: dict[str, Any], key: str) -> bool:
    return bool(ctx.get("user", {}).get("isRoot")) or key in ctx.get("permissions", [])


async def _require(ctx: dict[str, Any], key: str, site_id: str | None = None) -> None:
    denied = not _has_permission(ctx, key) or bool(site_id and site_id not in ctx.get("siteIds", []))
    if denied:
        with contextlib.suppress(Exception):
            await data.acall("audit.append", {
                "requesterUserId": ctx["user"]["id"], "action": "AUTHZ_DENIED",
                "resourceType": "PERMISSION", "resourceId": key, "result": "DENIED",
                "detail": f"site={site_id or '-'}",
            })
        raise HTTPException(status_code=403, detail={"code": "FORBIDDEN", "message": "permission denied"})


def _agent_fact_prefix(value: Any) -> str:
    return str(value).split(":", 1)[0] if isinstance(value, str) and ":" in value else ""


def _redact_agent_report(ctx: dict[str, Any], report: dict[str, Any]) -> dict[str, Any]:
    safe = copy.deepcopy(report)
    allowed_prefixes: set[str] = set()
    if _has_permission(ctx, "incident.view"):
        allowed_prefixes.add("incident")
    if _has_permission(ctx, "evidence.view"):
        allowed_prefixes.add("evidence")
    if _has_permission(ctx, "ops.server.view"):
        allowed_prefixes.add("ops")
    if _has_permission(ctx, "device.view"):
        allowed_prefixes.add("device")
    if _has_permission(ctx, "media.preview.view") or _has_permission(ctx, "media.playback.view"):
        allowed_prefixes.add("media")

    citations = safe.get("citations", [])
    if isinstance(citations, list):
        safe["citations"] = [
            citation
            for citation in citations
            if isinstance(citation, dict) and _agent_fact_prefix(citation.get("factId")) in allowed_prefixes
        ]

    # Summary text can combine facts from several sources. Until reports carry
    # source-level visibility metadata, mask it unless the viewer can read the
    # two principal fact families used by the deterministic report.
    if "summary" in safe and not (
        _has_permission(ctx, "incident.view") and _has_permission(ctx, "ops.server.view")
    ):
        safe["summary"] = "该报告引用当前账号无权查看的业务事实，已按查看者权限脱敏。"
        safe["findings"] = []
        safe["recommendations"] = []
    return safe


def _range_bounds(value: str, size: int) -> tuple[int, int] | None:
    if not value:
        return None
    if size <= 0 or not value.startswith("bytes=") or "," in value:
        raise ValueError("invalid range")
    spec = value.removeprefix("bytes=").strip()
    start_text, separator, end_text = spec.partition("-")
    if not separator or (not start_text and not end_text):
        raise ValueError("invalid range")
    if not start_text:
        suffix = int(end_text)
        if suffix <= 0:
            raise ValueError("invalid range")
        return max(0, size - suffix), size - 1
    start = int(start_text)
    end = int(end_text) if end_text else size - 1
    if start < 0 or start >= size or end < start:
        raise ValueError("invalid range")
    return start, min(end, size - 1)

async def _broadcast(event: dict[str, Any]) -> None:
    dead: list[WebSocket] = []
    for ws in list(WS_CLIENTS):
        try:
            await ws.send_json({"type": event.get("type", "refresh"), "timestamp": time.time()})
        except Exception:
            dead.append(ws)
    for ws in dead:
        WS_CLIENTS.discard(ws)

async def _wait_for_hls(session_id: str, timeout_seconds: float = 20.0) -> None:
    deadline = time.monotonic() + timeout_seconds
    while time.monotonic() < deadline:
        try:
            result = await media.acall("media.hls_segment", {"sessionId": session_id, "name": "index.m3u8"})
            if result.binary.startswith(b"#EXTM3U"):
                return
        except IpcError as exc:
            if exc.code != "CONFLICT":
                raise
        await asyncio.sleep(0.5)
    raise HTTPException(status_code=503, detail={"code": "UNAVAILABLE", "message": "HLS source did not become ready"})

async def _ensure_hls(channel_id: str, owner_user_id: str) -> str:
    status = (await media.acall("media.status")).result
    running = [s for s in status.get("sessions", [])
               if s.get("channelId") == channel_id and s.get("status") == "RUNNING"]
    if running:
        return running[-1]["sessionId"]
    async with HLS_LOCK:
        for s in HLS_SESSIONS.values():
            if s["channelId"] == channel_id and s.get("status") == "RUNNING" and time.time() < s["expiresAt"]:
                return s["mediaSessionId"]
    channel = (await data.acall("topology.channel.get", {"requesterUserId": ROOT_ACTOR, "channelId": channel_id})).result
    ticket = (await device.acall("device.media_ticket", {"channelId": channel_id, "sourceRef": channel.get("sourceRef", ""), "action": "preview"})).result
    opened = (await media.acall("media.hls_open", {"ticket": ticket["ticket"], "channelId": channel_id})).result
    sid = opened["sessionId"]
    await _wait_for_hls(sid)
    async with HLS_LOCK:
        HLS_SESSIONS[sid] = {"mediaSessionId": sid, "channelId": channel_id, "userId": owner_user_id,
                             "expiresAt": time.time() + 900, "createdAt": time.time()}
    return sid


async def _process_evidence(evidence_id: str, channel_id: str, occurred_at: str, hls_session_id: str, actor: str = ROOT_ACTOR) -> None:
    try:
        task = (await media.acall("media.clip_enqueue", {
            "evidenceId": evidence_id, "channelId": channel_id, "occurredAt": occurred_at,
            "preSeconds": 15, "postSeconds": 30, "sessionId": hls_session_id,
        })).result
        task_id = task["taskId"]
        deadline = time.monotonic() + 90
        while time.monotonic() < deadline:
            status = (await media.acall("media.clip_status", {"taskId": task_id})).result
            if status["status"] in {"READY", "FAILED"}:
                update = {k: v for k, v in status.items() if k != "taskId"}
                update.update({"requesterUserId": actor, "evidenceId": evidence_id})
                await data.acall("evidence.update", update)
                await _broadcast({"type": "evidence.changed", "evidenceId": evidence_id, "status": status["status"]})
                return
            await asyncio.sleep(2)
        await data.acall("evidence.update", {"requesterUserId": actor, "evidenceId": evidence_id,
                                             "status": "FAILED", "failureCode": "TIMEOUT",
                                             "failureDetail": "evidence generation exceeded 90 seconds"})
    except Exception as exc:
        with contextlib.suppress(Exception):
            await data.acall("evidence.update", {"requesterUserId": actor, "evidenceId": evidence_id,
                                                 "status": "FAILED", "failureCode": "PIPELINE_ERROR",
                                                 "failureDetail": type(exc).__name__})


async def _ops_loop() -> None:
    while True:
        try:
            snapshot = manager.doctor_snapshot()
            await ops.acall("ops.ingest_health", {"modules": snapshot})
            status = (await ops.acall("ops.status")).result
            await data.acall("ops.ingest_batch", {"metricGroup": "host", "sampledAt": status.get("sampledAt"), "payload": status})
        except Exception:
            pass
        await asyncio.sleep(5)


@asynccontextmanager
async def lifespan(app: FastAPI):
    global OPS_TASK, OUTBOX_TASK
    settings.data_dir.mkdir(parents=True, exist_ok=True)
    manager.start_all()
    OPS_TASK = asyncio.create_task(_ops_loop())
    OUTBOX_TASK = asyncio.create_task(_outbox_loop())
    try:
        yield
    finally:
        if OPS_TASK:
            OPS_TASK.cancel()
            with contextlib.suppress(asyncio.CancelledError):
                await OPS_TASK
        if OUTBOX_TASK:
            OUTBOX_TASK.cancel()
            with contextlib.suppress(asyncio.CancelledError):
                await OUTBOX_TASK
        manager.stop_all()


app = FastAPI(title="FactoryGuard 智守 3.0", version="0.1.0", lifespan=lifespan)


@app.middleware("http")
async def security_headers(request: Request, call_next):
    trace_id = request.headers.get("X-Trace-Id", str(uuid.uuid4()))
    response = await call_next(request)
    response.headers["X-Trace-Id"] = trace_id
    response.headers["X-Content-Type-Options"] = "nosniff"
    response.headers["X-Frame-Options"] = "DENY"
    response.headers["Referrer-Policy"] = "no-referrer"
    response.headers["Cache-Control"] = response.headers.get("Cache-Control", "no-store")
    return response

class LoginBody(BaseModel):
    username: str
    password: str


class BootstrapBody(BaseModel):
    username: str
    displayName: str
    password: str
    bootstrapKey: str


class ActionBody(BaseModel):
    action: str
    note: str = ""
    result: str = ""
    assigneeUserId: str = ""
    expectedVersion: int | None = None


class PermissionBody(BaseModel):
    permissionKeys: list[str] = Field(default_factory=list)


class ScopeBody(BaseModel):
    siteIds: list[str] = Field(default_factory=list)


class DeviceCandidate(BaseModel):
    externalId: str
    name: str
    protocol: str = "ONVIF"
    manufacturer: str = ""
    model: str = ""
    address: str = ""
    port: int = 0
    sourceRef: str = ""
    channelName: str = ""
    channelCode: str = "main"
    healthStatus: str = "ONLINE"


class DeviceImportBody(BaseModel):
    siteId: str
    devices: list[DeviceCandidate] = Field(default_factory=list)


class DeviceUpdateBody(BaseModel):
    name: str
    healthStatus: str = "ONLINE"
    channelId: str = ""
    channelName: str = ""


class AgentReportRunBody(BaseModel):
    model_config = ConfigDict(extra="forbid")

    reportType: Literal["situation"]
    siteId: str = Field(min_length=1, max_length=128)


class ProviderBody(BaseModel):
    providerMode: str = "responses"
    baseUrl: str = ""
    model: str = ""
    apiKey: str = ""
    timeoutSeconds: int = 45
    maxOutputTokens: int = 1200
    enabled: bool = False


@app.get("/health")
async def health() -> dict[str, Any]:
    modules = await asyncio.to_thread(manager.health)
    ready = all(m.get("status") in {"READY", "DEGRADED"} for m in modules if m.get("name") != "agent") and any(m.get("name") == "agent" and m.get("running") for m in modules)
    return {"status": "READY" if ready else "DEGRADED", "pythonPid": os.getpid(), "modules": modules, "timestamp": time.time()}


@app.get("/api/bootstrap/status")
async def bootstrap_status() -> dict[str, Any]:
    try:
        return (await data.acall("auth.bootstrap_status")).result
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.post("/api/bootstrap/root")
async def bootstrap_root(body: BootstrapBody, request: Request) -> dict[str, Any]:
    if request.headers.get("X-FactoryGuard-Setup") != "1":
        raise HTTPException(status_code=403, detail={"code": "FORBIDDEN", "message": "setup confirmation header is required"})
    try:
        return (await data.acall("auth.bootstrap_root", body.model_dump())).result
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.post("/api/auth/login")
async def login(body: LoginBody, request: Request, response: Response) -> dict[str, Any]:
    key = f"{request.client.host if request.client else 'unknown'}|{body.username.strip().lower()}"
    now_monotonic = time.monotonic()
    attempts = LOGIN_FAILURES[key]
    while attempts and now_monotonic - attempts[0] > 300:
        attempts.popleft()
    if len(attempts) >= 5:
        raise HTTPException(status_code=429, detail={"code": "RATE_LIMITED", "message": "too many login attempts", "retryable": True})
    try:
        bootstrap = (await data.acall("auth.bootstrap_status")).result
        if not bootstrap.get("initialized"):
            raise HTTPException(status_code=409, detail={"code": "CONFLICT", "message": "root initialization required"})
        result = (await data.acall("auth.login", body.model_dump())).result
        LOGIN_FAILURES.pop(key, None)
    except IpcError as exc:
        if exc.code == "UNAUTHORIZED":
            attempts.append(now_monotonic)
        raise _http_error(exc) from exc
    secure = os.environ.get("FG_COOKIE_SECURE", "false").lower() == "true"
    response.set_cookie("fg_session", result["sessionToken"], httponly=True, secure=secure, samesite="lax", max_age=43200, path="/")
    response.set_cookie("fg_csrf", result["csrfToken"], httponly=False, secure=secure, samesite="lax", max_age=43200, path="/")
    return {"user": result["user"], "permissions": result["permissions"], "siteIds": result["siteIds"],
            "authzVersion": result["authzVersion"], "csrfToken": result["csrfToken"], "expiresAt": result["expiresAt"]}


@app.post("/api/auth/logout")
async def logout(request: Request, response: Response) -> dict[str, Any]:
    _check_csrf(request)
    token = request.cookies.get("fg_session", "")
    try:
        await data.acall("auth.logout", {"token": token})
    except IpcError as exc:
        raise _http_error(exc) from exc
    response.delete_cookie("fg_session", path="/")
    response.delete_cookie("fg_csrf", path="/")
    return {"loggedOut": True}


@app.get("/api/me")
async def me(ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    return ctx


@app.get("/api/channels")
async def channels(ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    await _require(ctx, "media.preview.view")
    try:
        return (await data.acall("topology.channels", {"requesterUserId": ctx["user"]["id"]})).result
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.get("/api/devices")
async def devices(ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    await _require(ctx, "device.view")
    try:
        return (await data.acall("topology.devices", {"requesterUserId": ctx["user"]["id"]})).result
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.post("/api/devices/discover")
async def discover_devices(request: Request, ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    _check_csrf(request)
    await _require(ctx, "device.manage")
    try:
        discovered = (await device.acall("device.discover")).result
        managed = (await data.acall("topology.devices", {"requesterUserId": ctx["user"]["id"]})).result
        managed_by_external = {
            item.get("externalId"): item
            for item in managed.get("devices", [])
            if item.get("externalId")
        }
        for item in discovered.get("devices", []):
            current = managed_by_external.get(item.get("externalId"))
            item["managed"] = current is not None
            item["managedDeviceId"] = current.get("id") if current else ""
        return discovered
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.post("/api/devices/import")
async def import_devices(body: DeviceImportBody, request: Request,
                         ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    _check_csrf(request)
    await _require(ctx, "device.manage", body.siteId)
    await _require(ctx, "channel.manage", body.siteId)
    imported: list[dict[str, Any]] = []
    try:
        for item in body.devices:
            if not item.sourceRef:
                raise HTTPException(status_code=409, detail={"code": "CONFLICT", "message": "device has no media source"})
            result = (await data.acall("topology.device.upsert", {
                "requesterUserId": ctx["user"]["id"], "siteId": body.siteId,
                **item.model_dump(),
                "channelName": item.channelName or item.name,
            })).result
            imported.append(result)
        return {"imported": imported, "count": len(imported)}
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.put("/api/devices/{device_id}")
async def update_device(device_id: str, body: DeviceUpdateBody, request: Request,
                        ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    _check_csrf(request)
    await _require(ctx, "device.manage")
    try:
        return (await data.acall("topology.device.update", {
            "requesterUserId": ctx["user"]["id"], "deviceId": device_id, **body.model_dump(),
        })).result
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.post("/api/channels/{channel_id}/hls-session")
async def hls_session(channel_id: str, request: Request, ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    _check_csrf(request)
    try:
        channel = (await data.acall("topology.channel.get", {"requesterUserId": ctx["user"]["id"], "channelId": channel_id})).result
    except IpcError as exc:
        raise _http_error(exc) from exc
    await _require(ctx, "media.preview.view", channel.get("siteId"))
    if channel.get("status") == "DISABLED":
        raise HTTPException(status_code=409, detail={"code": "CONFLICT", "message": "channel is disabled"})
    ticket = (await device.acall("device.media_ticket", {"channelId": channel_id, "sourceRef": channel.get("sourceRef", ""), "action": "preview"})).result
    opened = (await media.acall("media.hls_open", {"ticket": ticket["ticket"], "channelId": channel_id})).result
    sid = opened["sessionId"]
    await _wait_for_hls(sid)
    async with HLS_LOCK:
        HLS_SESSIONS[sid] = {"mediaSessionId": sid, "channelId": channel_id, "userId": ctx["user"]["id"],
                             "expiresAt": time.time() + 900, "createdAt": time.time()}
    return {"sessionId": sid, "playlistUrl": f"/api/hls/{sid}/index.m3u8", "expiresInSeconds": 900}

@app.get("/api/hls/{session_id}/index.m3u8")
async def hls_playlist(session_id: str, request: Request) -> Response:
    ctx = await _current_user(request)
    session = HLS_SESSIONS.get(session_id)
    if not session or session["userId"] != ctx["user"]["id"] or time.time() >= session["expiresAt"]:
        raise HTTPException(status_code=404, detail={"code": "NOT_FOUND", "message": "HLS session not found"})
    try:
        result = await media.acall("media.hls_segment", {"sessionId": session_id, "name": "index.m3u8"})
        return Response(content=result.binary, media_type="application/vnd.apple.mpegurl")
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.get("/api/hls/{session_id}/{segment}")
async def hls_segment_file(session_id: str, segment: str, request: Request) -> Response:
    ctx = await _current_user(request)
    session = HLS_SESSIONS.get(session_id)
    if not session or session["userId"] != ctx["user"]["id"] or time.time() >= session["expiresAt"]:
        raise HTTPException(status_code=404, detail={"code": "NOT_FOUND", "message": "HLS session not found"})
    try:
        result = await media.acall("media.hls_segment", {"sessionId": session_id, "name": segment})
        return Response(content=result.binary, media_type="video/mp2t")
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.post("/api/events/ingest")
async def ingest_event(request: Request) -> dict[str, Any]:
    raw = await request.body()
    try:
        payload = json.loads(raw.decode("utf-8")) if raw else {}
    except json.JSONDecodeError as exc:
        raise HTTPException(status_code=400, detail={"code": "BAD_REQUEST", "message": "invalid JSON"}) from exc
    actor = ROOT_ACTOR
    simulator = request.headers.get("X-Simulator-Token", "")
    timestamp = request.headers.get("X-FG-Timestamp", "")
    signature = request.headers.get("X-FG-Signature", "")
    if signature:
        secret = ""
        try:
            secret = (await data.acall("integration.secret.get", {"requesterUserId": ROOT_ACTOR, "secretType": "webhook"})).result.get("secret", "")
        except IpcError:
            secret = os.environ.get("FG_WEBHOOK_SECRET", "")
        if not secret or not verify_hmac(raw, signature, secret, timestamp):
            raise HTTPException(status_code=401, detail={"code": "UNAUTHORIZED", "message": "invalid webhook signature"})
    elif simulator:
        if not secrets.compare_digest(simulator, settings.sim_token):
            raise HTTPException(status_code=401, detail={"code": "UNAUTHORIZED", "message": "invalid simulator token"})
    else:
        ctx = await _current_user(request)
        _check_csrf(request)
        await _require(ctx, "incident.report")
        actor = ctx["user"]["id"]
    candidate = (await device.acall("event.candidate", payload)).result
    event_params = {**candidate, "requesterUserId": actor, "payload": payload.get("payload", {}), "sourceType": payload.get("sourceType", "simulator")}
    event = (await data.acall("event.ingest", event_params)).result
    if not event.get("isNew") and payload.get("dedupKey"):
        return {"event": event, "duplicate": True}
    title = TITLE_BY_EVENT.get(candidate.get("eventType", "manual"), payload.get("title", "安全事件"))
    incident = (await data.acall("incident.create", {
        "requesterUserId": actor, "eventId": event["eventId"], "channelId": candidate["channelId"],
        "title": title, "description": payload.get("description", f"模拟事件 {candidate.get('eventType', 'manual')}"),
        "severity": candidate.get("severity", "high"), "occurredAt": candidate.get("effectiveEventTime"),
        "idempotencyKey": candidate.get("dedupKey"),
    })).result
    hls_id = await _ensure_hls(candidate["channelId"], "internal")
    await _broadcast({"type": "incident.created"})
    # Durable evidence dispatch is performed by _outbox_loop after incident.create commits.
    return {"event": event, "incident": incident, "hlsSessionId": hls_id}


@app.get("/api/incidents")
async def incidents(request: Request, status: str = "", severity: str = "",
                    ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    await _require(ctx, "incident.view")
    try:
        return (await data.acall("incident.list", {"requesterUserId": ctx["user"]["id"], "status": status,
                                                    "severity": severity, "limit": 200})).result
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.get("/api/incidents/{incident_id}")
async def incident_detail(incident_id: str, ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    await _require(ctx, "incident.view")
    try:
        return (await data.acall("incident.detail", {"requesterUserId": ctx["user"]["id"], "incidentId": incident_id})).result
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.post("/api/incidents/{incident_id}/actions")
async def incident_action(incident_id: str, body: ActionBody, request: Request,
                          ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    _check_csrf(request)
    params = {"requesterUserId": ctx["user"]["id"], "incidentId": incident_id, **body.model_dump(exclude_none=True)}
    try:
        result = (await data.acall("incident.transition", params)).result
    except IpcError as exc:
        raise _http_error(exc) from exc
    await _broadcast({"type": "incident.changed", "incidentId": incident_id, "status": result.get("status")})
    return result


@app.api_route("/api/incidents/{incident_id}/evidence/{evidence_id}/download", methods=["GET", "HEAD"])
async def evidence_download(incident_id: str, evidence_id: str, request: Request,
                            ctx: dict[str, Any] = Depends(_current_user)) -> Response:
    await _require(ctx, "evidence.view")
    await _require(ctx, "evidence.export")
    try:
        evidence = (await data.acall("evidence.lookup", {"requesterUserId": ctx["user"]["id"], "evidenceId": evidence_id})).result
        if evidence.get("incidentId") != incident_id:
            raise HTTPException(status_code=404, detail={"code": "NOT_FOUND", "message": "evidence not found"})
        headers = {
            "Content-Disposition": f'attachment; filename="{evidence_id}.mp4"',
            "X-Content-SHA256": str(evidence.get("sha256", "")),
            "Accept-Ranges": "bytes",
        }
        if request.method == "HEAD":
            headers["Content-Length"] = str(int(evidence.get("fileSize", 0)))
            return Response(content=b"", media_type="video/mp4", headers=headers)
        opened = await media.acall("media.evidence_open", {"ticket": evidence["evidenceTicket"]})
        await data.acall("audit.append", {"requesterUserId": ctx["user"]["id"], "action": "EVIDENCE_DOWNLOAD",
                                          "resourceType": "EVIDENCE", "resourceId": evidence_id, "result": "SUCCESS"})
        total = len(opened.binary)
        try:
            bounds = _range_bounds(request.headers.get("range", ""), total)
        except (TypeError, ValueError) as exc:
            raise HTTPException(status_code=416, detail={"code": "BAD_REQUEST", "message": "invalid range"},
                                headers={"Content-Range": f"bytes */{total}"}) from exc
        start, end = bounds if bounds is not None else (0, total - 1)
        body = opened.binary[start:end + 1] if total else opened.binary
        headers["Content-Length"] = str(len(body))
        if bounds is not None:
            headers["Content-Range"] = f"bytes {start}-{end}/{total}"
        return Response(content=body, media_type="video/mp4", status_code=206 if bounds is not None else 200,
                        headers=headers)
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.get("/api/users")
async def users(ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    if not ctx.get("user", {}).get("isRoot"):
        raise HTTPException(status_code=403, detail={"code": "FORBIDDEN", "message": "root only"})
    try:
        return (await data.acall("user.list", {"requesterUserId": ctx["user"]["id"]})).result
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.get("/api/permissions")
async def permissions(ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    if not ctx.get("user", {}).get("isRoot"):
        raise HTTPException(status_code=403, detail={"code": "FORBIDDEN", "message": "root only"})
    try:
        return (await data.acall("authz.catalog", {"requesterUserId": ctx["user"]["id"]})).result
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.get("/api/users/{user_id}/permissions")
async def get_user_permissions(user_id: str, ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    if not ctx.get("user", {}).get("isRoot"):
        raise HTTPException(status_code=403, detail={"code": "FORBIDDEN", "message": "root only"})
    try:
        users_result = (await data.acall("user.list", {"requesterUserId": ctx["user"]["id"]})).result
        user = next((u for u in users_result["users"] if u["id"] == user_id), None)
        if not user:
            raise HTTPException(status_code=404, detail={"code": "NOT_FOUND", "message": "user not found"})
        return user
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.put("/api/users/{user_id}/permissions")
async def set_user_permissions(user_id: str, body: PermissionBody, request: Request,
                               ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    if not ctx.get("user", {}).get("isRoot"):
        raise HTTPException(status_code=403, detail={"code": "FORBIDDEN", "message": "root only"})
    _check_csrf(request)
    try:
        return (await data.acall("user.permission.set", {"requesterUserId": ctx["user"]["id"], "userId": user_id,
                                                          "permissionKeys": body.permissionKeys})).result
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.put("/api/users/{user_id}/scopes")
async def set_user_scopes(user_id: str, body: ScopeBody, request: Request,
                          ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    if not ctx.get("user", {}).get("isRoot"):
        raise HTTPException(status_code=403, detail={"code": "FORBIDDEN", "message": "root only"})
    _check_csrf(request)
    try:
        return (await data.acall("user.scope.set", {"requesterUserId": ctx["user"]["id"], "userId": user_id,
                                                     "siteIds": body.siteIds})).result
    except IpcError as exc:
        raise _http_error(exc) from exc

@app.post("/api/agent/reports/run")
async def agent_report_run(
    body: AgentReportRunBody,
    request: Request,
    ctx: dict[str, Any] = Depends(_current_user),
) -> dict[str, Any]:
    _check_csrf(request)
    await _require(ctx, "agent.view", body.siteId)
    try:
        return (
            await agent_client.acall(
                "agent.report.run",
                {
                    "reportType": body.reportType,
                    "siteId": body.siteId,
                    "requesterUserId": ctx["user"]["id"],
                    "permissionKeys": ctx.get("permissions", []),
                    "isRoot": bool(ctx["user"].get("isRoot", False)),
                },
            )
        ).result
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.get("/api/agent/reports")
async def agent_reports(siteId: str = "", ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    await _require(ctx, "agent.report.view")
    sites = [siteId] if siteId else ctx.get("siteIds", [])
    reports: list[dict[str, Any]] = []
    for sid in sites:
        if sid not in ctx.get("siteIds", []):
            continue
        result = (await data.acall("agent.reports.list", {"siteId": sid})).result
        reports.extend(result.get("reports", []))
    reports.sort(key=lambda x: x.get("publishedAt", ""), reverse=True)
    return {"reports": [_redact_agent_report(ctx, report) for report in reports]}


@app.get("/api/agent/situation")
async def agent_situation(ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    await _require(ctx, "agent.view")
    reports: list[dict[str, Any]] = []
    for sid in ctx.get("siteIds", []):
        reports.extend((await data.acall("agent.reports.list", {"siteId": sid})).result.get("reports", []))
    if not reports:
        return {"report": None, "message": "Agent 正在生成首份态势摘要"}
    latest = max(reports, key=lambda r: r.get("publishedAt", ""))
    report = (await data.acall("agent.report.get", {"reportId": latest["id"]})).result
    return _redact_agent_report(ctx, report)


@app.get("/api/agent/reports/{report_id}")
async def agent_report_detail(report_id: str, ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    await _require(ctx, "agent.report.view")
    try:
        report = (await data.acall("agent.report.get", {"reportId": report_id})).result
        if report.get("siteId") not in ctx.get("siteIds", []):
            raise HTTPException(status_code=404, detail={"code": "NOT_FOUND", "message": "report not found"})
        return _redact_agent_report(ctx, report)
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.get("/api/agent/findings")
async def agent_findings(ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    await _require(ctx, "agent.finding.view")
    findings: list[dict[str, Any]] = []
    for sid in ctx.get("siteIds", []):
        findings.extend((await data.acall("agent.findings.list", {"siteId": sid})).result.get("findings", []))
    findings.sort(key=lambda x: x.get("createdAt", ""), reverse=True)
    if not _has_permission(ctx, "incident.view"):
        findings = [
            {
                "id": item.get("id"),
                "findingId": item.get("findingId") or item.get("id"),
                "siteId": item.get("siteId"),
                "severity": item.get("severity"),
                "type": item.get("type"),
                "status": item.get("status"),
                "title": "风险详情已脱敏",
                "detail": "需要险情查看权限",
                "factIds": [],
                "createdAt": item.get("createdAt"),
            }
            for item in findings
        ]
    return {"findings": findings}


@app.get("/api/agent/provider")
async def get_provider(ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    try:
        return (await data.acall("provider.config.get", {"requesterUserId": ctx["user"]["id"]})).result
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.put("/api/agent/provider")
async def set_provider(body: ProviderBody, request: Request, ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    _check_csrf(request)
    params = {"requesterUserId": ctx["user"]["id"], **body.model_dump()}
    try:
        return (await data.acall("provider.config.set", params)).result
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.post("/api/agent/provider/test")
async def test_provider(request: Request, ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    _check_csrf(request)
    try:
        config = (await data.acall("provider.config.get", {"requesterUserId": ctx["user"]["id"]})).result
        if not config.get("configured") or not config.get("enabled"):
            raise HTTPException(status_code=409, detail={"code": "CONFLICT", "message": "provider is not enabled"})
        secret = (await data.acall("provider.secret.get", {"requesterUserId": ctx["user"]["id"]})).result["apiKey"]
        text = await call_llm(config, secret, {"probe": "FactoryGuard provider connectivity test", "authorizedSite": "local"})
        await data.acall("audit.append", {"requesterUserId": ctx["user"]["id"], "action": "PROVIDER_TEST",
                                          "resourceType": "PROVIDER", "resourceId": "provider-default", "result": "SUCCESS"})
        return {"ok": True, "preview": text[:200]}
    except IpcError as exc:
        raise _http_error(exc) from exc
    except LlmError as exc:
        raise HTTPException(status_code=502, detail={"code": "UNAVAILABLE", "message": str(exc)}) from exc
    except httpx.HTTPError as exc:
        raise HTTPException(status_code=502, detail={"code": "UNAVAILABLE", "message": f"provider request failed: {type(exc).__name__}"}) from exc

@app.get("/api/ops/status")
async def ops_status(ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    await _require(ctx, "ops.server.view")
    try:
        result = (await ops.acall("ops.status")).result
        doctors = await asyncio.to_thread(manager.doctor_snapshot)
        if not _has_permission(ctx, "ops.server.detail"):
            result.pop("host", None)
        if not _has_permission(ctx, "ops.media.view"):
            result["mediaMetricsRestricted"] = True
        filtered = {}
        for name, doctor in doctors.items():
            filtered[name] = {"name": name, "status": doctor.get("status"), "running": True}
            if _has_permission(ctx, "ops.server.detail"):
                filtered[name].update({k: v for k, v in doctor.items() if k in {"pid", "version", "checks", "dependencies", "last_error"}})
        result["moduleDoctors"] = filtered
        return result
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.get("/api/ops/metrics")
async def ops_metrics(limit: int = 300, ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    await _require(ctx, "ops.server.view")
    if not (_has_permission(ctx, "ops.server.detail") or _has_permission(ctx, "ops.media.view")):
        raise HTTPException(status_code=403, detail={"code": "FORBIDDEN", "message": "detailed ops permission required"})
    try:
        result = (await data.acall("ops.metrics.query", {"limit": limit})).result
        if not _has_permission(ctx, "ops.server.detail"):
            for sample in result.get("samples", []):
                sample["host"] = {"restricted": True}
        return result
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.get("/api/ops/alerts")
async def ops_alerts(ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    await _require(ctx, "ops.server.view")
    await _require(ctx, "ops.alert.view")
    return {"alerts": []}


@app.post("/api/ops/alerts/{alert_id}/ack")
async def ops_alert_ack(alert_id: str, request: Request, ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    _check_csrf(request)
    await _require(ctx, "ops.server.view")
    try:
        return (await data.acall("ops.alert.ack", {"requesterUserId": ctx["user"]["id"], "alertId": alert_id})).result
    except IpcError as exc:
        raise _http_error(exc) from exc

@app.get("/api/audit")
async def audit_log(limit: int = 200, ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    await _require(ctx, "audit.view")
    try:
        return (await data.acall("audit.query", {"requesterUserId": ctx["user"]["id"], "limit": limit})).result
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.post("/api/ops/modules/{module_name}/restart")
async def restart_module(module_name: str, request: Request, ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    _check_csrf(request)
    if not ctx.get("user", {}).get("isRoot"):
        raise HTTPException(status_code=403, detail={"code": "FORBIDDEN", "message": "root only"})
    try:
        return await asyncio.to_thread(manager.restart, module_name)
    except ValueError as exc:
        raise HTTPException(status_code=404, detail={"code": "NOT_FOUND", "message": str(exc)}) from exc
    except Exception as exc:
        raise HTTPException(status_code=503, detail={"code": "UNAVAILABLE", "message": str(exc)}) from exc


@app.websocket("/ws/events")
async def websocket_events(websocket: WebSocket) -> None:
    origin = websocket.headers.get("origin", "")
    host = websocket.headers.get("host", "")
    if origin and urlparse(origin).netloc != host:
        await websocket.close(code=1008)
        return
    await websocket.accept()
    token = websocket.cookies.get("fg_session")
    if not token:
        await websocket.close(code=1008)
        return
    try:
        await data.acall("auth.validate", {"token": token})
    except Exception:
        await websocket.close(code=1008)
        return
    WS_CLIENTS.add(websocket)
    try:
        await websocket.send_json({"type": "connected", "timestamp": time.time()})
        while True:
            message = await websocket.receive_text()
            if message == "ping":
                await websocket.send_text("pong")
    except WebSocketDisconnect:
        pass
    finally:
        WS_CLIENTS.discard(websocket)


@app.get("/api/system/integrity")
async def system_integrity(ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    if not ctx.get("user", {}).get("isRoot"):
        raise HTTPException(status_code=403, detail={"code": "FORBIDDEN", "message": "root only"})
    try:
        return (await data.acall("system.integrity", {"requesterUserId": ctx["user"]["id"]})).result
    except IpcError as exc:
        raise _http_error(exc) from exc


@app.post("/api/system/backup")
async def system_backup(request: Request, ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    if not ctx.get("user", {}).get("isRoot"):
        raise HTTPException(status_code=403, detail={"code": "FORBIDDEN", "message": "root only"})
    _check_csrf(request)
    try:
        return (await data.acall("system.backup", {"requesterUserId": ctx["user"]["id"]})).result
    except IpcError as exc:
        raise _http_error(exc) from exc

@app.get("/api/sites")
async def sites(ctx: dict[str, Any] = Depends(_current_user)) -> dict[str, Any]:
    try:
        return (await data.acall("topology.sites", {"requesterUserId": ctx["user"]["id"]})).result
    except IpcError as exc:
        raise _http_error(exc) from exc
web_dist = settings.repo_root / "web" / "dist"
if web_dist.exists():
    app.mount("/assets", StaticFiles(directory=str(web_dist / "assets")), name="assets")

    @app.get("/", include_in_schema=False)
    async def index_page() -> FileResponse:
        return FileResponse(web_dist / "index.html")

    @app.get("/{full_path:path}", include_in_schema=False)
    async def spa_fallback(full_path: str) -> FileResponse:
        if full_path.startswith("api/") or full_path.startswith("ws/"):
            raise HTTPException(status_code=404)
        candidate = web_dist / full_path
        if full_path and candidate.is_file():
            return FileResponse(candidate)
        return FileResponse(web_dist / "index.html")
else:
    @app.get("/")
    async def root() -> dict[str, str]:
        return {"name": "FactoryGuard 智守 3.0", "message": "前端尚未构建，请运行 web build"}



async def _outbox_loop() -> None:
    from app.network.notify import send_email, send_webhook
    while True:
        claimed = None
        try:
            claim = (await data.acall("outbox.claim")).result
            if claim.get("claimed"):
                claimed = claim
                payload = claim.get("payload", {})
                topic = claim.get("topic")
                if topic == "evidence.render":
                    hls_id = await _ensure_hls(payload["channelId"], "internal")
                    await _process_evidence(payload["evidenceId"], payload["channelId"], payload["occurredAt"], hls_id)
                elif topic == "notification.send":
                    channel = payload.get("channel")
                    if channel == "webhook":
                        secret = ""
                        try:
                            secret_data = (await data.acall("integration.secret.get", {
                                "requesterUserId": ROOT_ACTOR, "secretType": "webhook"})).result
                            secret = secret_data.get("secret", "")
                        except IpcError:
                            secret = os.environ.get("FG_WEBHOOK_SECRET", "")
                        await send_webhook(payload["target"], payload.get("message", {}), secret)
                    elif channel == "email":
                        await asyncio.to_thread(send_email, payload["target"], payload.get("subject", "FactoryGuard"),
                                                payload.get("text", ""))
                    else:
                        raise RuntimeError(f"unsupported notification channel {channel}")
                await data.acall("outbox.complete", {"id": claim["id"], "status": "SENT"})
        except Exception as exc:
            if claimed:
                with contextlib.suppress(Exception):
                    await data.acall("outbox.complete", {"id": claimed["id"], "status": "FAILED", "error": type(exc).__name__})
        await asyncio.sleep(1)
