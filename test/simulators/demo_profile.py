"""Declarative FactoryGuard demo profile for external black-box injection.

This module contains data only. It never opens SQLite and contains no product
entry point; the simulator applies the profile through public HTTP APIs.
"""

from __future__ import annotations

import math
from dataclasses import dataclass
from typing import Any

SITE_ID = "site-demo"
SITE_NAME = "临港化工园区"
PROFILE_NAME = "chemical-park-v1"
SCHEMA_VERSION = "factoryguard.device-network/v1"


@dataclass(frozen=True)
class AreaSpec:
    area_id: str
    name: str


@dataclass(frozen=True)
class SourceSpec:
    source_id: str
    source_type: str
    display_name: str
    area_id: str
    zone: str
    node_kind: str
    remark: str


@dataclass(frozen=True)
class CameraSpec:
    device_id: str
    channel_id: str
    area_id: str
    name: str
    channel_name: str
    external_id: str
    remark: str


@dataclass(frozen=True)
class RelationSpec:
    edge_id: str
    source_node_id: str
    target_node_id: str
    relation_type: str
    remark: str


AREAS: tuple[AreaSpec, ...] = (
    AreaSpec("area-east", "综合管廊区"),
    AreaSpec("area-reactor", "反应釜与聚合区"),
    AreaSpec("area-tank", "储罐与装卸区"),
    AreaSpec("area-utility", "公用工程区"),
    AreaSpec("area-water", "水务与循环水区"),
    AreaSpec("area-power", "配电与能源区"),
    AreaSpec("area-manufacturing", "灌装与包装车间"),
    AreaSpec("area-warehouse", "成品仓储区"),
    AreaSpec("area-gate", "园区出入口"),
)


def _number(code: str, name: str, unit: str, minimum: float, maximum: float) -> dict[str, Any]:
    return {
        "code": code,
        "displayName": name,
        "dataType": "number",
        "unit": unit,
        "minimum": minimum,
        "maximum": maximum,
    }


def _integer(code: str, name: str, unit: str, minimum: int, maximum: int) -> dict[str, Any]:
    return {
        "code": code,
        "displayName": name,
        "dataType": "integer",
        "unit": unit,
        "minimum": minimum,
        "maximum": maximum,
    }


