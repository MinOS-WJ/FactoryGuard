#!/usr/bin/env python3
"""Chemical-plant multi-source simulator using only public FactoryGuard APIs.

The tool creates custom SourceTypes, Sources, one-time credentials and RiskRules
through the root HTTP API, then sends signed Ingress messages. It never opens
SQLite and never prints credential secrets.
"""

from __future__ import annotations

import argparse
import hashlib
import hmac
import json
import math
import os
import secrets
import sys
import time
from dataclasses import dataclass
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

import httpx

REPO_ROOT = Path(__file__).resolve().parents[2]
SITE_ID = "site-demo"
AREA_ID = "area-east"


class ChemicalSimError(RuntimeError):
    """A safe, user-facing simulator error."""


def _now_utc() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def _unique(prefix: str) -> str:
    return f"{prefix}-{secrets.token_hex(8)}"


def _sign(secret: str, timestamp: str, nonce: str, source_id: str,
          credential_id: str, raw_body: bytes) -> str:
    material = b"\n".join(
        [timestamp.encode(), nonce.encode(), source_id.encode(), credential_id.encode(), raw_body]
    )
    return hmac.new(secret.encode("utf-8"), material, hashlib.sha256).hexdigest()


def _json_object(response: httpx.Response, label: str,
                 expected: tuple[int, ...] = (200,)) -> dict[str, Any]:
    if response.status_code not in expected:
        raise ChemicalSimError(
            f"{label}: HTTP {response.status_code}: {response.text[:300]}"
        )
    try:
        payload = response.json()
    except ValueError as exc:
        raise ChemicalSimError(f"{label}: response is not JSON") from exc
    if not isinstance(payload, dict):
        raise ChemicalSimError(f"{label}: response JSON is not an object")
    return payload


def _numeric_point(code: str, name: str, unit: str, minimum: float, maximum: float) -> dict[str, Any]:
    return {
        "code": code,
        "displayName": name,
        "dataType": "number",
        "unit": unit,
        "minimum": minimum,
        "maximum": maximum,
    }


def _string_point(code: str, name: str, values: list[str]) -> dict[str, Any]:
    return {
        "code": code,
        "displayName": name,
        "dataType": "string",
        "maxLength": 32,
        "enumValues": values,
    }


def _integer_point(code: str, name: str, unit: str, minimum: int, maximum: int) -> dict[str, Any]:
    return {
        "code": code,
        "displayName": name,
        "dataType": "integer",
        "unit": unit,
        "minimum": minimum,
        "maximum": maximum,
    }


def _manifest(source_type: str, display_name: str, points: list[dict[str, Any]]) -> dict[str, Any]:
    return {
        "sourceType": source_type,
        "version": 1,
        "displayName": display_name,
        "capabilities": ["telemetry", "heartbeat", "status"],
        "points": points,
        "eventMappings": [],
        "defaultRules": [],
        "display": {"category": "chemical_plant", "order": 100},
        "extensions": {},
    }


