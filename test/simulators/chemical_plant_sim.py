#!/usr/bin/env python3
"""External FactoryGuard demo injector and signed-Ingress simulator.

The tool uses only public HTTP APIs. It never opens SQLite, never calls an
internal IPC method, never adds a product injection endpoint, and never prints
one-time Source secrets. Run it against a clean demo database; credential
rotation on an existing demo namespace is intentionally refused.
"""

from __future__ import annotations

import argparse
import hashlib
import hmac
import json
import os
import secrets
import sys
import time
from dataclasses import dataclass
from datetime import datetime, timedelta, timezone
from typing import Any
from urllib.parse import urlencode

import httpx

if __package__ in (None, ""):
    sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from simulators import demo_profile as profile


class ChemicalSimError(RuntimeError):
    """A safe, user-facing simulator error."""


@dataclass
class SourceRuntime:
    source: profile.SourceSpec
    credential_id: str
    secret: str = ""
    sequence: int = 0


def _now_utc() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def _utc_text(value: datetime) -> str:
    return value.astimezone(timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def _sign(secret: str, timestamp: str, nonce: str, source_id: str,
          credential_id: str, raw_body: bytes) -> str:
    material = b"\n".join(
        [timestamp.encode(), nonce.encode(), source_id.encode(), credential_id.encode(), raw_body]
    )
    return hmac.new(secret.encode("utf-8"), material, hashlib.sha256).hexdigest()


def _error_detail(response: httpx.Response) -> str:
    try:
        payload = response.json()
    except ValueError:
        return "non-JSON error response"
    if not isinstance(payload, dict):
        return "non-object error response"
    error = payload.get("error")
    if isinstance(error, dict):
        code = str(error.get("code") or "ERROR")
        message = str(error.get("message") or "").strip()
        return f"{code}: {message[:180]}" if message else code
    return "request rejected"


def _json_object(response: httpx.Response, label: str,
                 expected: tuple[int, ...] = (200,)) -> dict[str, Any]:
    if response.status_code not in expected:
        raise ChemicalSimError(f"{label}: HTTP {response.status_code}: {_error_detail(response)}")
    try:
        payload = response.json()
    except ValueError as exc:
        raise ChemicalSimError(f"{label}: response is not JSON") from exc
    if not isinstance(payload, dict):
        raise ChemicalSimError(f"{label}: response JSON is not an object")
    return payload


class DemoClient:
    """Thin typed wrapper over the public fg-core routes used by the demo."""

    def __init__(self, client: httpx.Client, username: str, password: str) -> None:
        self.client = client
        self.username = username
        self.password = password
        self.csrf = ""
        self.runtime: list[SourceRuntime] = []
        self.incident_id = ""
        self.history_start = ""
        self.history_end = ""

    def login(self) -> None:
        payload = _json_object(
            self.client.post("/api/auth/login", json={"username": self.username, "password": self.password}),
            "root login",
        )
        csrf = payload.get("csrfToken")
        if not isinstance(csrf, str) or not csrf:
            raise ChemicalSimError("root login did not return a CSRF token")
        self.csrf = csrf

    def _headers(self) -> dict[str, str]:
        return {"X-CSRF-Token": self.csrf}

    def _get(self, path: str, label: str) -> dict[str, Any]:
        return _json_object(self.client.get(path), label)

    def _post(self, path: str, payload: dict[str, Any], label: str,
              expected: tuple[int, ...] = (200, 201)) -> dict[str, Any]:
        return _json_object(
            self.client.post(path, headers=self._headers(), json=payload),
            label,
            expected,
        )

    def _put(self, path: str, payload: dict[str, Any], label: str,
             expected: tuple[int, ...] = (200,)) -> dict[str, Any]:
        return _json_object(
            self.client.put(path, headers=self._headers(), json=payload),
            label,
            expected,
        )

    def preflight_clean_namespace(self) -> None:
        payload = self._get("/api/sources", "list existing sources")
        existing = {
            str(item.get("sourceId"))
            for item in payload.get("sources", [])
            if isinstance(item, dict)
        }
        conflicts = sorted(existing & {source.source_id for source in profile.SOURCES})
        if conflicts:
            sample = ", ".join(conflicts[:4])
            raise ChemicalSimError(
                "demo namespace already exists "
                f"({len(conflicts)} sources, e.g. {sample}); use a clean demo data directory. "
                "The external injector refuses to rotate existing credentials."
            )

    def create_source_types(self) -> int:
        created = 0
        for source_type, manifest in profile.SOURCE_TYPES.items():
            response = self.client.post("/api/source-types", headers=self._headers(), json=manifest)
            if response.status_code == 409:
                continue
            _json_object(response, f"create source type {source_type}", (200, 201))
            created += 1
        return created

    def create_sources(self) -> list[SourceRuntime]:
        created: list[SourceRuntime] = []
        for source in profile.SOURCES:
            body = {
                "sourceId": source.source_id,
                "sourceType": source.source_type,
                "sourceTypeVersion": 1,
                "siteId": profile.SITE_ID,
                "areaId": source.area_id,
                "displayName": source.display_name,
                "metadata": {
                    "profile": profile.PROFILE_NAME,
                    "industry": source.source_type.split("_", 1)[0],
                    "zone": source.zone,
                },
                "credential": {"allowedCidrs": ["127.0.0.1/32"]},
            }
            response = self.client.post("/api/sources", headers=self._headers(), json=body)
            payload = _json_object(response, f"create source {source.source_id}", (200, 201))
            credential = payload.get("credential")
            secret = payload.get("secret")
            if (
                not isinstance(credential, dict)
                or not isinstance(credential.get("credentialId"), str)
                or not credential["credentialId"]
                or not isinstance(secret, str)
                or not secret
            ):
                raise ChemicalSimError(f"source {source.source_id} did not return a one-time credential")
            created.append(SourceRuntime(source, credential["credentialId"], secret))
        self.runtime = created
        return created

    def create_rules(self) -> int:
        created = 0
        for rule in profile.RISK_RULES:
            response = self.client.post("/api/risk-rules", headers=self._headers(), json=rule)
            if response.status_code == 409:
                continue
            _json_object(response, f"create risk rule {rule['ruleId']}", (200, 201))
            created += 1
        return created

    def apply_areas(self) -> None:
        network = profile.build_network_config()
        self._post(
            "/api/device-network/import",
            {"schemaVersion": profile.SCHEMA_VERSION, "areas": network["areas"]},
            "import demo areas",
        )

    def apply_device_network(self) -> None:
        self._post("/api/device-network/import", profile.build_network_config(), "import demo device network")
        for camera in profile.CAMERAS:
            self._put(
                f"/api/devices/{camera.device_id}",
                {
                    "name": camera.name,
                    "healthStatus": "ONLINE",
                    "channelId": camera.channel_id,
                    "channelName": camera.channel_name,
                },
                f"rename camera channel {camera.device_id}",
            )

    def _ingress_headers(self, runtime: SourceRuntime, raw_body: bytes) -> dict[str, str]:
        timestamp = str(int(time.time()))
        nonce = f"demo-nonce-{secrets.token_hex(12)}"
        return {
            "Content-Type": "application/json",
            "X-FG-Source-Id": runtime.source.source_id,
            "X-FG-Credential-Id": runtime.credential_id,
            "X-FG-Timestamp": timestamp,
            "X-FG-Nonce": nonce,
            "X-FG-Signature": _sign(
                runtime.secret, timestamp, nonce, runtime.source.source_id,
                runtime.credential_id, raw_body,
            ),
        }

    def _envelope(self, runtime: SourceRuntime, message_id: str, observed_at: str,
                  points: list[dict[str, Any]]) -> dict[str, Any]:
        runtime.sequence += 1
        return {
            "schemaVersion": "factoryguard.ingress/v1",
            "messageId": message_id,
            "messageKind": "telemetry",
            "sourceId": runtime.source.source_id,
            "sourceType": runtime.source.source_type,
            "sourceTypeVersion": 1,
            "siteId": profile.SITE_ID,
            "areaId": runtime.source.area_id,
            "observedAt": observed_at,
            "sequence": runtime.sequence,
            "payload": {"points": points},
        }

    def _send_batch(self, runtime: SourceRuntime, messages: list[dict[str, Any]]) -> None:
        batch = {"schemaVersion": "factoryguard.ingress/batch-v1", "messages": messages}
        raw = json.dumps(batch, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
        response = self.client.post(
            "/api/ingress/v1/batches",
            content=raw,
            headers=self._ingress_headers(runtime, raw),
        )
        payload = _json_object(response, f"batch ingress {runtime.source.source_id}", (200, 202))
        results = payload.get("results")
        if not isinstance(results, list) or len(results) != len(messages):
            raise ChemicalSimError(f"batch ingress {runtime.source.source_id} returned incomplete results")
        for result in results:
            item = result if isinstance(result, dict) else {}
            if item.get("status") != "ACCEPTED" or item.get("processingStatus") not in ("PROCESSED", "DUPLICATE"):
                raise ChemicalSimError(
                    f"batch ingress {runtime.source.source_id} was rejected: "
                    f"{item.get('errorCode') or 'unknown error'}"
                )

    def seed_history(self, run_id: str, count: int, step_seconds: int, scenario: str) -> int:
        if count <= 0 or not self.runtime:
            return 0
        phases = profile.history_phases(count)
        now = datetime.now(timezone.utc)
        first = now - timedelta(seconds=max(0, count - 1) * step_seconds)
        self.history_start = _utc_text(first)
        self.history_end = _utc_text(now)
        sent = 0
        for index, runtime in enumerate(self.runtime):
            messages: list[dict[str, Any]] = []
            for point_index, phase in enumerate(phases):
                observed = first + timedelta(seconds=point_index * step_seconds)
                points = profile.sample_values(runtime.source.source_id, phase, scenario)
                message_id = f"demo-{run_id}-{index:02d}-{point_index:04d}"
                messages.append(self._envelope(runtime, message_id, _utc_text(observed), points))
            self._send_batch(runtime, messages)
            sent += len(messages)
        return sent

    def seed_incident(self, run_id: str) -> str:
        payload = self._post(
            "/api/events/ingest",
            {
                "channelId": "ch-1",
                "eventType": "process_abnormal",
                "severity": "high",
                "title": "1# 反应釜疑似密封泄漏并伴随超温超压",
                "description": (
                    "1# 反应釜区域硫化氢与釜温、釜压持续上升，管廊压力和 pH 同步异常，"
                    "压缩机振动增大；东侧摄像机需要人工复核人孔及进料阀组。"
                ),
                "payload": {
                    "simulator": "chemical_plant_demo",
                    "profile": profile.PROFILE_NAME,
                    "zone": "反应釜与聚合区",
                },
                "dedupKey": f"demo:{profile.PROFILE_NAME}:{run_id}:reactor-seal-leak",
            },
            "create demo incident",
            (200,),
        )
        incident = payload.get("incident")
        if not isinstance(incident, dict) or not isinstance(incident.get("id"), str):
            raise ChemicalSimError("event ingest did not return a demo incident")
        self.incident_id = incident["id"]
        return self.incident_id

    @staticmethod
    def _summary_path() -> str:
        now = datetime.now(timezone.utc)
        query = urlencode({
            "siteId": profile.SITE_ID,
            "sourceIds": ",".join(source.source_id for source in profile.SOURCES),
            "from": _utc_text(now - timedelta(hours=1)),
            "to": _utc_text(now + timedelta(minutes=1)),
        })
        return "/api/telemetry/summary?" + query

    def _assert_no_secret_exposure(self) -> None:
        paths = [
            "/api/sources",
            "/api/topology/graph?siteId=" + profile.SITE_ID,
            self._summary_path(),
            "/api/risk-triggers?siteId=" + profile.SITE_ID + "&limit=100",
        ]
        for path in paths:
            response = self.client.get(path)
            if response.status_code != 200:
                raise ChemicalSimError(
                    f"secret exposure check for {path.split('?', 1)[0]} returned HTTP {response.status_code}"
                )
            for runtime in self.runtime:
                if runtime.secret and runtime.secret in response.text:
                    raise ChemicalSimError("a source secret appeared in a public read response")

    def _send_live_message(self, runtime: SourceRuntime, run_id: str, tick: int,
                           scenario: str) -> None:
        phase, cycle = profile.live_phase(tick)
        points = profile.sample_values(runtime.source.source_id, phase, scenario, cycle)
        message_id = f"demo-{run_id}-{runtime.source.source_id}-live-{tick:06d}"
        message = self._envelope(runtime, message_id, _now_utc(), points)
        raw = json.dumps(message, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
        response = self.client.post(
            "/api/ingress/v1/messages",
            content=raw,
            headers=self._ingress_headers(runtime, raw),
        )
        _json_object(response, f"live ingress {runtime.source.source_id}", (200, 202))

    def stream(self, run_id: str, duration: float, interval: float, scenario: str, quiet: bool) -> int:
        started = time.monotonic()
        tick = 0
        try:
            while duration <= 0 or time.monotonic() - started < duration:
                for runtime in self.runtime:
                    self._send_live_message(runtime, run_id, tick, scenario)
                tick += 1
                if not quiet:
                    phase, _ = profile.live_phase(tick - 1)
                    state = "challenge" if 5 <= phase <= 12 else "gateway-offline" if 17 <= phase <= 20 else "normal"
                    print(f"tick={tick} phase={state} sources={len(self.runtime)}", flush=True)
                time.sleep(interval)
        except KeyboardInterrupt:
            pass
        return tick

    def verify(self, expect_history: bool) -> dict[str, Any]:
        sources_payload = self._get("/api/sources", "verify sources")
        source_items = {
            str(item.get("sourceId")): item
            for item in sources_payload.get("sources", [])
            if isinstance(item, dict)
        }
        missing_sources = [source.source_id for source in profile.SOURCES if source.source_id not in source_items]
        if missing_sources:
            raise ChemicalSimError(f"demo sources are missing: {', '.join(missing_sources[:4])}")

        points = 0
        for source in profile.SOURCES:
            source_item = source_items[source.source_id]
            source_points = source_item.get("points")
            expected = len(profile.SOURCE_TYPES[source.source_type]["points"])
            if not isinstance(source_points, list) or len(source_points) != expected:
                raise ChemicalSimError(f"source {source.source_id} has an unexpected point count")
            points += expected

        source_types_payload = self._get("/api/source-types", "verify source types")
        source_type_ids = {
            str(item.get("sourceType"))
            for item in source_types_payload.get("sourceTypes", [])
            if isinstance(item, dict)
        }
        missing_types = sorted(set(profile.SOURCE_TYPES) - source_type_ids)
        if missing_types:
            raise ChemicalSimError(f"demo source types are missing: {', '.join(missing_types[:4])}")

        rules_payload = self._get("/api/risk-rules", "verify risk rules")
        rule_ids = {
            str(item.get("ruleId"))
            for item in rules_payload.get("rules", [])
            if isinstance(item, dict)
        }
        missing_rules = [str(rule["ruleId"]) for rule in profile.RISK_RULES if str(rule["ruleId"]) not in rule_ids]
        if missing_rules:
            raise ChemicalSimError(f"demo risk rules are missing: {', '.join(missing_rules[:4])}")

        graph = self._get("/api/topology/graph?siteId=" + profile.SITE_ID, "verify device network")
        nodes_value = graph.get("nodes")
        edges_value = graph.get("edges")
        nodes: list[Any] = nodes_value if isinstance(nodes_value, list) else []
        edges: list[Any] = edges_value if isinstance(edges_value, list) else []
        expected_nodes = len(profile.CAMERAS) + len(profile.SOURCES)
        if len(nodes) < expected_nodes or len(edges) < len(profile.RELATIONS):
            raise ChemicalSimError(
                f"demo device network is incomplete: {len(nodes)} nodes, {len(edges)} edges"
            )

        summary_payload = self._get(self._summary_path(), "verify telemetry summaries")
        summaries_value = summary_payload.get("summaries")
        summaries: list[Any] = summaries_value if isinstance(summaries_value, list) else []
        if expect_history and len(summaries) < profile.total_profile_points():
            raise ChemicalSimError(
                f"telemetry summary is incomplete: {len(summaries)} of {profile.total_profile_points()}"
            )

        triggers_payload = self._get(
            f"/api/risk-triggers?siteId={profile.SITE_ID}&limit=100", "verify risk triggers"
        )
        triggers_value = triggers_payload.get("triggers")
        triggers: list[Any] = triggers_value if isinstance(triggers_value, list) else []

        incidents_payload = self._get("/api/incidents", "verify incidents")
        incidents_value = incidents_payload.get("incidents")
        incidents: list[Any] = incidents_value if isinstance(incidents_value, list) else []

        return {
            "profile": profile.PROFILE_NAME,
            "siteId": profile.SITE_ID,
            "sourceTypes": len(profile.SOURCE_TYPES),
            "sources": len(profile.SOURCES),
            "points": points,
            "rules": len(profile.RISK_RULES),
            "cameraNodes": len(profile.CAMERAS),
            "nodes": len(nodes),
            "edges": len(edges),
            "telemetrySummaries": len(summaries),
            "riskTriggers": len(triggers),
            "incidents": len(incidents),
        }


def _parse_args(argv: list[str] | None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base-url", default="http://127.0.0.1:9995")
    parser.add_argument("--username", default="root")
    parser.add_argument("--password-env", default="FG_ROOT_PASSWORD")
    parser.add_argument("--duration", type=float, default=0.0, help="seconds; 0 means until Ctrl+C")
    parser.add_argument("--interval", type=float, default=1.0)
    parser.add_argument("--scenario", choices=("mixed", "normal"), default="mixed")
    parser.add_argument("--history-points", type=int, default=12)
    parser.add_argument("--history-step-seconds", type=int, default=20)
    parser.add_argument("--setup-only", action="store_true")
    parser.add_argument("--verify-only", action="store_true")
    parser.add_argument("--no-incident", action="store_true")
    parser.add_argument("--json", action="store_true")
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = _parse_args(argv)
    password = os.environ.get(str(args.password_env), "")
    if not password:
        raise ChemicalSimError(f"set {args.password_env} in the process environment")
    if args.interval <= 0:
        raise ChemicalSimError("--interval must be positive")
    if args.duration < 0:
        raise ChemicalSimError("--duration must not be negative")
    if args.history_points < 0 or args.history_points > 100:
        raise ChemicalSimError("--history-points must be between 0 and 100")
    if args.history_step_seconds < 1:
        raise ChemicalSimError("--history-step-seconds must be positive")
    if args.setup_only and args.verify_only:
        raise ChemicalSimError("--setup-only and --verify-only cannot be combined")

    run_id = f"{int(time.time())}-{secrets.token_hex(4)}"
    with httpx.Client(base_url=str(args.base_url), timeout=60.0, follow_redirects=False) as client:
        demo = DemoClient(client, str(args.username), password)
        demo.login()
        if args.verify_only:
            result = demo.verify(expect_history=args.history_points > 0)
            print(json.dumps(result, ensure_ascii=False) if args.json else
                  f"demo verified: {result['sources']} sources, {result['points']} points, "
                  f"{result['edges']} relations, {result['telemetrySummaries']} summaries")
            return 0

        demo.preflight_clean_namespace()
        created_types = demo.create_source_types()
        demo.apply_areas()
        demo.create_sources()
        created_rules = demo.create_rules()
        demo.apply_device_network()
        history = demo.seed_history(
            run_id, int(args.history_points), int(args.history_step_seconds), str(args.scenario)
        )
        incident_id = ""
        if not args.no_incident and args.scenario == "mixed":
            incident_id = demo.seed_incident(run_id)
        demo._assert_no_secret_exposure()
        result = demo.verify(expect_history=args.history_points > 0)
        result.update({
            "createdSourceTypes": created_types,
            "createdRules": created_rules,
            "historyMessages": history,
            "runId": run_id,
            "incidentId": incident_id,
        })

        if args.setup_only:
            print(json.dumps(result, ensure_ascii=False) if args.json else
                  f"demo injection complete: {result['sources']} sources, {result['points']} points, "
                  f"{result['historyMessages']} historical messages, incident={incident_id or '-'}")
            return 0

        live_ticks = demo.stream(run_id, float(args.duration), float(args.interval),
                                 str(args.scenario), bool(args.json))
        result["liveTicks"] = live_ticks
        if args.json:
            print(json.dumps(result, ensure_ascii=False))
        else:
            print(f"demo stream finished: ticks={live_ticks} sources={len(demo.runtime)}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except ChemicalSimError as exc:
        print(f"chemical plant simulator failed: {exc}", file=sys.stderr)
        raise SystemExit(1) from None