def _enum(code: str, name: str, values: list[str]) -> dict[str, Any]:
    return {
        "code": code,
        "displayName": name,
        "dataType": "string",
        "maxLength": 32,
        "enumValues": values,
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
            _number("h2s_ppm", "硫化氢浓度", "ppm", 0, 100),
            _number("co_ppm", "一氧化碳浓度", "ppm", 0, 1000),
            _number("ch4_lel_pct", "甲烷爆炸下限百分比", "%LEL", 0, 100),
            _number("o2_pct", "氧气浓度", "%", 0, 25),
        ],
    ),
    "chemical_process_sensor": _manifest(
        "chemical_process_sensor",
        "化工工艺过程传感器",
        [
            _number("temperature_c", "工艺温度", "°C", -50, 500),
            _number("pressure_kpa", "工艺压力", "kPa", 0, 2000),
            _number("flow_m3h", "流量", "m3/h", 0, 10000),
            _number("level_pct", "液位", "%", 0, 100),
            _number("ph", "酸碱度", "pH", 0, 14),
        ],
    ),
    "chemical_equipment_sensor": _manifest(
        "chemical_equipment_sensor",
        "化工设备状态传感器",
        [
            _number("vibration_mm_s", "振动速度", "mm/s", 0, 100),
            _number("pump_current_a", "运行电流", "A", 0, 500),
            _number("valve_position_pct", "阀门开度", "%", 0, 100),
            _integer("motor_speed_rpm", "电机转速", "rpm", 0, 5000),
        ],
    ),
    "chemical_environment_sensor": _manifest(
        "chemical_environment_sensor",
        "化工环境监测传感器",
        [
            _number("humidity_pct", "环境湿度", "%", 0, 100),
            _number("ambient_temperature_c", "环境温度", "°C", -50, 100),
            _number("wind_speed_m_s", "风速", "m/s", 0, 60),
        ],
    ),
    "chemical_status_sensor": _manifest(
        "chemical_status_sensor",
        "化工网关状态传感器",
        [
            _enum("sensor_online", "传感器在线状态", ["ONLINE", "OFFLINE", "MAINTENANCE"]),
            _number("battery_pct", "电池电量", "%", 0, 100),
            _number("signal_strength_dbm", "信号强度", "dBm", -120, 0),
            _integer("heartbeat", "心跳", "count", 0, 1),
        ],
    ),
    "water_network_sensor": _manifest(
        "water_network_sensor",
        "水务管网监测传感器",
        [
            _number("pressure_kpa", "管网压力", "kPa", 0, 1200),
            _number("flow_m3h", "流量", "m3/h", 0, 5000),
            _number("level_pct", "水池液位", "%", 0, 100),
            _number("residual_chlorine_mg_l", "余氯", "mg/L", 0, 5),
            _number("turbidity_ntu", "浊度", "NTU", 0, 50),
        ],
    ),
    "power_distribution_sensor": _manifest(
        "power_distribution_sensor",
        "配电能源监测传感器",
        [
            _number("voltage_kv", "电压", "kV", 0, 35),
            _number("current_a", "电流", "A", 0, 1000),
            _number("transformer_temp_c", "变压器温度", "°C", -20, 180),
            _number("power_kw", "有功功率", "kW", 0, 5000),
        ],
    ),
    "manufacturing_cell_sensor": _manifest(
        "manufacturing_cell_sensor",
        "离散制造单元传感器",
        [
            _number("spindle_temp_c", "主轴温度", "°C", -10, 200),
            _number("vibration_mm_s", "振动速度", "mm/s", 0, 50),
            _number("motor_current_a", "电机电流", "A", 0, 300),
            _number("cycle_time_s", "生产节拍", "s", 0, 600),
        ],
    ),
    "building_safety_sensor": _manifest(
        "building_safety_sensor",
        "园区环境安防传感器",
        [
            _number("temperature_c", "环境温度", "°C", -20, 80),
            _number("humidity_pct", "环境湿度", "%", 0, 100),
            _number("smoke_ppm", "烟雾浓度", "ppm", 0, 5000),
            _integer("door_open", "门禁开启状态", "state", 0, 1),
        ],
    ),
}