SOURCE_TYPES: dict[str, dict[str, Any]] = {
    "chemical_gas_sensor": _manifest(
        "chemical_gas_sensor",
        "化工气体监测传感器",
        [
            _numeric_point("h2s_ppm", "硫化氢浓度", "ppm", 0, 100),
            _numeric_point("co_ppm", "一氧化碳浓度", "ppm", 0, 1000),
            _numeric_point("ch4_lel_pct", "甲烷爆炸下限百分比", "%LEL", 0, 100),
            _numeric_point("o2_pct", "氧气浓度", "%", 0, 25),
        ],
    ),
    "chemical_process_sensor": _manifest(
        "chemical_process_sensor",
        "化工工艺过程传感器",
        [
            _numeric_point("temperature_c", "工艺温度", "°C", -50, 500),
            _numeric_point("pressure_kpa", "工艺压力", "kPa", 0, 2000),
            _numeric_point("flow_m3h", "流量", "m3/h", 0, 10000),
            _numeric_point("level_pct", "液位", "%", 0, 100),
            _numeric_point("ph", "酸碱度", "pH", 0, 14),
        ],
    ),
    "chemical_equipment_sensor": _manifest(
        "chemical_equipment_sensor",
        "化工设备状态传感器",
        [
            _numeric_point("vibration_mm_s", "振动速度", "mm/s", 0, 100),
            _numeric_point("pump_current_a", "运行电流", "A", 0, 500),
            _numeric_point("valve_position_pct", "阀门开度", "%", 0, 100),
            _integer_point("motor_speed_rpm", "电机转速", "rpm", 0, 5000),
        ],
    ),
    "chemical_environment_sensor": _manifest(
        "chemical_environment_sensor",
        "化工环境监测传感器",
        [
            _numeric_point("humidity_pct", "环境湿度", "%", 0, 100),
            _numeric_point("ambient_temperature_c", "环境温度", "°C", -50, 100),
            _numeric_point("wind_speed_m_s", "风速", "m/s", 0, 60),
        ],
    ),
    "chemical_status_sensor": _manifest(
        "chemical_status_sensor",
        "化工网关状态传感器",
        [
            _string_point("sensor_online", "传感器在线状态", ["ONLINE", "OFFLINE", "MAINTENANCE"]),
            _numeric_point("battery_pct", "电池电量", "%", 0, 100),
            _numeric_point("signal_strength_dbm", "信号强度", "dBm", -120, 0),
            _integer_point("heartbeat", "心跳", "count", 0, 1),
        ],
    ),
}


@dataclass
class SimulatedSource:
    source_id: str
    source_type: str
    display_name: str
    zone: str
    credential_id: str = ""
    secret: str = ""
    sequence: int = 0


SOURCES: list[SimulatedSource] = [
    SimulatedSource("chem-gas-reactor-1", "chemical_gas_sensor", "反应釜区气体监测", "反应釜区"),
    SimulatedSource("chem-gas-tank-farm", "chemical_gas_sensor", "储罐区可燃气体监测", "储罐区"),
    SimulatedSource("chem-process-reactor-1", "chemical_process_sensor", "反应釜区工艺过程监测", "反应釜区"),
    SimulatedSource("chem-process-pipeline", "chemical_process_sensor", "管廊工艺管线监测", "管廊"),
    SimulatedSource("chem-equipment-compressor-1", "chemical_equipment_sensor", "压缩机房设备监测", "压缩机房"),
    SimulatedSource("chem-equipment-pump-1", "chemical_equipment_sensor", "污水处理区泵组监测", "污水处理区"),
    SimulatedSource("chem-env-loading-area", "chemical_environment_sensor", "装卸区环境监测", "装卸区"),
    SimulatedSource("chem-status-gateway-1", "chemical_status_sensor", "装卸区边缘网关状态", "装卸区"),
]


def _risk_rule(rule_id: str, incident_type: str, severity: str,
               leaves: list[dict[str, Any]]) -> dict[str, Any]:
    return {
        "ruleId": rule_id,
        "version": 1,
        "siteId": SITE_ID,
        "areaId": AREA_ID,
        "enabled": True,
        "windowSeconds": 600,
        "incidentType": incident_type,
        "severity": severity,
        "dedupWindowSeconds": 3600,
        "all": leaves,
    }


def _leaf(source_id: str, point_code: str, operator: str, threshold: float,
          sustain_seconds: int = 2) -> dict[str, Any]:
    return {
        "sourceId": source_id,
        "pointCode": point_code,
        "operator": operator,
        "threshold": threshold,
        "sustainSeconds": sustain_seconds,
        "windowSeconds": 600,
        "qualityPolicy": "GOOD",
    }


