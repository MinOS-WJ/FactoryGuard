from __future__ import annotations

import argparse
import os
import time

import httpx


def main() -> int:
    parser = argparse.ArgumentParser(description="Inject simulated events into FactoryGuard")
    parser.add_argument("--base-url", default="http://127.0.0.1:8000")
    parser.add_argument("--channel", default="ch-1")
    parser.add_argument("--event-type", default="intrusion")
    parser.add_argument("--severity", default="high")
    parser.add_argument("--repeat", type=int, default=1)
    parser.add_argument("--interval", type=float, default=30)
    args = parser.parse_args()
    token = os.environ.get("FG_SIMULATOR_TOKEN", "")
    if not token:
        print("FG_SIMULATOR_TOKEN is required")
        return 2
    with httpx.Client(base_url=args.base_url, timeout=30) as client:
        for index in range(args.repeat):
            response = client.post("/api/events/ingest", headers={"X-Simulator-Token": token}, json={
                "channelId": args.channel, "eventType": args.event_type, "severity": args.severity,
                "payload": {"simulator": "event_control_sim", "sequence": index + 1},
            })
            print(index + 1, response.status_code, response.text[:300], flush=True)
            response.raise_for_status()
            if index + 1 < args.repeat:
                time.sleep(args.interval)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