SOURCES: tuple[SourceSpec, ...] = (
    SourceSpec(
        "chem-gas-reactor-1",
        "chemical_gas_sensor",
        "1# 反应釜可燃/有毒气体监测",
        "area-reactor",
        "1# 反应釜",
        "SENSOR",
        "监测 1# 反应釜人孔、进料阀组及泵密封处的 H2S、CO、CH4 和 O2；与反应釜工艺测点、东侧摄像机共同判断密封泄漏和热失控风险。",
    ),
    SourceSpec(
        "chem-gas-tank-farm",
        "chemical_gas_sensor",
        "甲醇储罐区可燃气体监测",
        "area-tank",
        "甲醇储罐区",
        "SENSOR",
        "覆盖 T-101/T-102 储罐呼吸阀与防火堤；与储罐区北侧摄像机和装卸区环境监测联动。",
    ),
    SourceSpec(
        "chem-process-reactor-1",
        "chemical_process_sensor",
        "1# 反应釜工艺过程监测",
        "area-reactor",
        "1# 反应釜",
        "SENSOR",
        "采集釜温、釜压、进料流量、液位与 pH；温度或压力持续上升时，与气体监测和东侧摄像机交叉核验。",
    ),
    SourceSpec(
        "chem-process-pipeline",
        "chemical_process_sensor",
        "综合管廊工艺管线监测",
        "area-east",
        "综合管廊",
        "SENSOR",
        "监测反应釜至储罐区主管线的压力、流量和 pH，与压缩机和循环泵状态共同判断堵管、超压或酸性物料串料。",
    ),
    SourceSpec(
        "chem-equipment-compressor-1",
        "chemical_equipment_sensor",
        "压缩机组振动与电流监测",
        "area-utility",
        "压缩机房",
        "PLC",
        "监测 C-201 压缩机振动、电流、阀门开度与转速，为管廊压力异常提供设备侧佐证。",
    ),
    SourceSpec(
        "chem-equipment-pump-1",
        "chemical_equipment_sensor",
        "循环水泵组状态监测",
        "area-water",
        "循环水泵房",
        "PLC",
        "监测 P-301/P-302 循环泵振动与电流，与循环水取水和回水压力、流量联动。",
    ),
    SourceSpec(
        "chem-env-loading-area",
        "chemical_environment_sensor",
        "装卸栈台环境监测",
        "area-tank",
        "装卸栈台",
        "SENSOR",
        "采集装卸栈台风速、温湿度，用于判断泄漏扩散方向；与装卸栈台全景摄像机联动。",
    ),
    SourceSpec(
        "chem-status-gateway-1",
        "chemical_status_sensor",
        "装卸区边缘网关状态",
        "area-tank",
        "装卸栈台",
        "GATEWAY",
        "反映装卸区无线传感网的在线、供电和信号质量，用于区分现场异常与网关离线造成的采集缺失。",
    ),
    SourceSpec(
        "water-intake-pump-1",
        "water_network_sensor",
        "园区取水泵站管网监测",
        "area-water",
        "取水泵站",
        "SENSOR",
        "监测取水泵站压力、流量、液位和余氯；与循环水泵组、出水监测构成同一水务链路。",
    ),
    SourceSpec(
        "water-treatment-outlet-1",
        "water_network_sensor",
        "污水处理出水监测",
        "area-water",
        "污水处理站",
        "SENSOR",
        "监测出水余氯、浊度和流量，用于识别处理工艺波动与循环水系统串扰。",
    ),
    SourceSpec(
        "power-main-transformer-1",
        "power_distribution_sensor",
        "主变压器运行监测",
        "area-power",
        "总降压站",
        "EQUIPMENT",
        "监测总降压站电压、电流、油温和有功功率；为压缩机和循环水泵等大负荷设备提供电源侧解释。",
    ),
    SourceSpec(
        "power-line-2",
        "power_distribution_sensor",
        "2# 配电线路监测",
        "area-power",
        "2# 配电室",
        "EQUIPMENT",
        "监测 2# 配电线路负载和温升，与主变压器、水务泵站和包装车间设备关联。",
    ),
    SourceSpec(
        "mfg-cnc-cell-1",
        "manufacturing_cell_sensor",
        "灌装线主轴单元监测",
        "area-manufacturing",
        "灌装包装车间",
        "EQUIPMENT",
        "监测灌装线主轴温度、振动、电流和节拍；异常时结合 2# 配电线路判断是设备机械故障还是供电波动。",
    ),
    SourceSpec(
        "mfg-robot-cell-1",
        "manufacturing_cell_sensor",
        "码垛机器人单元监测",
        "area-manufacturing",
        "灌装包装车间",
        "EQUIPMENT",
        "监测码垛机器人主轴温度、振动与电机电流，与灌装线主轴单元共享生产节拍和配电支路。",
    ),
    SourceSpec(
        "warehouse-env-1",
        "building_safety_sensor",
        "成品仓库环境与烟雾监测",
        "area-warehouse",
        "成品仓库",
        "SENSOR",
        "采集仓库温湿度、烟雾和门禁状态；与仓库通道摄像机联动，区分真实烟雾与摄像机误报。",
    ),
    SourceSpec(
        "gate-environment-1",
        "building_safety_sensor",
        "园区门岗环境与门禁监测",
        "area-gate",
        "园区东门",
        "SENSOR",
        "监测园区东门环境与人员通行状态，并与成品仓库消防联动回路关联。",
    ),
)

