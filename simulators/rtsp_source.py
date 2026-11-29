from __future__ import annotations

import argparse
import os
import socket
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path
from typing import BinaryIO
from urllib.parse import quote

FROZEN = bool(getattr(sys, "frozen", False))
if FROZEN:
    ROOT = Path(sys.executable).resolve().parent
else:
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


def _port_in_use(port: int) -> bool:
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=0.6):
            return True
    except OSError:
        return False


def _pause_after_error() -> None:
    if sys.stdin and sys.stdin.isatty():
        try:
            input("Press Enter to close...")
        except EOFError:
            pass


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


def _onvif_match(index: int, source_channel: int | None = None) -> bytes:
    source_ref = quote(f"simulator:ch{source_channel or index}", safe="")
    name = quote(f"东门网络摄像机 {index:02d}", safe="")
    xaddr = f"http://127.0.0.1:{8080 + index}/onvif/device_service"
    endpoint = f"urn:uuid:factoryguard-sim-{index:02d}"
    scopes = " ".join([
        "onvif://www.onvif.org/type/video_encoder",
        f"onvif://www.onvif.org/name/{name}",
        "onvif://www.onvif.org/manufacturer/FactoryGuard",
        "onvif://www.onvif.org/model/FG-SIM-720P",
        f"onvif://www.onvif.org/FactoryGuard/source/{source_ref}",
    ])
    return f'''<?xml version="1.0" encoding="UTF-8"?>
<e:Envelope xmlns:e="http://www.w3.org/2003/05/soap-envelope" xmlns:w="http://schemas.xmlsoap.org/ws/2004/08/addressing" xmlns:d="http://schemas.xmlsoap.org/ws/2005/04/discovery" xmlns:dn="http://www.onvif.org/ver10/network/wsdl">
<e:Header><w:AppSequence InstanceId="1" MessageNumber="{index}"/></e:Header>
<e:Body><d:ProbeMatches><d:ProbeMatch><w:EndpointReference><w:Address>{endpoint}</w:Address></w:EndpointReference><d:Types>dn:NetworkVideoTransmitter</d:Types><d:Scopes>{scopes}</d:Scopes><d:XAddrs>{xaddr}</d:XAddrs><d:MetadataVersion>1</d:MetadataVersion></d:ProbeMatch></d:ProbeMatches></e:Body>
</e:Envelope>'''.encode("utf-8")


def start_onvif_discovery(channels: int) -> None:
    def serve() -> None:
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            sock.bind(("0.0.0.0", 3702))
            # Windows may already have the system WS-Discovery service bound to
            # UDP 3702. Join the ONVIF multicast group on every local IPv4
            # interface so Probe messages still reach this simulator.
            group = socket.inet_aton("239.255.255.250")
            interfaces = {"127.0.0.1"}
            interfaces.update(socket.gethostbyname_ex(socket.gethostname())[2])
            for address in interfaces:
                try:
                    membership = struct.pack("=4s4s", group, socket.inet_aton(address))
                    sock.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, membership)
                except OSError:
                    continue
            try:
                sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_LOOP, 1)
            except OSError:
                pass
        except OSError as exc:
            print(f"ONVIF discovery simulator unavailable: {exc}", file=sys.stderr, flush=True)
            sock.close()
            return
        print("ONVIF discovery simulator listening on UDP 3702", flush=True)
        while True:
            try:
                payload, sender = sock.recvfrom(65535)
            except OSError:
                return
            if b"Probe" not in payload:
                continue
            for index in [*range(1, max(1, min(channels, 4)) + 1), 5, 6]:
                try:
                    sock.sendto(_onvif_match(index, {5: 1, 6: 2}.get(index)), sender)
                except OSError:
                    return

    threading.Thread(target=serve, name="factoryguard-onvif-discovery", daemon=True).start()


def main() -> int:
    parser = argparse.ArgumentParser(description="FactoryGuard external RTSP simulator using MediaMTX")
    parser.add_argument("--channels", type=int, default=4)
    parser.add_argument("--duration", type=int, default=7200)
    parser.add_argument("--video-dir", type=Path, default=DEFAULT_VIDEO_DIR)
    parser.add_argument("--synthetic", action="store_true", help="Force synthetic test sources")
    args = parser.parse_args()
    if not FFMPEG.exists() or not MEDIAMTX.exists():
        print(f"missing test dependency; ffmpeg={FFMPEG.exists()} mediamtx={MEDIAMTX.exists()}", file=sys.stderr)
        _pause_after_error()
        return 2
    if _port_in_use(8554):
        print("FactoryGuard RTSP simulator cannot start: TCP port 8554 is already in use.", file=sys.stderr)
        print("The main FactoryGuard launcher may already be running its simulator.", file=sys.stderr)
        print("Stop the running launcher/simulator first, then try again.", file=sys.stderr)
        _pause_after_error()
        return 3
    videos = discover_videos(args.video_dir, args.synthetic)
    if videos:
        print(f"using {len(videos)} recording(s) from {args.video_dir}", flush=True)
    else:
        print("using synthetic test sources", flush=True)
    LOG_DIR.mkdir(exist_ok=True)
    start_onvif_discovery(args.channels)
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
        print("FactoryGuard RTSP simulator is running. Press Ctrl+C to stop.", flush=True)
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