RISK_RULES: list[dict[str, Any]] = [
    _risk_rule("chem-h2s-leak", "toxic_gas_leak", "high",
               [_leaf("chem-gas-reactor-1", "h2s_ppm", "gte", 20)]),
    _risk_rule("chem-ch4-leak", "explosive_gas", "critical",
               [_leaf("chem-gas-tank-farm", "ch4_lel_pct", "gte", 25)]),
    _risk_rule("chem-reactor-temp", "thermal_runaway", "high",
               [_leaf("chem-process-reactor-1", "temperature_c", "gte", 180)]),
    _risk_rule("chem-pipeline-pressure", "overpressure", "high",
               [_leaf("chem-process-pipeline", "pressure_kpa", "gte", 1200)]),
    _risk_rule("chem-compressor-vibration", "rotating_equipment_abnormal", "high",
               [_leaf("chem-equipment-compressor-1", "vibration_mm_s", "gte", 12)]),
    _risk_rule("chem-effluent-ph", "acid_effluent", "high",
               [_leaf("chem-process-pipeline", "ph", "lte", 3)]),
    _risk_rule(
        "chem-gas-pressure-correlation",
        "toxic_overpressure",
        "critical",
        [
            _leaf("chem-gas-reactor-1", "h2s_ppm", "gte", 20),
            _leaf("chem-process-reactor-1", "pressure_kpa", "gte", 1000),
        ],
    ),
]


def _login(client: httpx.Client, username: str, password: str) -> str:
    response = client.post("/api/auth/login", json={"username": username, "password": password})
    payload = _json_object(response, "root login")
    csrf = payload.get("csrfToken")
    if not isinstance(csrf, str) or not csrf:
        raise ChemicalSimError("root login did not return a CSRF token")
    return csrf


def _seed_device_network(client: httpx.Client, headers: dict[str, str]) -> None:
    """Create a diverse device network through the public topology API.

    The demo is intentionally independent of simulator secrets: Source nodes
    reference already registered Sources, and every edge carries a business
    relation used by the AI topology reasoning path.
    """
    node_specs = [
        ("node-source-chem-gas-reactor-1", "SENSOR", "SOURCE", "chem-gas-reactor-1", "反应釜区气体监测", "反应釜区可燃/有毒气体监测"),
        ("node-source-chem-gas-tank-farm", "SENSOR", "SOURCE", "chem-gas-tank-farm", "储罐区可燃气体监测", "储罐区可燃气体监测"),
        ("node-source-chem-process-reactor-1", "SENSOR", "SOURCE", "chem-process-reactor-1", "反应釜区工艺过程监测", "反应釜温度、压力、流量、液位与 pH"),
        ("node-source-chem-process-pipeline", "SENSOR", "SOURCE", "chem-process-pipeline", "管廊工艺管线监测", "管廊工艺管线压力、流量与 pH"),
        ("node-source-chem-equipment-compressor-1", "PLC", "SOURCE", "chem-equipment-compressor-1", "压缩机房设备监测", "压缩机振动、电流与转速"),
        ("node-source-chem-equipment-pump-1", "PLC", "SOURCE", "chem-equipment-pump-1", "污水处理区泵组监测", "泵组振动、电流与阀门状态"),
        ("node-source-chem-env-loading-area", "SENSOR", "SOURCE", "chem-env-loading-area", "装卸区环境监测", "装卸区温湿度与风速"),
        ("node-source-chem-status-gateway-1", "GATEWAY", "SOURCE", "chem-status-gateway-1", "装卸区边缘网关状态", "网关供电、信号与心跳"),
    ]
    for node_id, kind, ref_type, ref_id, name, remark in node_specs:
        payload = {
            "nodeId": node_id, "siteId": SITE_ID, "areaId": AREA_ID,
            "nodeKind": kind, "refType": ref_type, "refId": ref_id,
            "displayName": name, "protocol": "factoryguard-demo",
            "previewMode": "TELEMETRY", "status": "ONLINE", "remark": remark,
        }
        response = client.post("/api/topology/nodes", headers=headers, json=payload)
        if response.status_code not in (200, 201, 409):
            _json_object(response, f"create topology node {node_id}")
    edge_specs = [
        ("edge-react-gas-process", "node-source-chem-gas-reactor-1", "node-source-chem-process-reactor-1", "PROCESS", "同一反应釜的气体与工艺过程监测，用于交叉验证"),
        ("edge-react-gas-tank", "node-source-chem-gas-reactor-1", "node-source-chem-gas-tank-farm", "PROCESS", "反应釜与储罐区气体扩散关联"),
        ("edge-process-pipeline", "node-source-chem-process-reactor-1", "node-source-chem-process-pipeline", "PROCESS", "反应釜与管廊工艺管线上下游关联"),
        ("edge-compressor-process", "node-source-chem-equipment-compressor-1", "node-source-chem-process-pipeline", "DEPENDENCY", "压缩机为管廊工艺提供输送动力"),
        ("edge-pump-process", "node-source-chem-equipment-pump-1", "node-source-chem-process-pipeline", "DEPENDENCY", "泵组与管廊工艺循环相关"),
        ("edge-loading-env", "node-source-chem-env-loading-area", "node-source-chem-status-gateway-1", "PHYSICAL", "装卸区环境监测接入边缘网关"),
        ("edge-gas-loading", "node-source-chem-gas-tank-farm", "node-source-chem-env-loading-area", "CO_LOCATED", "储罐区与装卸区共址风险关联"),
    ]
    for edge_index, (edge_id, source, target, relation, remark) in enumerate(edge_specs):
        payload = {
            "edgeId": "", "siteId": SITE_ID, "sourceNodeId": source,
            "targetNodeId": target, "relationType": relation, "direction": "UNDIRECTED", "remark": remark,
        }
        response = client.post("/api/topology/edges", headers=headers, json=payload)
        if response.status_code not in (200, 201, 409):
            _json_object(response, f"create topology edge {edge_id}")
    scenario_specs = [
        ("scenario-reactor", "反应釜工艺闭包", "#2f7d6d", "反应釜、工艺过程与气体监测构成核心工艺闭包",
         ["node-source-chem-gas-reactor-1", "node-source-chem-process-reactor-1", "node-source-chem-process-pipeline", "node-source-chem-equipment-compressor-1"]),
        ("scenario-storage", "储运装卸闭包", "#4d7c9a", "储罐区、装卸区环境与边缘网关构成储运装卸闭包",
         ["node-source-chem-gas-tank-farm", "node-source-chem-env-loading-area", "node-source-chem-status-gateway-1"]),
        ("scenario-utility", "污水处理与公用工程闭包", "#c98a2b", "泵组与污水处理工艺运行状态",
         ["node-source-chem-equipment-pump-1"]),
    ]
    for scenario_id, name, color, remark, node_ids in scenario_specs:
        scenario_payload: dict[str, Any] = {
            "siteId": SITE_ID, "areaId": AREA_ID,
            "name": name, "color": color, "remark": remark, "nodeIds": node_ids,
        }
        response = client.post("/api/scenarios", headers=headers, json=scenario_payload)
        if response.status_code not in (200, 201, 409):
            _json_object(response, f"create scenario {scenario_id}")


