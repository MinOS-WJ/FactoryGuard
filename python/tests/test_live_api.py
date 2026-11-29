from __future__ import annotations

import os
import time

import httpx
import pytest

BASE = "http://127.0.0.1:9995"


def _client() -> httpx.Client:
    return httpx.Client(base_url=BASE, timeout=120)


def _login(client: httpx.Client, username: str, password: str) -> tuple[dict, str]:
    response = client.post("/api/auth/login", json={"username": username, "password": password})
    assert response.status_code == 200, response.text
    body = response.json()
    return body, body["csrfToken"]


@pytest.mark.skipif(os.environ.get("FG_RUN_LIVE") != "1", reason="requires running FactoryGuard integration environment")
def test_mainchain_live() -> None:
    root_username = os.environ.get("FG_ROOT_USERNAME", "root")
    bootstrap_key = os.environ.get("FG_BOOTSTRAP_KEY", "")
    root_password = os.environ["FG_ROOT_PASSWORD"]
    operator_password = os.environ["FG_OPERATOR_PASSWORD"]
    with _client() as client:
        bootstrap = client.get("/api/bootstrap/status")
        assert bootstrap.status_code == 200
        if not bootstrap.json()["initialized"]:
            created = client.post("/api/bootstrap/root", headers={"X-FactoryGuard-Setup": "1"},
                                  json={"username": root_username, "displayName": "测试 root", "password": root_password, "bootstrapKey": bootstrap_key})
            assert created.status_code == 200, created.text
        assert client.get("/api/me").status_code == 401
        _, csrf = _login(client, root_username, root_password)
        me = client.get("/api/me").json()
        assert me["user"]["isRoot"] is True
        settings_page = client.get("/settings")
        assert settings_page.status_code == 200
        chat = client.post("/api/agent/query", headers={"X-CSRF-Token": csrf},
                           json={"message": "当前安全态势如何？", "history": []})
        assert chat.status_code == 200, chat.text
        assert chat.json()["text"]
        assert "citations" in chat.json()
        channels = client.get("/api/channels").json()["channels"]
        assert len(channels) >= 4
        devices = client.get("/api/devices").json()["devices"]
        assert devices and all("channels" in device for device in devices)
        discovery = client.post("/api/devices/discover", headers={"X-CSRF-Token": csrf})
        assert discovery.status_code == 200, discovery.text
        assert discovery.json()["devices"]
        channel = channels[0]
        session = client.post(f"/api/channels/{channel['id']}/hls-session", headers={"X-CSRF-Token": csrf}).json()
        playlist = None
        for _ in range(20):
            response = client.get(session["playlistUrl"])
            if response.status_code == 200:
                playlist = response.text
                break
            time.sleep(1)
        assert playlist and "#EXTM3U" in playlist

        event = client.post("/api/events/ingest", headers={"X-Simulator-Token": os.environ["FG_SIMULATOR_TOKEN"]},
                            json={"channelId": channel["id"], "eventType": "intrusion", "severity": "high"})
        assert event.status_code == 200, event.text
        incident = event.json()["incident"]
        evidence_id = incident["evidence"]["id"]
        deadline = time.monotonic() + 75
        status = "QUEUED"
        while time.monotonic() < deadline:
            detail = client.get(f"/api/incidents/{incident['id']}").json()
            status = detail["evidence"][0]["status"]
            if status in {"READY", "FAILED"}:
                break
            time.sleep(2)
        assert status == "READY"
        download = client.get(f"/api/incidents/{incident['id']}/evidence/{evidence_id}/download")
        assert download.status_code == 200
        assert download.headers["content-type"] == "video/mp4"
        assert len(download.content) > 100_000

        assert client.get("/api/agent/situation").status_code == 200
        assert client.get("/api/ops/status").status_code == 200

        users = client.get("/api/users").json()["users"]
        operator = next(user for user in users if user["username"] == "operator")
        # ops.server.view does not grant media preview.
        client.put(f"/api/users/{operator['id']}/permissions", headers={"X-CSRF-Token": csrf},
                   json={"permissionKeys": ["ops.server.view"]})
        client.put(f"/api/users/{operator['id']}/scopes", headers={"X-CSRF-Token": csrf}, json={"siteIds": [channel["siteId"]]})
        with _client() as low:
            _login(low, "operator", operator_password)
            assert low.get("/api/channels").status_code == 403
            ops_response = low.get("/api/ops/status")
            assert ops_response.status_code == 200
            assert "host" not in ops_response.json()

        # evidence.view alone cannot download; evidence.export is additive.
        client.put(f"/api/users/{operator['id']}/permissions", headers={"X-CSRF-Token": csrf},
                   json={"permissionKeys": ["incident.view", "evidence.view"]})
        with _client() as low:
            _login(low, "operator", operator_password)
            evidence_url = f"/api/incidents/{incident['id']}/evidence/{evidence_id}/download"
            assert low.get(evidence_url).status_code == 403
        client.put(f"/api/users/{operator['id']}/permissions", headers={"X-CSRF-Token": csrf},
                   json={"permissionKeys": ["incident.view", "evidence.view", "evidence.export"]})
        with _client() as low:
            _login(low, "operator", operator_password)
            assert low.get(f"/api/incidents/{incident['id']}/evidence/{evidence_id}/download").status_code == 200

        # Agent tools require a short-lived module context token.
        from app.ipc.client import IpcError, data

        with pytest.raises(IpcError):
            data.call("agent.tool_query", {"tool": "incident.list"})
        client.put(f"/api/users/{operator['id']}/permissions", headers={"X-CSRF-Token": csrf}, json={"permissionKeys": []})
        client.put(f"/api/users/{operator['id']}/scopes", headers={"X-CSRF-Token": csrf}, json={"siteIds": []})
        with _client() as low:
            _login(low, "operator", operator_password)
            assert low.get("/api/channels").status_code == 403
            assert low.get("/api/ops/status").status_code == 403
        client.put(f"/api/users/{operator['id']}/permissions", headers={"X-CSRF-Token": csrf},
                   json={"permissionKeys": ["media.preview.view"]})
        client.put(f"/api/users/{operator['id']}/scopes", headers={"X-CSRF-Token": csrf}, json={"siteIds": [channel["siteId"]]})
        with _client() as low:
            _login(low, "operator", operator_password)
            assert low.get("/api/channels").status_code == 200
            assert low.get("/api/ops/status").status_code == 403
        # ops.server.view does not grant media preview.
        client.put(f"/api/users/{operator['id']}/permissions", headers={"X-CSRF-Token": csrf},
                   json={"permissionKeys": ["ops.server.view"]})
        client.put(f"/api/users/{operator['id']}/scopes", headers={"X-CSRF-Token": csrf}, json={"siteIds": [channel["siteId"]]})
        with _client() as low:
            _login(low, "operator", operator_password)
            assert low.get("/api/channels").status_code == 403
            ops_response = low.get("/api/ops/status")
            assert ops_response.status_code == 200
            assert "host" not in ops_response.json()

        # evidence.view alone cannot download; evidence.export is additive.
        client.put(f"/api/users/{operator['id']}/permissions", headers={"X-CSRF-Token": csrf},
                   json={"permissionKeys": ["incident.view", "evidence.view"]})
        with _client() as low:
            _login(low, "operator", operator_password)
            evidence_url = f"/api/incidents/{incident['id']}/evidence/{evidence_id}/download"
            assert low.get(evidence_url).status_code == 403
        client.put(f"/api/users/{operator['id']}/permissions", headers={"X-CSRF-Token": csrf},
                   json={"permissionKeys": ["incident.view", "evidence.view", "evidence.export"]})
        with _client() as low:
            _login(low, "operator", operator_password)
            assert low.get(f"/api/incidents/{incident['id']}/evidence/{evidence_id}/download").status_code == 200

        # Agent tools require a short-lived module context token.
        from app.ipc.client import IpcError, data

        with pytest.raises(IpcError):
            data.call("agent.tool_query", {"tool": "incident.list"})
        client.put(f"/api/users/{operator['id']}/permissions", headers={"X-CSRF-Token": csrf}, json={"permissionKeys": []})
        client.put(f"/api/users/{operator['id']}/scopes", headers={"X-CSRF-Token": csrf}, json={"siteIds": []})