CAMERAS: tuple[CameraSpec, ...] = (
    CameraSpec(
        "dev-ch1",
        "ch-1",
        "area-reactor",
        "反应釜区东侧摄像机",
        "反应釜区-东侧",
        "urn:uuid:factoryguard-sim-01",
        "覆盖 1# 反应釜人孔、进料阀组和东侧巡检通道；与反应釜气体及工艺测点互相核验。",
    ),
    CameraSpec(
        "dev-ch2",
        "ch-2",
        "area-tank",
        "储罐区北侧摄像机",
        "储罐区-北侧",
        "urn:uuid:factoryguard-sim-02",
        "覆盖甲醇储罐呼吸阀与防火堤；与储罐区可燃气体监测联动。",
    ),
    CameraSpec(
        "dev-ch3",
        "ch-3",
        "area-tank",
        "装卸栈台全景摄像机",
        "装卸栈台-全景",
        "urn:uuid:factoryguard-sim-03",
        "覆盖装卸鹤位和槽车出入口；用于核对装卸区气体、风速和人员活动。",
    ),
    CameraSpec(
        "dev-ch4",
        "ch-4",
        "area-warehouse",
        "成品仓库通道摄像机",
        "成品仓库-通道",
        "urn:uuid:factoryguard-sim-04",
        "覆盖成品仓库主通道与卷帘门；与仓库烟雾和温湿度监测联动。",
    ),
)

RELATIONS: tuple[RelationSpec, ...] = (
    RelationSpec("demo-edge-01", "node-source-chem-gas-reactor-1", "node-source-chem-process-reactor-1", "PROCESS", "同一反应釜的气体与工艺过程测点，用于密封泄漏、超温超压的交叉验证。"),
    RelationSpec("demo-edge-02", "node-source-chem-gas-reactor-1", "node-device-dev-ch1", "PHYSICAL", "东侧摄像机覆盖气体探头周边人孔和阀组，可用于核对现场雾状泄漏或人员活动。"),
    RelationSpec("demo-edge-03", "node-source-chem-process-reactor-1", "node-device-dev-ch1", "PHYSICAL", "反应釜工艺异常与东侧视频画面共同确认工况变化。"),
    RelationSpec("demo-edge-04", "node-source-chem-gas-reactor-1", "node-source-chem-gas-tank-farm", "PROCESS", "反应釜与储罐区共用甲醇进料和氮封系统，存在物料互串与蒸气扩散关联。"),
    RelationSpec("demo-edge-05", "node-source-chem-gas-tank-farm", "node-device-dev-ch2", "PHYSICAL", "储罐区北侧摄像机覆盖呼吸阀和防火堤。"),
    RelationSpec("demo-edge-06", "node-source-chem-process-reactor-1", "node-source-chem-process-pipeline", "PROCESS", "反应釜与综合管廊管线为上下游工艺关系。"),
    RelationSpec("demo-edge-07", "node-source-chem-equipment-compressor-1", "node-source-chem-process-pipeline", "DEPENDENCY", "压缩机为管廊工艺介质输送提供动力。"),
    RelationSpec("demo-edge-08", "node-source-chem-equipment-pump-1", "node-source-chem-process-pipeline", "DEPENDENCY", "循环水泵组影响管廊换热和工艺压力。"),
    RelationSpec("demo-edge-09", "node-source-chem-env-loading-area", "node-source-chem-status-gateway-1", "PHYSICAL", "装卸区环境采集点通过现场边缘网关接入。"),
    RelationSpec("demo-edge-10", "node-source-chem-env-loading-area", "node-device-dev-ch3", "PHYSICAL", "装卸区风速和温湿度用于解释全景画面中的蒸气扩散方向。"),
    RelationSpec("demo-edge-11", "node-source-chem-gas-tank-farm", "node-source-chem-env-loading-area", "CO_LOCATED", "储罐区与装卸栈台共址，泄漏风险会相互影响。"),
    RelationSpec("demo-edge-12", "node-source-water-intake-pump-1", "node-source-water-treatment-outlet-1", "PROCESS", "取水与出水监测构成同一园区水务链路。"),
    RelationSpec("demo-edge-13", "node-source-chem-equipment-pump-1", "node-source-water-intake-pump-1", "DEPENDENCY", "循环水泵组与取水泵站共同影响园区水系统压力。"),
    RelationSpec("demo-edge-14", "node-source-power-main-transformer-1", "node-source-power-line-2", "PROCESS", "总降压站向 2# 配电线路供电。"),
    RelationSpec("demo-edge-15", "node-source-power-line-2", "node-source-water-intake-pump-1", "DEPENDENCY", "2# 线路为取水泵站提供电源。"),
    RelationSpec("demo-edge-16", "node-source-power-line-2", "node-source-mfg-cnc-cell-1", "DEPENDENCY", "2# 线路为灌装线主轴单元供电。"),
    RelationSpec("demo-edge-17", "node-source-power-line-2", "node-source-mfg-robot-cell-1", "DEPENDENCY", "2# 线路为码垛机器人单元供电。"),
    RelationSpec("demo-edge-18", "node-source-mfg-cnc-cell-1", "node-source-mfg-robot-cell-1", "PROCESS", "灌装与码垛单元共享同一生产节拍。"),
    RelationSpec("demo-edge-19", "node-source-warehouse-env-1", "node-device-dev-ch4", "PHYSICAL", "仓库烟雾和温湿度变化可由通道视频复核。"),
    RelationSpec("demo-edge-20", "node-source-gate-environment-1", "node-source-warehouse-env-1", "PHYSICAL", "园区东门与成品仓库共用消防联动和人员疏散通道。"),
)