def _setup(client: httpx.Client, csrf: str) -> None:
    headers = {"X-CSRF-Token": csrf}
    for source_type, manifest in SOURCE_TYPES.items():
        response = client.post("/api/source-types", headers=headers, json=manifest)
        if response.status_code == 409:
            continue
        _json_object(response, f"create source type {source_type}")

    for source in SOURCES:
        body = {
            "sourceId": source.source_id,
            "sourceType": source.source_type,
            "sourceTypeVersion": 1,
            "siteId": SITE_ID,
            "areaId": AREA_ID,
            "displayName": source.display_name,
            "metadata": {
                "simulator": "chemical_plant_sim",
                "zone": source.zone,
                "vendor": "FactoryGuard Demo",
            },
            "credential": {"allowedCidrs": ["127.0.0.1/32"]},
        }
        response = client.post("/api/sources", headers=headers, json=body)
        if response.status_code == 409:
            response = client.post(
                f"/api/sources/{source.source_id}/rotate-credential",
                headers=headers,
                json={"gracePeriodSeconds": 0},
            )
        payload = _json_object(response, f"create or rotate source {source.source_id}")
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
        source.credential_id = credential["credentialId"]
        source.secret = secret

    for rule in RISK_RULES:
        response = client.post("/api/risk-rules", headers=headers, json=rule)
        if response.status_code == 409:
            continue
        _json_object(response, f"create risk rule {rule['ruleId']}")
    _seed_device_network(client, headers)


