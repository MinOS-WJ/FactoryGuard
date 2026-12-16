from __future__ import annotations

import argparse
import json
import os
import shutil
import statistics
import time
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

import httpx

ROOT = Path(__file__).resolve().parents[2]
LOG_DIR = ROOT / "test" / "artifacts" / "stability"
PROC_ROOT = Path("/proc")
PAGE_SIZE = os.sysconf("SC_PAGE_SIZE")
PRODUCT_PROCESSES = (
    "factoryguard-supervisor",
    "fg-core",
    "fg-data",
    "fg-discovery",
    "fg-media",
    "fg-ops",
    "fg-egress",
    "fg-agent",
)


def now() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def process_stats(pid: int, proc_root: Path = PROC_ROOT) -> dict[str, int]:
    """Return the existing stability-schema fields from Linux procfs.

    ``workingSetBytes`` maps to the resident set size and ``handleCount`` maps to
    the number of open file descriptors. The field names remain stable so
    existing reports can still be compared with earlier runs.
    """
    process_dir = proc_root / str(pid)
    try:
        statm = (process_dir / "statm").read_text(encoding="ascii").split()
        resident_pages = int(statm[1])
    except (IndexError, OSError, ValueError):
        return {"available": 0, "workingSetBytes": 0, "handleCount": 0}
    try:
        handle_count = sum(1 for _ in (process_dir / "fd").iterdir())
    except OSError:
        # /proc/<pid>/fd is intentionally not readable for processes owned by
        # another UID. Report that explicitly instead of pretending a live
        # process has zero descriptors.
        handle_count = -1
    return {
        "available": 1,
        "workingSetBytes": resident_pages * PAGE_SIZE,
        "handleCount": handle_count,
    }


def hls_sample_ok(sample: dict[str, Any], expected_channels: int | None = None) -> bool:
    """Return true only when every playlist and segment request succeeded."""
    if not sample or (expected_channels is not None and len(sample) != expected_channels):
        return False
    for result in sample.values():
        if isinstance(result, int):
            if result != 200:
                return False
            continue
        if isinstance(result, dict):
            if result.get("playlist") != 200 or result.get("segment") != 200:
                return False
            continue
        return False
    return True


def sample_processes_ok(sample: dict[str, Any]) -> bool:
    """Return true only when every product process is observable."""
    processes = sample.get("processes")
    pids = sample.get("processPids")
    if not isinstance(processes, dict) or not isinstance(pids, dict):
        return False
    if set(pids) != set(PRODUCT_PROCESSES) or set(processes) != set(PRODUCT_PROCESSES):
        return False
    for name, pid in pids.items():
        if not isinstance(name, str) or not isinstance(pid, int) or pid <= 0:
            return False
        stats = processes.get(name)
        if not isinstance(stats, dict):
            return False
        working_set = stats.get("workingSetBytes")
        handle_count = stats.get("handleCount")
        if stats.get("available") != 1:
            return False
        if not isinstance(working_set, int) or isinstance(working_set, bool) or working_set <= 0:
            return False
        if not isinstance(handle_count, int) or isinstance(handle_count, bool) or handle_count <= 0:
            return False
    return True


def stability_failures(
    samples: list[dict[str, Any]],
    *,
    evidence_status: str,
    evidence_download_bytes: int,
    integrity: dict[str, Any],
    backup: dict[str, Any],
    expected_hls_channels: int,
    pid_changes: dict[str, int] | None = None,
) -> list[str]:
    """Return deterministic release-blocking failures from a stability run."""
    failures: list[str] = []
    if not samples:
        return ["no samples were collected"]
    failed_health = sum(1 for sample in samples if sample.get("healthStatus") != "READY")
    if failed_health:
        failures.append(f"{failed_health} health sample(s) were not READY")
    failed_hls = sum(
        1
        for sample in samples
        if not hls_sample_ok(sample.get("hls", {}), expected_hls_channels)
    )
    if failed_hls:
        failures.append(f"{failed_hls} HLS sample(s) failed")
    failed_ops = sum(1 for sample in samples if sample.get("opsStatus") != 200)
    if failed_ops:
        failures.append(f"{failed_ops} ops sample(s) failed")
    failed_processes = sum(1 for sample in samples if not sample_processes_ok(sample))
    if failed_processes:
        failures.append(f"{failed_processes} sample(s) did not expose all product processes")
    agent_observations = [
        sample
        for sample in samples
        if "agentReport" in sample or sample.get("agentError")
    ]
    failed_agents = sum(
        1
        for sample in agent_observations
        if sample.get("agentError")
        or ("agentReport" in sample and sample.get("agentReport") != 200)
    )
    if failed_agents:
        failures.append(f"{failed_agents} Agent observation(s) failed")
    if not agent_observations:
        failures.append("no Agent observations were collected")
    if pid_changes and any(change > 0 for change in pid_changes.values()):
        failures.append("one or more product process PIDs changed")
    if evidence_status != "READY":
        failures.append(f"evidence status is {evidence_status}")
    if evidence_download_bytes <= 0:
        failures.append("evidence download was empty or failed")
    if integrity.get("factoryguard") != "ok" or integrity.get("agentScheduler") != "ok":
        failures.append("database integrity is not healthy")
    if backup.get("factoryguard") is not True or backup.get("agentScheduler") is not True:
        failures.append("online backup did not complete")
    return failures


