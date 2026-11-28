from __future__ import annotations

import argparse
import os
import subprocess
import sys
import time
from pathlib import Path
from typing import BinaryIO

ROOT = Path(os.environ.get("FG_REPO_ROOT", Path(__file__).resolve().parents[1])).resolve()


def _configured_path(name: str, default: Path) -> Path:
    value = os.environ.get(name)
    path = Path(value) if value else default
    return path if path.is_absolute() else ROOT / path


FFMPEG = _configured_path("FG_FFMPEG", ROOT / "cpp" / "fg-media" / "ffmpeg" / "bin" / "ffmpeg.exe")
MEDIAMTX = _configured_path("FG_MEDIAMTX", ROOT / ".tools" / "mediamtx" / "mediamtx.exe")
DEFAULT_VIDEO_DIR = _configured_path("FG_VIDEO_DIR", ROOT / "videos-for-test")
LOG_DIR = ROOT / "logs"


def discover_videos(video_dir: Path, synthetic: bool) -> list[Path]:
    if synthetic or not video_dir.exists():
        return []
    return sorted(path for path in video_dir.iterdir() if path.is_file() and path.suffix.lower() in {".mp4", ".mov", ".mkv"})


def publisher_command(index: int, duration: int, video: Path | None) -> list[str]:
    target = ["-f", "rtsp", "-rtsp_transport", "tcp", f"rtsp://127.0.0.1:8554/ch{index}"]
    if video is not None:
        return [
            str(FFMPEG), "-hide_banner", "-loglevel", "warning",
            "-stream_loop", "-1", "-re", "-i", str(video),
            "-t", str(duration), "-map", "0:v:0", "-map", "0:a?",
            "-vf", "scale=1280:720:force_original_aspect_ratio=decrease,pad=1280:720:(ow-iw)/2:(oh-ih)/2",
            "-r", "25", "-c:v", "libx264", "-preset", "ultrafast", "-tune", "zerolatency",
            "-g", "50", "-pix_fmt", "yuv420p", "-c:a", "aac", "-b:a", "64k", *target,
        ]
    return [
        str(FFMPEG), "-hide_banner", "-loglevel", "warning", "-re",
        "-f", "lavfi", "-i", "testsrc2=size=640x360:rate=25",
        "-f", "lavfi", "-i", f"sine=frequency={700 + index * 100}:sample_rate=44100",
        "-t", str(duration), "-c:v", "libx264", "-preset", "ultrafast", "-tune", "zerolatency",
        "-pix_fmt", "yuv420p", "-g", "50", "-c:a", "aac", "-b:a", "64k", *target,
    ]


def main() -> int:
    parser = argparse.ArgumentParser(description="FactoryGuard external RTSP simulator using MediaMTX")
    parser.add_argument("--channels", type=int, default=4)
    parser.add_argument("--duration", type=int, default=7200)
    parser.add_argument("--video-dir", type=Path, default=DEFAULT_VIDEO_DIR)
    parser.add_argument("--synthetic", action="store_true", help="Force synthetic test sources")
    args = parser.parse_args()
    if not FFMPEG.exists() or not MEDIAMTX.exists():
        print(f"missing test dependency; ffmpeg={FFMPEG.exists()} mediamtx={MEDIAMTX.exists()}", file=sys.stderr)
        return 2
    videos = discover_videos(args.video_dir, args.synthetic)
    if videos:
        print(f"using {len(videos)} recording(s) from {args.video_dir}", flush=True)
    else:
        print("using synthetic test sources", flush=True)
    LOG_DIR.mkdir(exist_ok=True)
    server_log = open(LOG_DIR / "mediamtx.log", "wb")
    server = subprocess.Popen([str(MEDIAMTX)], cwd=str(MEDIAMTX.parent), stdout=subprocess.DEVNULL, stderr=server_log)
    publishers: list[tuple[int, subprocess.Popen[bytes], BinaryIO]] = []
    try:
        time.sleep(1.5)
        for i in range(1, args.channels + 1):
            video = videos[(i - 1) % len(videos)] if videos else None
            publisher_log = open(LOG_DIR / f"rtsp-ch{i}.log", "wb")
            proc = subprocess.Popen(publisher_command(i, args.duration, video), stdout=subprocess.DEVNULL, stderr=publisher_log)
            publishers.append((i, proc, publisher_log))
            source = video.name if video else "synthetic testsrc2"
            print(f"RTSP channel {i}: rtsp://127.0.0.1:8554/ch{i} source={source} pid={proc.pid}", flush=True)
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
        for _, proc, stream_log in publishers:
            if proc.poll() is None:
                proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
            stream_log.close()
        if server.poll() is None:
            server.terminate()
            try:
                server.wait(timeout=5)
            except subprocess.TimeoutExpired:
                server.kill()
        server_log.close()


if __name__ == "__main__":
    raise SystemExit(main())