def _values_for(source_id: str, tick: int, scenario: str) -> list[dict[str, Any]]:
    anomaly = scenario == "mixed" and (tick % 24) in range(5, 13)
    recovery = scenario == "mixed" and (tick % 24) in range(13, 17)
    offline = scenario == "mixed" and (tick % 24) in range(17, 21)
    wave = math.sin(tick / 3.0)
    if source_id == "chem-gas-reactor-1":
        return [
            {"code": "h2s_ppm", "value": 28.0 + wave if anomaly else 2.2 + wave * 0.2, "unit": "ppm"},
            {"code": "co_ppm", "value": 18.0 if anomaly else 4.5, "unit": "ppm"},
            {"code": "ch4_lel_pct", "value": 12.0 if anomaly else 3.0, "unit": "%LEL"},
            {"code": "o2_pct", "value": 19.2 if anomaly else 20.8, "unit": "%"},
        ]
    if source_id == "chem-gas-tank-farm":
        return [
            {"code": "h2s_ppm", "value": 3.0 if anomaly else 1.1, "unit": "ppm"},
            {"code": "co_ppm", "value": 8.0 if anomaly else 2.0, "unit": "ppm"},
            {"code": "ch4_lel_pct", "value": 31.0 if anomaly else 4.0 + wave * 0.2, "unit": "%LEL"},
            {"code": "o2_pct", "value": 19.8 if anomaly else 20.9, "unit": "%"},
        ]
    if source_id == "chem-process-reactor-1":
        return [
            {"code": "temperature_c", "value": 192.0 if anomaly else 128.0 + wave * 2.0, "unit": "°C"},
            {"code": "pressure_kpa", "value": 1160.0 if anomaly else 640.0 + wave * 8.0, "unit": "kPa"},
            {"code": "flow_m3h", "value": 1380.0 if anomaly else 1200.0 + wave * 20.0, "unit": "m3/h"},
            {"code": "level_pct", "value": 71.0 if anomaly else 62.0 + wave, "unit": "%"},
            {"code": "ph", "value": 6.8 if anomaly else 7.1, "unit": "pH"},
        ]
    if source_id == "chem-process-pipeline":
        return [
            {"code": "temperature_c", "value": 56.0 if anomaly else 48.0 + wave, "unit": "°C"},
            {"code": "pressure_kpa", "value": 1280.0 if anomaly else 450.0 + wave * 5.0, "unit": "kPa"},
            {"code": "flow_m3h", "value": 2650.0 if anomaly else 2400.0 + wave * 30.0, "unit": "m3/h"},
            {"code": "level_pct", "value": 52.0 if anomaly else 45.0 + wave, "unit": "%"},
            {"code": "ph", "value": 2.6 if anomaly else 7.0 + wave * 0.05, "unit": "pH"},
        ]
    if source_id == "chem-equipment-compressor-1":
        return [
            {"code": "vibration_mm_s", "value": 14.5 if anomaly else 3.2 + abs(wave) * 0.3, "unit": "mm/s"},
            {"code": "pump_current_a", "value": 132.0 if anomaly else 85.0 + wave * 2.0, "unit": "A"},
            {"code": "valve_position_pct", "value": 64.0 if anomaly else 55.0, "unit": "%"},
            {"code": "motor_speed_rpm", "value": 1620 if anomaly else 1480, "unit": "rpm"},
        ]
    if source_id == "chem-equipment-pump-1":
        return [
            {"code": "vibration_mm_s", "value": 4.0 if anomaly else 2.5 + abs(wave) * 0.2, "unit": "mm/s"},
            {"code": "pump_current_a", "value": 58.0 if anomaly else 42.0 + wave, "unit": "A"},
            {"code": "valve_position_pct", "value": 72.0 if anomaly else 70.0, "unit": "%"},
            {"code": "motor_speed_rpm", "value": 1040 if anomaly else 980, "unit": "rpm"},
        ]
    if source_id == "chem-env-loading-area":
        return [
            {"code": "humidity_pct", "value": 61.0 if anomaly else 55.0 + wave, "unit": "%"},
            {"code": "ambient_temperature_c", "value": 24.0 if anomaly else 22.0 + wave * 0.3, "unit": "°C"},
            {"code": "wind_speed_m_s", "value": 1.8 if anomaly else 3.5 + abs(wave) * 0.4, "unit": "m/s"},
        ]
    if source_id == "chem-status-gateway-1":
        status = "OFFLINE" if offline else ("MAINTENANCE" if recovery else "ONLINE")
        return [
            {"code": "sensor_online", "value": status},
            {"code": "battery_pct", "value": 38.0 if offline else 92.0 - (tick % 10) * 0.1, "unit": "%"},
            {"code": "signal_strength_dbm", "value": -96.0 if offline else -68.0 + wave * 2.0, "unit": "dBm"},
            {"code": "heartbeat", "value": 0 if offline else 1, "unit": "count"},
        ]
    raise ChemicalSimError(f"unknown simulated source {source_id}")