def main() -> int:
    parser = argparse.ArgumentParser(description="FactoryGuard two-hour stability observer")
    parser.add_argument("--hours", type=float, default=2.0)
    parser.add_argument("--interval", type=int, default=30)
    parser.add_argument("--base-url", default="http://127.0.0.1:9995")
    args = parser.parse_args()
    required = ["FG_ROOT_PASSWORD", "FG_SIMULATOR_TOKEN"]
    missing = [name for name in required if not os.environ.get(name)]
    if missing:
        print(f"missing environment variables: {', '.join(missing)}")
        return 2
    LOG_DIR.mkdir(exist_ok=True)
    stamp = datetime.now().strftime("%Y%m%d-%H%M%S")
    csv_path = LOG_DIR / f"stability-{stamp}.jsonl"
    report_path = LOG_DIR / f"stability-{stamp}-report.json"
    client = httpx.Client(base_url=args.base_url, timeout=120)
    login = client.post("/api/auth/login", json={"username": "root", "password": os.environ["FG_ROOT_PASSWORD"]})
    login.raise_for_status()
    csrf = login.json()["csrfToken"]
    channels = client.get("/api/channels").json()["channels"]
    if len(channels) < 4:
        raise RuntimeError("four channels are required")
    sessions = {}
    for channel in channels[:4]:
        response = client.post(f"/api/channels/{channel['id']}/hls-session", headers={"X-CSRF-Token": csrf})
        response.raise_for_status()
        sessions[channel["id"]] = response.json()["playlistUrl"]
    for _ in range(30):
        ready = sum(client.get(url).status_code == 200 for url in sessions.values())
        if ready == 4:
            break
        time.sleep(1)
    print(f"four previews ready: {ready}/4", flush=True)
    if ready != 4:
        raise RuntimeError("four HLS previews did not become ready")

    event_start = time.monotonic()
    event = client.post("/api/events/ingest", headers={"X-Simulator-Token": os.environ["FG_SIMULATOR_TOKEN"]},
                        json={"channelId": channels[0]["id"], "eventType": "intrusion", "severity": "high"})
    event.raise_for_status()
    incident = event.json()["incident"]
    evidence_id = incident["evidence"]["id"]
    evidence_ready_seconds = None
    for _ in range(70):
        detail = client.get(f"/api/incidents/{incident['id']}").json()
        if detail["evidence"][0]["status"] in {"READY", "FAILED"}:
            evidence_ready_seconds = time.monotonic() - event_start
            break
        time.sleep(1)
    evidence_download_bytes = 0
    if detail["evidence"][0]["status"] == "READY":
        download = client.get(f"/api/incidents/{incident['id']}/evidence/{evidence_id}/download")
        evidence_download_bytes = len(download.content) if download.status_code == 200 else -1
    print(f"event evidence status={detail['evidence'][0]['status']} readySeconds={evidence_ready_seconds} bytes={evidence_download_bytes}", flush=True)

    samples: list[dict[str, Any]] = []
    started = time.monotonic()
    end = started + args.hours * 3600
    iteration = 0
    while time.monotonic() < end:
        iteration += 1
        sample: dict[str, Any] = {"timestamp": now(), "iteration": iteration, "elapsedSeconds": round(time.monotonic() - started, 1)}
        health_start = time.monotonic()
        try:
            health = client.get("/health")
            sample["healthStatus"] = health.json().get("status")
            sample["healthLatencyMs"] = round((time.monotonic() - health_start) * 1000, 1)
            pids: dict[str, int | None] = {}
            sample["modules"] = {}
            for module in health.json().get("modules", []):
                pids[module["name"]] = module.get("pid")
                sample["modules"][module["name"]] = {
                    "status": module.get("status"),
                    "lastError": module.get("last_error"),
                    "metrics": module.get("metrics", {}),
                    "sessions": module.get("sessions", []),
                }
            sample["processes"] = {name: process_stats(int(pid)) for name, pid in pids.items() if pid}
            sample["processPids"] = {name: pid for name, pid in pids.items() if pid}
        except Exception as exc:
            sample["healthError"] = type(exc).__name__
        try:
            ops = client.get("/api/ops/status")
            sample["opsStatus"] = ops.status_code
            sample["cpuPercent"] = ops.json().get("host", {}).get("cpuPercent")
            sample["memoryPercent"] = ops.json().get("host", {}).get("memoryPercent")
        except Exception as exc:
            sample["opsError"] = type(exc).__name__
        hls: dict[str, Any] = {}
        for channel_id, url in sessions.items():
            try:
                playlist = client.get(url)
                if playlist.status_code != 200:
                    hls[channel_id] = playlist.status_code
                    continue
                segment = next((line for line in playlist.text.splitlines() if line and not line.startswith("#")), "")
                segment_response = client.get(url.rsplit("/", 1)[0] + "/" + segment) if segment else None
                hls[channel_id] = {"playlist": playlist.status_code, "segment": segment_response.status_code if segment_response else 0}
            except Exception as exc:
                hls[channel_id] = type(exc).__name__
        sample["hls"] = hls
        usage = shutil.disk_usage(ROOT)
        sample["diskFreeBytes"] = usage.free
        if iteration % 10 == 0:
            try:
                agent_response = client.get("/api/agent/situation")
                sample["agentReport"] = agent_response.status_code
            except Exception as exc:
                sample["agentError"] = type(exc).__name__
        samples.append(sample)
        with csv_path.open("a", encoding="utf-8") as handle:
            handle.write(json.dumps(sample, ensure_ascii=False) + "\n")
        print(f"[{sample['elapsedSeconds']}s] health={sample.get('healthStatus')} hls={hls} cpu={sample.get('cpuPercent')}", flush=True)
        time.sleep(max(1, args.interval))

    integrity = client.get("/api/system/integrity").json()
    backup = client.post("/api/system/backup", headers={"X-CSRF-Token": csrf}).json()
    workspace_usage = shutil.disk_usage(ROOT)
    memory_values = [p["workingSetBytes"] for s in samples for p in s.get("processes", {}).values() if p.get("workingSetBytes")]
    handle_values = [p["handleCount"] for s in samples for p in s.get("processes", {}).values() if p.get("handleCount", 0) > 0]
    pid_changes = {}
    for module in {name for sample in samples for name in sample.get("processPids", {})}:
        observed = {
            sample["processPids"][module]
            for sample in samples
            if isinstance(sample.get("processPids"), dict) and module in sample["processPids"]
        }
        pid_changes[module] = max(0, len(observed) - 1)
    failures = stability_failures(
        samples,
        evidence_status=str(detail["evidence"][0]["status"]),
        evidence_download_bytes=evidence_download_bytes,
        integrity=integrity,
        backup=backup,
        expected_hls_channels=len(sessions),
        pid_changes=pid_changes,
    )
    report = {
        "startedAt": datetime.fromtimestamp(time.time() - (time.monotonic() - started), tz=timezone.utc).isoformat(),
        "finishedAt": now(), "durationSeconds": round(time.monotonic() - started, 1), "samples": len(samples),
        "evidenceStatus": detail["evidence"][0]["status"], "evidenceReadySeconds": evidence_ready_seconds,
        "evidenceDownloadBytes": evidence_download_bytes,
        "processMemoryMinBytes": min(memory_values) if memory_values else 0,
        "processMemoryMaxBytes": max(memory_values) if memory_values else 0,
        "processMemoryMedianBytes": int(statistics.median(memory_values)) if memory_values else 0,
        "processHandleMin": min(handle_values) if handle_values else 0,
        "processHandleMax": max(handle_values) if handle_values else 0,
        "pidChanges": pid_changes,
        "diskFreeBytes": workspace_usage.free, "integrity": integrity, "backup": backup,
        "failedHealthSamples": sum(1 for s in samples if s.get("healthStatus") != "READY"),
        "failedHlsSamples": sum(
            1 for s in samples if not hls_sample_ok(s.get("hls", {}), len(sessions))
        ),
        "failedOpsSamples": sum(1 for s in samples if s.get("opsStatus") != 200),
        "failedProcessSamples": sum(1 for s in samples if not sample_processes_ok(s)),
        "failedAgentSamples": sum(
            1
            for s in samples
            if s.get("agentError")
            or ("agentReport" in s and s.get("agentReport") != 200)
        ),
        "success": not failures,
        "failures": failures,
    }
    report_path.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    print(json.dumps(report, ensure_ascii=False, indent=2), flush=True)
    return 0 if not failures else 1


if __name__ == "__main__":
    raise SystemExit(main())



