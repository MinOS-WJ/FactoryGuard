from __future__ import annotations

import argparse
import ctypes
import json
import os
import shutil
import statistics
import time
from ctypes import wintypes
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

import httpx

ROOT = Path(__file__).resolve().parents[1]
LOG_DIR = ROOT / "logs"
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
PROCESS_VM_READ = 0x0010
psapi = ctypes.WinDLL("psapi", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)


class PROCESS_MEMORY_COUNTERS(ctypes.Structure):
    _fields_ = [
        ("cb", wintypes.DWORD), ("PageFaultCount", wintypes.DWORD),
        ("PeakWorkingSetSize", ctypes.c_size_t), ("WorkingSetSize", ctypes.c_size_t),
        ("QuotaPeakPagedPoolUsage", ctypes.c_size_t), ("QuotaPagedPoolUsage", ctypes.c_size_t),
        ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t), ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
        ("PagefileUsage", ctypes.c_size_t), ("PeakPagefileUsage", ctypes.c_size_t),
    ]


def now() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def process_stats(pid: int) -> dict[str, int]:
    handle = kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, False, pid)
    if not handle:
        return {"available": 0, "workingSetBytes": 0, "handleCount": 0}
    try:
        counters = PROCESS_MEMORY_COUNTERS()
        counters.cb = ctypes.sizeof(counters)
        ok = psapi.GetProcessMemoryInfo(handle, ctypes.byref(counters), counters.cb)
        handles = wintypes.DWORD()
        kernel32.GetProcessHandleCount(handle, ctypes.byref(handles))
        return {"available": 1 if ok else 0, "workingSetBytes": int(counters.WorkingSetSize), "handleCount": int(handles.value)}
    finally:
        kernel32.CloseHandle(handle)


def main() -> int:
    parser = argparse.ArgumentParser(description="FactoryGuard two-hour stability observer")
    parser.add_argument("--hours", type=float, default=2.0)
    parser.add_argument("--interval", type=int, default=30)
    parser.add_argument("--base-url", default="http://127.0.0.1:8000")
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
            pids = {"python": health.json().get("pythonPid")}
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
        hls = {}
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
        "failedHlsSamples": sum(1 for s in samples if any(isinstance(v, int) and v != 200 for v in s.get("hls", {}).values())),
    }
    report_path.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    print(json.dumps(report, ensure_ascii=False, indent=2), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())