def _send_message(client: httpx.Client, source: SimulatedSource, points: list[dict[str, Any]]) -> None:
    source.sequence += 1
    envelope = {
        "schemaVersion": "factoryguard.ingress/v1",
        "messageId": _unique(f"chem-{source.source_id}"),
        "messageKind": "telemetry",
        "sourceId": source.source_id,
        "sourceType": source.source_type,
        "sourceTypeVersion": 1,
        "siteId": SITE_ID,
        "areaId": AREA_ID,
        "observedAt": _now_utc(),
        "sequence": source.sequence,
        "payload": {"points": points},
    }
    raw = json.dumps(envelope, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    timestamp = str(int(time.time()))
    nonce = _unique("chem-nonce")
    headers = {
        "Content-Type": "application/json",
        "X-FG-Source-Id": source.source_id,
        "X-FG-Credential-Id": source.credential_id,
        "X-FG-Timestamp": timestamp,
        "X-FG-Nonce": nonce,
        "X-FG-Signature": _sign(
            source.secret, timestamp, nonce, source.source_id, source.credential_id, raw
        ),
    }
    response = client.post("/api/ingress/v1/messages", content=raw, headers=headers, timeout=20.0)
    if response.status_code not in (200, 202):
        raise ChemicalSimError(
            f"ingress for {source.source_id} failed: HTTP {response.status_code}: {response.text[:300]}"
        )


def _parse_args(argv: list[str] | None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base-url", default="http://127.0.0.1:9995")
    parser.add_argument("--username", default="root")
    parser.add_argument("--password-env", default="FG_ROOT_PASSWORD")
    parser.add_argument("--duration", type=float, default=0.0, help="seconds; 0 means until Ctrl+C")
    parser.add_argument("--interval", type=float, default=1.0)
    parser.add_argument("--scenario", choices=("mixed", "normal"), default="mixed")
    parser.add_argument("--setup-only", action="store_true")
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

    with httpx.Client(base_url=str(args.base_url), timeout=60.0, follow_redirects=False) as client:
        csrf = _login(client, str(args.username), password)
        _setup(client, csrf)
        if args.setup_only:
            if args.json:
                print(json.dumps({
                    "setup": True,
                    "sourceCount": len(SOURCES),
                    "ruleCount": len(RISK_RULES),
                    "sourceIds": [source.source_id for source in SOURCES],
                }, ensure_ascii=False))
            else:
                print(f"chemical plant simulator setup complete: {len(SOURCES)} sources, {len(RISK_RULES)} rules")
            return 0

        started = time.monotonic()
        tick = 0
        try:
            while args.duration <= 0 or time.monotonic() - started < args.duration:
                for source in SOURCES:
                    _send_message(client, source, _values_for(source.source_id, tick, str(args.scenario)))
                tick += 1
                if not args.json:
                    phase = "anomaly" if args.scenario == "mixed" and (tick % 24) in range(5, 13) else "normal"
                    print(f"tick={tick} phase={phase} sources={len(SOURCES)}", flush=True)
                time.sleep(float(args.interval))
        except KeyboardInterrupt:
            pass
        if args.json:
            print(json.dumps({
                "setup": True,
                "ticks": tick,
                "sourceCount": len(SOURCES),
                "ruleCount": len(RISK_RULES),
            }, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except ChemicalSimError as exc:
        print(f"chemical plant simulator failed: {exc}", file=sys.stderr)
        raise SystemExit(1) from None
