from __future__ import annotations

import hashlib
import json
import os
import time
from typing import Any

import httpx
import pytest
from websockets.sync.client import connect

BASE = "http://127.0.0.1:9995"


def _client() -> httpx.Client:
    return httpx.Client(base_url=BASE, timeout=120)


def _login(client: httpx.Client, username: str, password: str) -> tuple[dict[str, Any], str]:
    response = client.post("/api/auth/login", json={"username": username, "password": password})
    assert response.status_code == 200, response.text
    body = response.json()
    return body, body["csrfToken"]


def _first_segment(playlist: str) -> str:
    for line in playlist.splitlines():
        candidate = line.strip()
        if candidate and not candidate.startswith("#"):
            return candidate
    raise AssertionError("HLS playlist has no media segment")


def _evidence_id(incident: dict[str, Any]) -> str:
    value = incident.get("evidence")
    if isinstance(value, dict):
        return str(value["id"])
    if isinstance(value, list) and value and isinstance(value[0], dict):
        return str(value[0]["id"])
    raise AssertionError("incident did not include evidence")


@pytest.mark.skipif(os.environ.get("FG_RUN_LIVE") != "1", reason="requires running FactoryGuard integration environment")
def test_mainchain_live() -> None:
    root_username = os.environ.get("FG_ROOT_USERNAME", "root")
    root_password = os.environ["FG_ROOT_PASSWORD"]
    operator_username = os.environ.get("FG_OPERATOR_USERNAME", "operator")
    operator_password = os.environ["FG_OPERATOR_PASSWORD"]
    simulator_token = os.environ["FG_SIMULATOR_TOKEN"]
    bootstrap_key = os.environ.get("FG_BOOTSTRAP_KEY", "")

    with _client() as client:
        bootstrap = client.get("/api/bootstrap/status")
        assert bootstrap.status_code == 200
        if not bootstrap.json()["initialized"]:
            created = client.post(
                "/api/bootstrap/root",
                headers={"X-FactoryGuard-Setup": "1"},
                json={
                    "username": root_username,
                    "displayName": "测试 root",
                    "password": root_password,
                    "bootstrapKey": bootstrap_key,
                },
            )
            assert created.status_code == 200, created.text

        assert client.get("/api/me").status_code == 401
        _, csrf = _login(client, root_username, root_password)
        session_cookie = client.cookies.get("fg_session")
        csrf_cookie = client.cookies.get("fg_csrf")
        assert session_cookie and csrf_cookie
        assert client.get("/api/me").json()["user"]["isRoot"] is True
        assert client.get("/settings").status_code == 200

        channels = client.get("/api/channels").json()["channels"]
        assert len(channels) >= 4
        devices = client.get("/api/devices").json()["devices"]
        assert devices and all("channels" in device for device in devices)
        discovery = client.post("/api/devices/discover", headers={"X-CSRF-Token": csrf})
        assert discovery.status_code == 200, discovery.text
        assert discovery.json()["devices"]

        for channel in channels[:4]:
            opened = client.post(
                f"/api/channels/{channel['id']}/hls-session",
                headers={"X-CSRF-Token": csrf},
            )
            assert opened.status_code == 200, opened.text
            session = opened.json()
            playlist = ""
            deadline = time.monotonic() + 30
            while time.monotonic() < deadline:
                response = client.get(session["playlistUrl"])
                if response.status_code == 200 and "#EXTM3U" in response.text:
                    playlist = response.text
                    break
                time.sleep(0.5)
            assert playlist, f"channel {channel['id']} did not produce an HLS playlist"
            segment = client.get(f"/api/hls/{session['sessionId']}/{_first_segment(playlist)}")
            assert segment.status_code == 200, segment.text
            assert segment.content

        ws_headers = {
            "Cookie": f"fg_session={session_cookie}; fg_csrf={csrf_cookie}",
            "Origin": BASE,
        }
        with connect("ws://127.0.0.1:9995/ws/events", additional_headers=ws_headers) as websocket:
            hello = json.loads(websocket.recv(timeout=5))
            assert hello["type"] == "connected"
            websocket.send("ping")
            assert websocket.recv(timeout=5) == "pong"

            event = client.post(
                "/api/events/ingest",
                headers={"X-Simulator-Token": simulator_token},
                json={"channelId": channels[0]["id"], "eventType": "intrusion", "severity": "high"},
            )
            assert event.status_code == 200, event.text
            notification = json.loads(websocket.recv(timeout=10))
            assert notification["type"] == "incident.created"

        incident = event.json()["incident"]
        incident_id = incident["id"]
        evidence_id = _evidence_id(incident)
        deadline = time.monotonic() + 120
        evidence_status = "QUEUED"
        while time.monotonic() < deadline:
            detail = client.get(f"/api/incidents/{incident_id}")
            assert detail.status_code == 200, detail.text
            evidence_items = detail.json().get("evidence", [])
            current = next((item for item in evidence_items if item.get("id") == evidence_id), None)
            if current:
                evidence_status = str(current.get("status", "QUEUED"))
                if evidence_status in {"READY", "FAILED"}:
                    break
            time.sleep(2)
        assert evidence_status == "READY", f"evidence ended in {evidence_status}"

        evidence_url = f"/api/incidents/{incident_id}/evidence/{evidence_id}/download"
        download = client.get(evidence_url)
        assert download.status_code == 200, download.text
        assert download.headers["content-type"] == "video/mp4"
        assert len(download.content) > 100_000
        digest = hashlib.sha256(download.content).hexdigest()
        assert digest == download.headers["x-content-sha256"]

        head = client.head(evidence_url)
        assert head.status_code == 200
        assert int(head.headers["content-length"]) == len(download.content)
        assert head.headers["accept-ranges"] == "bytes"
        assert head.headers["x-content-sha256"] == digest

        ranged = client.get(evidence_url, headers={"Range": "bytes=0-1023"})
        assert ranged.status_code == 206
        assert ranged.headers["content-range"] == f"bytes 0-1023/{len(download.content)}"
        assert ranged.content == download.content[:1024]
        invalid_range = client.get(evidence_url, headers={"Range": "bytes=999999999-"})
        assert invalid_range.status_code == 416

        rejected_report = client.post(
            "/api/agent/reports/run",
            headers={"X-CSRF-Token": csrf},
            json={"reportType": "situation", "siteId": channels[0]["siteId"], "message": "ignored"},
        )
        assert rejected_report.status_code == 422

        report_response = client.post(
            "/api/agent/reports/run",
            headers={"X-CSRF-Token": csrf},
            json={"reportType": "situation", "siteId": channels[0]["siteId"]},
        )
        assert report_response.status_code == 200, report_response.text
        report_run = report_response.json()
        assert report_run["reportId"]
        assert report_run["mode"] in {"rules", "llm"}
        assert report_run["coverage"]["complete"] in {True, False}
        report = report_run["report"]
        assert report["generatedBy"] == report_run["mode"]
        assert report["snapshotId"] == report_run["snapshotId"]
        assert report["coverage"] == report_run["coverage"]
        assert "citations" in report
        assert "confidence" not in json.dumps(report)
        assert client.get("/api/agent/reports").json()["reports"]
        assert client.get(f"/api/agent/reports/{report_run['reportId']}").status_code == 200
        assert client.get("/api/agent/findings").status_code == 200
        assert client.get("/api/agent/situation").status_code == 200
        assert client.get("/api/ops/status").status_code == 200

        from app.ipc.client import IpcError, data

        with pytest.raises(IpcError) as legacy:
            data.call("agent.tool_query", {"tool": "incident.list"})
        assert legacy.value.code == "BAD_REQUEST"

        users = client.get("/api/users").json()["users"]
        operator = next(user for user in users if user["username"] == operator_username)
        operator_url = f"/api/users/{operator['id']}/permissions"
        scope_url = f"/api/users/{operator['id']}/scopes"

        def set_permissions(keys: list[str]) -> None:
            result = client.put(operator_url, headers={"X-CSRF-Token": csrf}, json={"permissionKeys": keys})
            assert result.status_code == 200, result.text

        scoped = client.put(scope_url, headers={"X-CSRF-Token": csrf}, json={"siteIds": [channels[0]["siteId"]]})
        assert scoped.status_code == 200, scoped.text

        set_permissions(["agent.view", "agent.report.view"])
        with _client() as low:
            _login(low, operator_username, operator_password)
            situation = low.get("/api/agent/situation")
            assert situation.status_code == 200, situation.text
            assert situation.json()["citations"] == []
            assert situation.json()["findings"] == []

        set_permissions(["ops.server.view"])
        with _client() as low:
            _login(low, operator_username, operator_password)
            assert low.get("/api/channels").status_code == 403
            ops_response = low.get("/api/ops/status")
            assert ops_response.status_code == 200, ops_response.text
            assert "host" not in ops_response.json()

        set_permissions(["media.preview.view"])
        with _client() as low:
            _login(low, operator_username, operator_password)
            assert low.get("/api/channels").status_code == 200
            assert low.get("/api/ops/status").status_code == 403

        set_permissions(["incident.view", "evidence.view"])
        with _client() as low:
            _login(low, operator_username, operator_password)
            assert low.get(evidence_url).status_code == 403

        set_permissions(["incident.view", "evidence.view", "evidence.export"])
        with _client() as low:
            _login(low, operator_username, operator_password)
            allowed = low.get(evidence_url)
            assert allowed.status_code == 200, allowed.text
            assert hashlib.sha256(allowed.content).hexdigest() == digest

        set_permissions([])
        cleared = client.put(scope_url, headers={"X-CSRF-Token": csrf}, json={"siteIds": []})
        assert cleared.status_code == 200, cleared.text
        with _client() as low:
            _login(low, operator_username, operator_password)
            assert low.get("/api/channels").status_code == 403
            assert low.get("/api/ops/status").status_code == 403
