from __future__ import annotations

from pathlib import Path
from typing import Any

import httpx
import pytest

from simulators import chemical_plant_sim as injector
from simulators import demo_profile as profile


def _rule_threshold_breaches(phase: int, scenario: str = "mixed") -> set[str]:
    values: dict[tuple[str, str], Any] = {}
    for source in profile.SOURCES:
        for sample in profile.sample_values(source.source_id, phase, scenario):
            values[(source.source_id, str(sample["code"]))] = sample["value"]

    operators = {
        "gte": lambda value, threshold: value >= threshold,
        "lte": lambda value, threshold: value <= threshold,
    }
    breached: set[str] = set()
    for rule in profile.RISK_RULES:
        if all(
            operators[str(leaf["operator"])](values[(str(leaf["sourceId"]), str(leaf["pointCode"]))], float(leaf["threshold"]))
            for leaf in rule["all"]
        ):
            breached.add(str(rule["ruleId"]))
    return breached


def test_profile_is_internally_consistent() -> None:
    assert len(profile.SOURCE_TYPES) == 9
    assert len(profile.SOURCES) == 16
    assert profile.total_profile_points() == 67
    assert len(profile.CAMERAS) == 4
    assert len(profile.RELATIONS) == 20
    assert len(profile.RISK_RULES) == 14

    area_ids = {area.area_id for area in profile.AREAS}
    source_ids = {source.source_id for source in profile.SOURCES}
    source_types = set(profile.SOURCE_TYPES)
    node_ids = {profile.source_node_id(source.source_id) for source in profile.SOURCES}
    node_ids.update(profile.camera_node_id(camera.device_id) for camera in profile.CAMERAS)
    rule_ids = {str(rule["ruleId"]) for rule in profile.RISK_RULES}

    assert area_ids == {source.area_id for source in profile.SOURCES}
    assert {camera.area_id for camera in profile.CAMERAS} <= area_ids
    assert source_types == {source.source_type for source in profile.SOURCES}
    assert len(source_ids) == len(profile.SOURCES)
    assert len(rule_ids) == len(profile.RISK_RULES)
    assert all(relation.source_node_id in node_ids and relation.target_node_id in node_ids for relation in profile.RELATIONS)
    assert all(str(relation.edge_id) for relation in profile.RELATIONS)

    for rule in profile.RISK_RULES:
        assert str(rule["areaId"]) in area_ids
        for leaf in rule["all"]:
            assert str(leaf["sourceId"]) in source_ids


def test_profile_values_stay_inside_declared_ranges() -> None:
    for source in profile.SOURCES:
        declared = {str(point["code"]): point for point in profile.SOURCE_TYPES[source.source_type]["points"]}
        for phase in range(24):
            values = profile.sample_values(source.source_id, phase, "mixed", phase // 8)
            assert {str(sample["code"]) for sample in values} == set(declared)
            for sample in values:
                spec = declared[str(sample["code"])]
                if spec["dataType"] in ("number", "integer"):
                    assert float(spec["minimum"]) <= float(sample["value"]) <= float(spec["maximum"])


def test_mixed_history_ends_in_one_coherent_reactor_story() -> None:
    phases = profile.history_phases(12)
    assert phases[-1] == 8
    assert _rule_threshold_breaches(phases[-1]) == {
        "chem-h2s-leak",
        "chem-reactor-temp",
        "chem-pipeline-pressure",
        "chem-compressor-vibration",
        "chem-effluent-ph",
        "chem-gas-pressure-correlation",
    }
    assert _rule_threshold_breaches(0) == set()
    assert profile.live_phase(0) == (8, 0)


def test_external_injector_uses_public_http_without_sqlite_or_secret_rotation() -> None:
    source = Path(injector.__file__).read_text(encoding="utf-8")
    assert "sqlite3" not in source
    assert "rotate-credential" not in source
    assert "fg-data" not in source.lower()

    requests: list[httpx.Request] = []

    def handler(request: httpx.Request) -> httpx.Response:
        requests.append(request)
        return httpx.Response(200, json={"sources": [{"sourceId": profile.SOURCES[0].source_id}]})

    with httpx.Client(base_url="http://fg.test", transport=httpx.MockTransport(handler)) as client:
        demo = injector.DemoClient(client, "root", "password")
        with pytest.raises(injector.ChemicalSimError, match="refuses to rotate existing credentials"):
            demo.preflight_clean_namespace()

    assert [(request.method, request.url.path) for request in requests] == [("GET", "/api/sources")]