def _rule(rule_id: str, area_id: str, incident_type: str, severity: str,
          leaves: list[dict[str, Any]]) -> dict[str, Any]:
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


RISK_RULES: tuple[dict[str, Any], ...] = (
    _rule("chem-h2s-leak", "area-reactor", "toxic_gas_leak", "high",
          [_leaf("chem-gas-reactor-1", "h2s_ppm", "gte", 20)]),
    _rule("chem-ch4-leak", "area-tank", "explosive_gas", "critical",
          [_leaf("chem-gas-tank-farm", "ch4_lel_pct", "gte", 25)]),
    _rule("chem-reactor-temp", "area-reactor", "thermal_runaway", "high",
          [_leaf("chem-process-reactor-1", "temperature_c", "gte", 180)]),
    _rule("chem-pipeline-pressure", "area-east", "overpressure", "high",
          [_leaf("chem-process-pipeline", "pressure_kpa", "gte", 1200)]),
    _rule("chem-compressor-vibration", "area-utility", "rotating_equipment_abnormal", "high",
          [_leaf("chem-equipment-compressor-1", "vibration_mm_s", "gte", 12)]),
    _rule("chem-effluent-ph", "area-east", "acid_effluent", "high",
          [_leaf("chem-process-pipeline", "ph", "lte", 3)]),
    _rule("chem-gas-pressure-correlation", "area-reactor", "toxic_overpressure", "critical",
          [_leaf("chem-gas-reactor-1", "h2s_ppm", "gte", 20),
           _leaf("chem-process-reactor-1", "pressure_kpa", "gte", 1000)]),
    _rule("water-pressure-drop", "area-water", "water_supply_abnormal", "high",
          [_leaf("water-intake-pump-1", "pressure_kpa", "lte", 180),
           _leaf("water-treatment-outlet-1", "turbidity_ntu", "gte", 20)]),
    _rule("water-chlorine-residual", "area-water", "water_quality_excursion", "medium",
          [_leaf("water-treatment-outlet-1", "residual_chlorine_mg_l", "lte", 0.2)]),
    _rule("power-transformer-overtemp", "area-power", "power_equipment_overheat", "high",
          [_leaf("power-main-transformer-1", "transformer_temp_c", "gte", 105),
           _leaf("power-main-transformer-1", "current_a", "gte", 850)]),
    _rule("power-line-overcurrent", "area-power", "power_line_overload", "high",
          [_leaf("power-line-2", "current_a", "gte", 780),
           _leaf("power-line-2", "power_kw", "gte", 3800)]),
    _rule("mfg-cnc-overheat", "area-manufacturing", "manufacturing_equipment_abnormal", "high",
          [_leaf("mfg-cnc-cell-1", "spindle_temp_c", "gte", 150),
           _leaf("mfg-cnc-cell-1", "vibration_mm_s", "gte", 12)]),
    _rule("mfg-robot-current", "area-manufacturing", "manufacturing_equipment_abnormal", "medium",
          [_leaf("mfg-robot-cell-1", "motor_current_a", "gte", 220)]),
    _rule("warehouse-smoke", "area-warehouse", "fire_smoke", "critical",
          [_leaf("warehouse-env-1", "smoke_ppm", "gte", 1800)]),
)


