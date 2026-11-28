from __future__ import annotations

import argparse
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FFMPEG = ROOT / "cpp" / "fg-media" / "ffmpeg" / "bin" / "ffmpeg.exe"
MEDIAMTX = ROOT / ".tools" / "mediamtx" / "mediamtx.exe"
LOG_DIR = ROOT / "logs"


def publisher_command(index: int, duration: int) -> list[str]:
    return [
        str(FFMPEG), "-hide_banner", "-loglevel", "warning", "-re",
        "-f", "lavfi", "-i", "testsrc2=size=640x360:rate=25",
        "-f", "lavfi", "-i", f"sine=frequency={700 + index * 100}:sample_rate=44100",
        "-t", str(duration), "-c:v", "libx264", "-preset", "ultrafast", "-tune", "zerolatency",
        "-pix_fmt", "yuv420p", "-g", "50", "-c:a", "aac", "-b:a", "64k",
        "-f", "rtsp", "-rtsp_transport", "tcp", f"rtsp://127.0.0.1:8554/ch{index}",
    ]


def main() -> int:
    parser = argparse.ArgumentParser(description="FactoryGuard external RTSP simulator using MediaMTX")
    parser.add_argument("--channels", type=int, default=4)
    parser.add_argument("--duration", type=int, default=7200)
    args = parser.parse_args()
    if not FFMPEG.exists() or not MEDIAMTX.exists():
        print(f"missing test dependency; ffmpeg={FFMPEG.exists()} mediamtx={MEDIAMTX.exists()}", file=sys.stderr)
        return 2
    LOG_DIR.mkdir(exist_ok=True)
    server = subprocess.Popen([str(MEDIAMTX)], cwd=str(MEDIAMTX.parent), stdout=subprocess.DEVNULL,
                              stderr=open(LOG_DIR / "mediamtx.log", "wb"))
    publishers: list[tuple[int, subprocess.Popen[bytes], object]] = []
    try:
        time.sleep(1.5)
        for i in range(1, args.channels + 1):
            log = open(LOG_DIR / f"rtsp-ch{i}.log", "wb")
            proc = subprocess.Popen(publisher_command(i, args.duration), stdout=subprocess.DEVNULL, stderr=log)
            publishers.append((i, proc, log))
            print(f"RTSP channel {i}: rtsp://127.0.0.1:8554/ch{i} pid={proc.pid}", flush=True)
        while True:
            if server.poll() is not None:
                print("MediaMTX exited", file=sys.stderr)
                return 1
            if all(p.poll() is not None for _, p, _ in publishers):
                return 1
            time.sleep(2)
    except KeyboardInterrupt:
        return 0
    finally:
        for _, proc, log in publishers:
            if proc.poll() is None:
                proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
            log.close()
        if server.poll() is None:
            server.terminate()
            try:
                server.wait(timeout=5)
            except subprocess.TimeoutExpired:
                server.kill()


if __name__ == "__main__":
    raise SystemExit(main())
