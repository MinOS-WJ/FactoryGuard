#!/usr/bin/env python3
"""Cross-industry multi-source simulator using only public FactoryGuard APIs.

The tool creates chemical, water, power, manufacturing and building-safety
SourceTypes, Sources, one-time credentials, RiskRules and a flat device/relationship
catalog through the root HTTP API, then sends signed Ingress messages. It never
opens SQLite and never prints credential secrets.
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
        "display": {"category": "industrial_multi_source", "order": 100},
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
    "water_network_sensor": _manifest(
        "water_network_sensor",
        "水务管网监测传感器",
        [
            _numeric_point("pressure_kpa", "管网压力", "kPa", 0, 1200),
            _numeric_point("flow_m3h", "流量", "m3/h", 0, 5000),
            _numeric_point("level_pct", "水池液位", "%", 0, 100),
            _numeric_point("residual_chlorine_mg_l", "余氯", "mg/L", 0, 5),
            _numeric_point("turbidity_ntu", "浊度", "NTU", 0, 50),
        ],
    ),
    "power_distribution_sensor": _manifest(
        "power_distribution_sensor",
        "配电能源监测传感器",
        [
            _numeric_point("voltage_kv", "电压", "kV", 0, 35),
            _numeric_point("current_a", "电流", "A", 0, 1000),
            _numeric_point("transformer_temp_c", "变压器温度", "°C", -20, 180),
            _numeric_point("power_kw", "有功功率", "kW", 0, 5000),
        ],
    ),
    "manufacturing_cell_sensor": _manifest(
        "manufacturing_cell_sensor",
        "离散制造单元传感器",
        [
            _numeric_point("spindle_temp_c", "主轴温度", "°C", -10, 200),
            _numeric_point("vibration_mm_s", "振动速度", "mm/s", 0, 50),
            _numeric_point("motor_current_a", "电机电流", "A", 0, 300),
            _numeric_point("cycle_time_s", "生产节拍", "s", 0, 600),
        ],
    ),
    "building_safety_sensor": _manifest(
        "building_safety_sensor",
        "园区环境安防传感器",
        [
            _numeric_point("temperature_c", "环境温度", "°C", -20, 80),
            _numeric_point("humidity_pct", "环境湿度", "%", 0, 100),
            _numeric_point("smoke_ppm", "烟雾浓度", "ppm", 0, 5000),
            _integer_point("door_open", "门禁开启状态", "state", 0, 1),
        ],
    ),
}


@dataclass
class SimulatedSource:
    source_id: str
    source_type: str
    display_name: str
    area_id: str
    zone: str
    credential_id: str = ""
    secret: str = ""
    sequence: int = 0


SOURCES: list[SimulatedSource] = [
    SimulatedSource("chem-gas-reactor-1", "chemical_gas_sensor", "反应釜区气体监测", "area-east", "反应釜区"),
    SimulatedSource("chem-gas-tank-farm", "chemical_gas_sensor", "储罐区可燃气体监测", "area-east", "储罐区"),
    SimulatedSource("chem-process-reactor-1", "chemical_process_sensor", "反应釜区工艺过程监测", "area-east", "反应釜区"),
    SimulatedSource("chem-process-pipeline", "chemical_process_sensor", "管廊工艺管线监测", "area-east", "管廊"),
    SimulatedSource("chem-equipment-compressor-1", "chemical_equipment_sensor", "压缩机房设备监测", "area-east", "压缩机房"),
    SimulatedSource("chem-equipment-pump-1", "chemical_equipment_sensor", "污水处理区泵组监测", "area-east", "污水处理区"),
    SimulatedSource("chem-env-loading-area", "chemical_environment_sensor", "装卸区环境监测", "area-east", "装卸区"),
    SimulatedSource("chem-status-gateway-1", "chemical_status_sensor", "装卸区边缘网关状态", "area-east", "装卸区"),
    SimulatedSource("water-intake-pump-1", "water_network_sensor", "取水泵站管网监测", "area-east", "取水泵站"),
    SimulatedSource("water-treatment-outlet-1", "water_network_sensor", "水处理出水监测", "area-east", "水处理出水"),
    SimulatedSource("power-main-transformer-1", "power_distribution_sensor", "主变压器运行监测", "area-east", "总降压站"),
    SimulatedSource("power-line-2", "power_distribution_sensor", "2# 配电线路监测", "area-east", "2# 配电室"),
    SimulatedSource("mfg-cnc-cell-1", "manufacturing_cell_sensor", "CNC 加工单元监测", "area-east", "机加车间"),
    SimulatedSource("mfg-robot-cell-1", "manufacturing_cell_sensor", "机器人焊接单元监测", "area-east", "焊接车间"),
    SimulatedSource("warehouse-env-1", "building_safety_sensor", "成品仓库环境监测", "area-east", "成品仓库"),
    SimulatedSource("parking-camera-1", "building_safety_sensor", "园区出入口安防监测", "area-east", "园区出入口"),
]

def _risk_rule(rule_id: str, incident_type: str, severity: str,
               leaves: list[dict[str, Any]], area_id: str = AREA_ID) -> dict[str, Any]:
    return {
        "ruleId": rule_id,
        "version": 1,
        "siteId": SITE_ID,
        "areaId": area_id,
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
    _risk_rule("chem-gas-pressure-correlation", "toxic_overpressure", "critical",
               [_leaf("chem-gas-reactor-1", "h2s_ppm", "gte", 20),
                _leaf("chem-process-reactor-1", "pressure_kpa", "gte", 1000)]),
    _risk_rule("water-pressure-drop", "water_supply_abnormal", "high",
               [_leaf("water-intake-pump-1", "pressure_kpa", "lte", 180),
                _leaf("water-treatment-outlet-1", "turbidity_ntu", "gte", 20)]),
    _risk_rule("water-chlorine-residual", "water_quality_excursion", "medium",
               [_leaf("water-treatment-outlet-1", "residual_chlorine_mg_l", "lte", 0.2)]),
    _risk_rule("power-transformer-overtemp", "power_equipment_overheat", "high",
               [_leaf("power-main-transformer-1", "transformer_temp_c", "gte", 105),
                _leaf("power-main-transformer-1", "current_a", "gte", 850)]),
    _risk_rule("power-line-overcurrent", "power_line_overload", "high",
               [_leaf("power-line-2", "current_a", "gte", 780), _leaf("power-line-2", "power_kw", "gte", 3800)]),
    _risk_rule("mfg-cnc-overheat", "manufacturing_equipment_abnormal", "high",
               [_leaf("mfg-cnc-cell-1", "spindle_temp_c", "gte", 150),
                _leaf("mfg-cnc-cell-1", "vibration_mm_s", "gte", 12)]),
    _risk_rule("mfg-robot-current", "manufacturing_equipment_abnormal", "medium",
               [_leaf("mfg-robot-cell-1", "motor_current_a", "gte", 220)]),
    _risk_rule("warehouse-smoke", "fire_smoke", "critical",
               [_leaf("warehouse-env-1", "smoke_ppm", "gte", 1800)]),
]

def _login(client: httpx.Client, username: str, password: str) -> str:
    response = client.post("/api/auth/login", json={"username": username, "password": password})
    payload = _json_object(response, "root login")
    csrf = payload.get("csrfToken")
    if not isinstance(csrf, str) or not csrf:
        raise ChemicalSimError("root login did not return a CSRF token")
    return csrf


def _seed_device_network(client: httpx.Client, headers: dict[str, str]) -> None:
    """Create a flat, cross-industry device/relationship catalog via public APIs."""
    node_specs = [
        ("node-source-chem-gas-reactor-1", "area-east", "SENSOR", "SOURCE", "chem-gas-reactor-1", "反应釜区气体监测", "TELEMETRY", "可燃/有毒气体监测"),
        ("node-source-chem-gas-tank-farm", "area-east", "SENSOR", "SOURCE", "chem-gas-tank-farm", "储罐区可燃气体监测", "TELEMETRY", "储罐区可燃气体监测"),
        ("node-source-chem-process-reactor-1", "area-east", "SENSOR", "SOURCE", "chem-process-reactor-1", "反应釜区工艺过程监测", "TELEMETRY", "反应釜温度、压力、流量、液位与 pH"),
        ("node-source-chem-process-pipeline", "area-east", "SENSOR", "SOURCE", "chem-process-pipeline", "管廊工艺管线监测", "TELEMETRY", "管廊工艺管线压力、流量与 pH"),
        ("node-source-chem-equipment-compressor-1", "area-east", "PLC", "SOURCE", "chem-equipment-compressor-1", "压缩机房设备监测", "TELEMETRY", "压缩机振动、电流与转速"),
        ("node-source-chem-equipment-pump-1", "area-east", "PLC", "SOURCE", "chem-equipment-pump-1", "污水处理区泵组监测", "TELEMETRY", "泵组振动、电流与阀门状态"),
        ("node-source-chem-env-loading-area", "area-east", "SENSOR", "SOURCE", "chem-env-loading-area", "装卸区环境监测", "TELEMETRY", "装卸区温湿度与风速"),
        ("node-source-chem-status-gateway-1", "area-east", "GATEWAY", "SOURCE", "chem-status-gateway-1", "装卸区边缘网关状态", "TELEMETRY", "网关供电、信号与心跳"),
        ("node-source-water-intake-pump-1", "area-east", "SENSOR", "SOURCE", "water-intake-pump-1", "取水泵站管网监测", "TELEMETRY", "取水泵站压力、流量与液位"),
        ("node-source-water-treatment-outlet-1", "area-east", "SENSOR", "SOURCE", "water-treatment-outlet-1", "水处理出水监测", "TELEMETRY", "出水余氯、浊度与流量"),
        ("node-source-power-main-transformer-1", "area-east", "EQUIPMENT", "SOURCE", "power-main-transformer-1", "主变压器运行监测", "TELEMETRY", "总降压站电压、电流、温度与功率"),
        ("node-source-power-line-2", "area-east", "EQUIPMENT", "SOURCE", "power-line-2", "2# 配电线路监测", "TELEMETRY", "2# 配电室负载与电流"),
        ("node-source-mfg-cnc-cell-1", "area-east", "EQUIPMENT", "SOURCE", "mfg-cnc-cell-1", "CNC 加工单元监测", "TELEMETRY", "机加单元主轴温度、振动与节拍"),
        ("node-source-mfg-robot-cell-1", "area-east", "EQUIPMENT", "SOURCE", "mfg-robot-cell-1", "机器人焊接单元监测", "TELEMETRY", "焊接单元电流、振动与节拍"),
        ("node-source-warehouse-env-1", "area-east", "SENSOR", "SOURCE", "warehouse-env-1", "成品仓库环境监测", "TELEMETRY", "仓库温湿度与烟雾监测"),
        ("node-source-parking-camera-1", "area-east", "CAMERA", "SOURCE", "parking-camera-1", "园区出入口安防监测", "BOTH", "出入口门禁、烟雾与环境状态"),
    ]
    for node_id, area, kind, ref_type, ref_id, name, preview, remark in node_specs:
        payload = {
            "nodeId": node_id, "siteId": SITE_ID, "areaId": area,
            "nodeKind": kind, "refType": ref_type, "refId": ref_id,
            "displayName": name, "protocol": "factoryguard-demo",
            "previewMode": preview, "status": "ONLINE", "remark": remark,
        }
        response = client.post("/api/topology/nodes", headers=headers, json=payload)
        if response.status_code not in (200, 201, 409):
            _json_object(response, f"create topology node {node_id}")
    edge_specs = [
        ("node-source-chem-gas-reactor-1", "node-source-chem-process-reactor-1", "PROCESS", "同一反应釜的气体与工艺过程监测，用于交叉验证"),
        ("node-source-chem-gas-reactor-1", "node-source-chem-gas-tank-farm", "PROCESS", "反应釜与储罐区气体扩散关联"),
        ("node-source-chem-process-reactor-1", "node-source-chem-process-pipeline", "PROCESS", "反应釜与管廊工艺管线上下游关联"),
        ("node-source-chem-equipment-compressor-1", "node-source-chem-process-pipeline", "DEPENDENCY", "压缩机为管廊工艺提供输送动力"),
        ("node-source-chem-equipment-pump-1", "node-source-chem-process-pipeline", "DEPENDENCY", "泵组与管廊工艺循环相关"),
        ("node-source-chem-env-loading-area", "node-source-chem-status-gateway-1", "PHYSICAL", "装卸区环境监测接入边缘网关"),
        ("node-source-chem-gas-tank-farm", "node-source-chem-env-loading-area", "CO_LOCATED", "储罐区与装卸区共址风险关联"),
        ("node-source-water-intake-pump-1", "node-source-water-treatment-outlet-1", "PROCESS", "取水与出水处理构成同一水务链路"),
        ("node-source-water-treatment-outlet-1", "node-source-warehouse-env-1", "DEPENDENCY", "水处理与仓库环境共用园区公用工程"),
        ("node-source-power-main-transformer-1", "node-source-power-line-2", "PHYSICAL", "总降压站向 2# 配电线路供电"),
        ("node-source-power-line-2", "node-source-mfg-cnc-cell-1", "DEPENDENCY", "配电线路为机加单元供电"),
        ("node-source-power-line-2", "node-source-mfg-robot-cell-1", "DEPENDENCY", "配电线路为焊接单元供电"),
        ("node-source-mfg-cnc-cell-1", "node-source-mfg-robot-cell-1", "PROCESS", "同一生产线的加工与焊接单元"),
        ("node-source-parking-camera-1", "node-source-warehouse-env-1", "EVIDENCE", "出入口与仓库安防监测联动"),
        ("node-source-chem-status-gateway-1", "node-source-water-intake-pump-1", "CUSTOM", "跨行业网关拓扑连接，便于展示统一运维"),
    ]
    for source, target, relation, remark in edge_specs:
        payload = {
            "siteId": SITE_ID, "sourceNodeId": source, "targetNodeId": target,
            "relationType": relation, "direction": "UNDIRECTED", "remark": remark,
        }
        response = client.post("/api/topology/edges", headers=headers, json=payload)
        if response.status_code not in (200, 201, 409):
            _json_object(response, f"create topology edge {source}->{target}")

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
            "areaId": source.area_id,
            "displayName": source.display_name,
            "metadata": {
                "simulator": "chemical_plant_sim",
                "industry": source.source_type.split("_", 1)[0],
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
    if source_id == "water-intake-pump-1":
        return [
            {"code": "pressure_kpa", "value": 150.0 + wave * 5.0 if anomaly else 320.0 + wave * 8.0, "unit": "kPa"},
            {"code": "flow_m3h", "value": 1120.0 + wave * 14.0 if anomaly else 1450.0 + wave * 20.0, "unit": "m3/h"},
            {"code": "level_pct", "value": 46.0 if anomaly else 62.0 + wave, "unit": "%"},
            {"code": "residual_chlorine_mg_l", "value": 0.42 if anomaly else 0.65 + wave * 0.02, "unit": "mg/L"},
            {"code": "turbidity_ntu", "value": 8.0 if anomaly else 3.2 + wave * 0.2, "unit": "NTU"},
        ]
    if source_id == "water-treatment-outlet-1":
        return [
            {"code": "pressure_kpa", "value": 210.0 if anomaly else 280.0 + wave * 4.0, "unit": "kPa"},
            {"code": "flow_m3h", "value": 1080.0 if anomaly else 1400.0 + wave * 18.0, "unit": "m3/h"},
            {"code": "level_pct", "value": 55.0 if anomaly else 60.0 + wave, "unit": "%"},
            {"code": "residual_chlorine_mg_l", "value": 0.12 if anomaly else 0.64 + wave * 0.02, "unit": "mg/L"},
            {"code": "turbidity_ntu", "value": 24.0 if anomaly else 2.4 + wave * 0.2, "unit": "NTU"},
        ]
    if source_id == "power-main-transformer-1":
        return [
            {"code": "voltage_kv", "value": 10.2 + wave * 0.05 if anomaly else 10.5 + wave * 0.04, "unit": "kV"},
            {"code": "current_a", "value": 880.0 if anomaly else 620.0 + wave * 15.0, "unit": "A"},
            {"code": "transformer_temp_c", "value": 112.0 if anomaly else 68.0 + wave * 1.5, "unit": "°C"},
            {"code": "power_kw", "value": 4100.0 if anomaly else 3250.0 + wave * 25.0, "unit": "kW"},
        ]
    if source_id == "power-line-2":
        return [
            {"code": "voltage_kv", "value": 10.4 + wave * 0.04, "unit": "kV"},
            {"code": "current_a", "value": 805.0 if anomaly else 530.0 + wave * 12.0, "unit": "A"},
            {"code": "transformer_temp_c", "value": 82.0 if anomaly else 58.0 + wave, "unit": "°C"},
            {"code": "power_kw", "value": 3920.0 if anomaly else 2860.0 + wave * 22.0, "unit": "kW"},
        ]
    if source_id == "mfg-cnc-cell-1":
        return [
            {"code": "spindle_temp_c", "value": 162.0 if anomaly else 74.0 + wave, "unit": "°C"},
            {"code": "vibration_mm_s", "value": 14.0 if anomaly else 2.8 + abs(wave) * 0.2, "unit": "mm/s"},
            {"code": "motor_current_a", "value": 178.0 if anomaly else 118.0 + wave * 2.0, "unit": "A"},
            {"code": "cycle_time_s", "value": 148.0 if anomaly else 92.0 + wave * 2.0, "unit": "s"},
        ]
    if source_id == "mfg-robot-cell-1":
        return [
            {"code": "spindle_temp_c", "value": 96.0 if anomaly else 62.0 + wave, "unit": "°C"},
            {"code": "vibration_mm_s", "value": 5.2 if anomaly else 2.4 + abs(wave) * 0.2, "unit": "mm/s"},
            {"code": "motor_current_a", "value": 236.0 if anomaly else 145.0 + wave * 3.0, "unit": "A"},
            {"code": "cycle_time_s", "value": 122.0 if anomaly else 88.0 + wave * 2.0, "unit": "s"},
        ]
    if source_id == "warehouse-env-1":
        return [
            {"code": "temperature_c", "value": 31.0 if anomaly else 24.0 + wave * 0.4, "unit": "°C"},
            {"code": "humidity_pct", "value": 68.0 if anomaly else 55.0 + wave, "unit": "%"},
            {"code": "smoke_ppm", "value": 2150.0 if anomaly else 80.0 + abs(wave) * 10.0, "unit": "ppm"},
            {"code": "door_open", "value": 1 if anomaly else 0, "unit": "state"},
        ]
    if source_id == "parking-camera-1":
        return [
            {"code": "temperature_c", "value": 26.0 + wave * 0.4, "unit": "°C"},
            {"code": "humidity_pct", "value": 56.0 + wave, "unit": "%"},
            {"code": "smoke_ppm", "value": 120.0 + abs(wave) * 8.0, "unit": "ppm"},
            {"code": "door_open", "value": 1 if (tick % 16) in range(4, 9) else 0, "unit": "state"},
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
        "areaId": source.area_id,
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