def source_node_id(source_id: str) -> str:
    return f"node-source-{source_id}"


def camera_node_id(device_id: str) -> str:
    return f"node-device-{device_id}"


def build_network_config() -> dict[str, Any]:
    """Return the public /api/topology/import payload for areas, cameras and relations."""
    nodes: list[dict[str, Any]] = []
    for camera in CAMERAS:
        nodes.append({
            "id": camera_node_id(camera.device_id),
            "siteId": SITE_ID,
            "areaId": camera.area_id,
            "nodeKind": "CAMERA",
            "refType": "DEVICE",
            "refId": camera.device_id,
            "displayName": camera.name,
            "protocol": "rtsp",
            "previewMode": "VIDEO",
            "status": "ONLINE",
            "remark": camera.remark,
            "metadata": {"profile": PROFILE_NAME, "role": "video"},
        })
    for source in SOURCES:
        nodes.append({
            "id": source_node_id(source.source_id),
            "siteId": SITE_ID,
            "areaId": source.area_id,
            "nodeKind": source.node_kind,
            "refType": "SOURCE",
            "refId": source.source_id,
            "displayName": source.display_name,
            "protocol": source.source_type,
            "previewMode": "TELEMETRY",
            "status": "ONLINE",
            "remark": source.remark,
            "metadata": {"profile": PROFILE_NAME, "zone": source.zone},
        })
    return {
        "schemaVersion": SCHEMA_VERSION,
        "sites": [],
        "areas": [{"id": area.area_id, "siteId": SITE_ID, "parentId": "", "name": area.name, "status": "ACTIVE"} for area in AREAS],
        "devices": [{
            "id": camera.device_id,
            "siteId": SITE_ID,
            "areaId": camera.area_id,
            "name": camera.name,
            "protocol": "RTSP",
            "healthStatus": "ONLINE",
            "externalId": camera.external_id,
            "manufacturer": "FactoryGuard",
            "model": "FG-SIM-720P",
            "address": "127.0.0.1",
            "port": 8554,
        } for camera in CAMERAS],
        "sources": [],
        "connectors": [],
        "nodes": nodes,
        "edges": [{
            "id": relation.edge_id,
            "siteId": SITE_ID,
            "sourceNodeId": relation.source_node_id,
            "targetNodeId": relation.target_node_id,
            "relationType": relation.relation_type,
            "direction": "UNDIRECTED",
            "remark": relation.remark,
        } for relation in RELATIONS],
        "scenarios": [],
        "scenarioLinks": [],
    }


def total_profile_points() -> int:
    return sum(len(SOURCE_TYPES[source.source_type]["points"]) for source in SOURCES)


def history_phases(count: int) -> list[int]:
    """Return a short history that ends in the coherent challenge phase."""
    if count <= 0:
        return []
    return [(8 - (count - 1 - index)) % 24 for index in range(count)]


def live_phase(tick: int) -> tuple[int, int]:
    combined = 8 + tick
    return combined % 24, combined // 24


def _strength(phase: int, scenario: str) -> float:
    if scenario != "mixed":
        return 0.0
    if 5 <= phase <= 12:
        return min(1.0, (phase - 4) / 3.0) if phase <= 11 else 0.85
    if 13 <= phase <= 16:
        return max(0.0, (17 - phase) / 5.0)
    return 0.0


def _value(code: str, value: float, unit: str, digits: int = 2) -> dict[str, Any]:
    return {"code": code, "value": round(value, digits), "unit": unit}


