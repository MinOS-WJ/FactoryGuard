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
        handle_count = 0
    return {
        "available": 1,
        "workingSetBytes": resident_pages * PAGE_SIZE,
        "handleCount": handle_count,
    }


def hls_sample_ok(sample: dict[str, Any]) -> bool:
    """Return true only when every playlist and segment request succeeded."""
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
                sample["agentReport"] = client.get("/api/agent/situation").status_code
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
    report = {
        "startedAt": datetime.fromtimestamp(time.time() - (time.monotonic() - started), tz=timezone.utc).isoformat(),
        "finishedAt": now(), "durationSeconds": round(time.monotonic() - started, 1), "samples": len(samples),
        "evidenceStatus": detail["evidence"][0]["status"], "evidenceReadySeconds": evidence_ready_seconds,
        "evidenceDownloadBytes": evidence_download_bytes,
        "processMemoryMinBytes": min(memory_values) if memory_values else 0,
        "processMemoryMaxBytes": max(memory_values) if memory_values else 0,
        "processMemoryMedianBytes": int(statistics.median(memory_values)) if memory_values else 0,
        "diskFreeBytes": workspace_usage.free, "integrity": integrity, "backup": backup,
        "failedHealthSamples": sum(1 for s in samples if s.get("healthStatus") not in {"READY", "DEGRADED"}),
        "failedHlsSamples": sum(1 for s in samples if not hls_sample_ok(s.get("hls", {}))),
    }
    report_path.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    print(json.dumps(report, ensure_ascii=False, indent=2), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())