def _integer_value(code: str, value: float, unit: str) -> dict[str, Any]:
    return {"code": code, "value": int(round(value)), "unit": unit}


def sample_values(source_id: str, phase: int, scenario: str, cycle: int = 0) -> list[dict[str, Any]]:
    """Generate values for one source.

    The mixed scenario tells one coherent story: a suspected 1# reactor seal
    leak and thermal excursion affects gas, process, pipeline and compressor
    measurements, while other industries remain in their normal operating band.
    """
    wave = math.sin(cycle * 2.4 + phase / 3.0)
    strength = _strength(phase, scenario)
    gateway_offline = scenario == "mixed" and 17 <= phase <= 20

    if source_id == "chem-gas-reactor-1":
        return [
            _value("h2s_ppm", 2.4 + wave * 0.15 + 27.6 * strength, "ppm"),
            _value("co_ppm", 4.2 + wave * 0.3 + 15.8 * strength, "ppm"),
            _value("ch4_lel_pct", 3.0 + wave * 0.2 + 11.0 * strength, "%LEL"),
            _value("o2_pct", 20.8 + wave * 0.1 - 1.6 * strength, "%"),
        ]
    if source_id == "chem-gas-tank-farm":
        return [
            _value("h2s_ppm", 1.1 + wave * 0.08, "ppm"),
            _value("co_ppm", 2.0 + wave * 0.1, "ppm"),
            _value("ch4_lel_pct", 4.0 + wave * 0.3, "%LEL"),
            _value("o2_pct", 20.9 + wave * 0.05, "%"),
        ]
    if source_id == "chem-process-reactor-1":
        return [
            _value("temperature_c", 128.0 + wave * 2.0 + 62.0 * strength, "°C"),
            _value("pressure_kpa", 640.0 + wave * 8.0 + 500.0 * strength, "kPa"),
            _value("flow_m3h", 1200.0 + wave * 20.0 + 180.0 * strength, "m3/h"),
            _value("level_pct", 62.0 + wave * 1.2 + 9.0 * strength, "%"),
            _value("ph", 7.1 + wave * 0.05 - 0.35 * strength, "pH"),
        ]
    if source_id == "chem-process-pipeline":
        return [
            _value("temperature_c", 48.0 + wave * 1.5 + 12.0 * strength, "°C"),
            _value("pressure_kpa", 450.0 + wave * 10.0 + 830.0 * strength, "kPa"),
            _value("flow_m3h", 2400.0 + wave * 30.0 + 250.0 * strength, "m3/h"),
            _value("level_pct", 45.0 + wave * 1.5 + 7.0 * strength, "%"),
            _value("ph", 7.0 + wave * 0.08 - 4.5 * strength, "pH"),
        ]
    if source_id == "chem-equipment-compressor-1":
        return [
            _value("vibration_mm_s", 3.2 + abs(wave) * 0.3 + 11.3 * strength, "mm/s"),
            _value("pump_current_a", 85.0 + wave * 2.0 + 47.0 * strength, "A"),
            _value("valve_position_pct", 66.0 - wave * 2.0 - 22.0 * strength, "%"),
            _integer_value("motor_speed_rpm", 2980.0 + wave * 20.0 - 260.0 * strength, "rpm"),
        ]
    if source_id == "chem-equipment-pump-1":
        return [
            _value("vibration_mm_s", 2.3 + abs(wave) * 0.2 + 2.0 * strength, "mm/s"),
            _value("pump_current_a", 64.0 + wave * 1.5 + 12.0 * strength, "A"),
            _value("valve_position_pct", 72.0 + wave * 2.0 - 8.0 * strength, "%"),
            _integer_value("motor_speed_rpm", 1480.0 + wave * 15.0 - 70.0 * strength, "rpm"),
        ]
    if source_id == "chem-env-loading-area":
        return [
            _value("humidity_pct", 58.0 + wave * 1.5 + 3.0 * strength, "%"),
            _value("ambient_temperature_c", 24.0 + wave * 0.4 + 2.0 * strength, "°C"),
            _value("wind_speed_m_s", 3.6 + wave * 0.2 - 0.8 * strength, "m/s"),
        ]
    if source_id == "chem-status-gateway-1":
        return [
            {"code": "sensor_online", "value": "OFFLINE" if gateway_offline else "ONLINE"},
            _value("battery_pct", 18.0 if gateway_offline else 92.0 - 2.0 * strength, "%"),
            _value("signal_strength_dbm", -105.0 if gateway_offline else -68.0 - 6.0 * strength, "dBm"),
            _integer_value("heartbeat", 0.0 if gateway_offline else 1.0, "count"),
        ]
    if source_id == "water-intake-pump-1":
        return [
            _value("pressure_kpa", 280.0 + wave * 4.0 + 12.0 * strength, "kPa"),
            _value("flow_m3h", 1450.0 + wave * 20.0 + 50.0 * strength, "m3/h"),
            _value("level_pct", 62.0 + wave + 2.0 * strength, "%"),
            _value("residual_chlorine_mg_l", 0.64 + wave * 0.02, "mg/L"),
            _value("turbidity_ntu", 2.4 + wave * 0.2, "NTU"),
        ]
    if source_id == "water-treatment-outlet-1":
        return [
            _value("pressure_kpa", 280.0 + wave * 4.0, "kPa"),
            _value("flow_m3h", 1400.0 + wave * 18.0, "m3/h"),
            _value("level_pct", 60.0 + wave, "%"),
            _value("residual_chlorine_mg_l", 0.64 + wave * 0.02, "mg/L"),
            _value("turbidity_ntu", 2.4 + wave * 0.2, "NTU"),
        ]
    if source_id == "power-main-transformer-1":
        return [
            _value("voltage_kv", 10.5 + wave * 0.04, "kV"),
            _value("current_a", 620.0 + wave * 15.0 + 20.0 * strength, "A"),
            _value("transformer_temp_c", 68.0 + wave * 1.5 + 4.0 * strength, "°C"),
            _value("power_kw", 3250.0 + wave * 25.0 + 80.0 * strength, "kW"),
        ]
    if source_id == "power-line-2":
        return [
            _value("voltage_kv", 10.4 + wave * 0.04, "kV"),
            _value("current_a", 530.0 + wave * 12.0 + 10.0 * strength, "A"),
            _value("transformer_temp_c", 58.0 + wave + 2.0 * strength, "°C"),
            _value("power_kw", 2860.0 + wave * 22.0 + 50.0 * strength, "kW"),
        ]
    if source_id == "mfg-cnc-cell-1":
        return [
            _value("spindle_temp_c", 74.0 + wave, "°C"),
            _value("vibration_mm_s", 2.8 + abs(wave) * 0.2, "mm/s"),
            _value("motor_current_a", 118.0 + wave * 2.0, "A"),
            _value("cycle_time_s", 92.0 + wave * 2.0, "s"),
        ]
    if source_id == "mfg-robot-cell-1":
        return [
            _value("spindle_temp_c", 62.0 + wave, "°C"),
            _value("vibration_mm_s", 2.4 + abs(wave) * 0.2, "mm/s"),
            _value("motor_current_a", 145.0 + wave * 3.0, "A"),
            _value("cycle_time_s", 88.0 + wave * 2.0, "s"),
        ]
    if source_id == "warehouse-env-1":
        return [
            _value("temperature_c", 24.0 + wave * 0.4, "°C"),
            _value("humidity_pct", 55.0 + wave, "%"),
            _value("smoke_ppm", 80.0 + abs(wave) * 10.0, "ppm"),
            _integer_value("door_open", 0.0, "state"),
        ]
    if source_id == "gate-environment-1":
        return [
            _value("temperature_c", 26.0 + wave * 0.4, "°C"),
            _value("humidity_pct", 56.0 + wave, "%"),
            _value("smoke_ppm", 110.0 + abs(wave) * 8.0, "ppm"),
            _integer_value("door_open", 1.0 if phase in range(7, 11) else 0.0, "state"),
        ]
    raise ValueError(f"unknown demo source: {source_id}")
