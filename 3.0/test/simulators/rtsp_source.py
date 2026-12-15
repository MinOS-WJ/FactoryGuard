from __future__ import annotations

import argparse
import os
import shutil
import signal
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
    ROOT = Path(os.environ.get("FG_REPO_ROOT", Path(__file__).resolve().parents[2])).resolve()


def _configured_path(name: str, default: Path) -> Path:
    value = os.environ.get(name)
    path = Path(value) if value else default
    return path if path.is_absolute() else ROOT / path


FFMPEG = _configured_path("FG_FFMPEG", Path(shutil.which("ffmpeg") or "/usr/bin/ffmpeg"))
MEDIAMTX = _configured_path("FG_MEDIAMTX", ROOT / "test" / "runtime" / "mediamtx" / "mediamtx")
MEDIAMTX_CONFIG = _configured_path("FG_MEDIAMTX_CONFIG", ROOT / "test" / "simulators" / "mediamtx.yml")
DEFAULT_VIDEO_DIR = _configured_path("FG_VIDEO_DIR", ROOT / "test" / "fixtures" / "videos")
LOG_DIR = ROOT / "test" / "artifacts" / "logs"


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


def start_onvif_discovery(channels: int) -> threading.Event:
    stop_event = threading.Event()

    def serve() -> None:
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            sock.bind(("0.0.0.0", 3702))
            # Join the ONVIF multicast group on every local IPv4 interface so
            # Probe messages reach this simulator even when another local
            # service also uses UDP 3702.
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
            sock.settimeout(0.5)
        except OSError as exc:
            print(f"ONVIF discovery simulator unavailable: {exc}", file=sys.stderr, flush=True)
            sock.close()
            return
        print("ONVIF discovery simulator listening on UDP 3702", flush=True)
        while not stop_event.is_set():
            try:
                payload, sender = sock.recvfrom(65535)
            except socket.timeout:
                continue
            except OSError:
                return
            if b"Probe" not in payload:
                continue
            for index in [*range(1, max(1, min(channels, 4)) + 1), 5, 6]:
                try:
                    sock.sendto(_onvif_match(index, {5: 1, 6: 2}.get(index)), sender)
                except OSError:
                    return
        sock.close()

    threading.Thread(target=serve, name="factoryguard-onvif-discovery", daemon=True).start()
    return stop_event


class SimulatorRuntime:
    def __init__(
        self,
        channels: int = 4,
        duration: int = 7200,
        video_dir: Path = DEFAULT_VIDEO_DIR,
        synthetic: bool = False,
    ) -> None:
        self.channels = channels
        self.duration = duration
        self.video_dir = video_dir
        self.synthetic = synthetic
        self.videos: list[Path] = []
        self.server: subprocess.Popen[bytes] | None = None
        self.publishers: list[tuple[int, subprocess.Popen[bytes], BinaryIO]] = []
        self.server_log: BinaryIO | None = None
        self.discovery_stop: threading.Event | None = None
        self.error = ""

    def running(self) -> bool:
        return self.server is not None and self.server.poll() is None

    def publishers_running(self) -> bool:
        return bool(self.publishers) and any(process.poll() is None for _, process, _ in self.publishers)

    def start(self) -> tuple[int, str]:
        if self.running():
            return 3, "RTSP simulator is already running."
        if not 1 <= self.channels <= 4:
            return 2, "channels must be between 1 and 4"
        if not FFMPEG.exists() or not MEDIAMTX.exists() or not MEDIAMTX_CONFIG.exists():
            return 2, (
                "missing test dependency; "
                f"ffmpeg={FFMPEG.exists()} mediamtx={MEDIAMTX.exists()} "
                f"mediamtx_config={MEDIAMTX_CONFIG.exists()}"
            )
        if _port_in_use(8554):
            return 3, (
                "FactoryGuard RTSP simulator cannot start: TCP port 8554 is already in use. "
                "The main FactoryGuard launcher may already be running its simulator."
            )
        try:
            self.videos = discover_videos(self.video_dir, self.synthetic)
            LOG_DIR.mkdir(parents=True, exist_ok=True)
            self.discovery_stop = start_onvif_discovery(self.channels)
            self.server_log = open(LOG_DIR / "mediamtx.log", "wb")
            self.server = subprocess.Popen(
                [str(MEDIAMTX), str(MEDIAMTX_CONFIG)],
                cwd=str(MEDIAMTX.parent),
                stdout=subprocess.DEVNULL,
                stderr=self.server_log,
                start_new_session=True,
            )
            time.sleep(1.5)
            if self.server.poll() is not None:
                raise RuntimeError("MediaMTX exited during startup")
            for index in range(1, self.channels + 1):
                video = self.videos[(index - 1) % len(self.videos)] if self.videos else None
                publisher_log = open(LOG_DIR / f"rtsp-ch{index}.log", "wb")
                process = subprocess.Popen(
                    publisher_command(index, self.duration, video),
                    stdout=subprocess.DEVNULL,
                    stderr=publisher_log,
                    start_new_session=True,
                )
                self.publishers.append((index, process, publisher_log))
            return 0, "RTSP simulator started."
        except Exception as exc:
            self.error = str(exc)
            self.stop()
            return 1, self.error

    @staticmethod
    def _group_alive(pgid: int) -> bool:
        try:
            os.killpg(pgid, 0)
        except ProcessLookupError:
            return False
        except PermissionError:
            return True
        return True

    @staticmethod
    def _terminate(process: subprocess.Popen[bytes] | None, timeout: float = 5) -> None:
        if not process:
            return
        pgid = process.pid
        if not SimulatorRuntime._group_alive(pgid):
            if process.poll() is None:
                process.wait(timeout=1)
            return
        try:
            os.killpg(pgid, signal.SIGTERM)
        except ProcessLookupError:
            return
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            process.poll()
            if not SimulatorRuntime._group_alive(pgid):
                process.wait(timeout=1)
                return
            time.sleep(0.05)
        try:
            os.killpg(pgid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        if process.poll() is None:
            process.wait(timeout=3)
        deadline = time.monotonic() + 3
        while SimulatorRuntime._group_alive(pgid) and time.monotonic() < deadline:
            time.sleep(0.05)

    def stop(self) -> None:
        for _, process, stream_log in self.publishers:
            self._terminate(process)
            stream_log.close()
        self.publishers.clear()
        self._terminate(self.server)
        self.server = None
        if self.server_log:
            self.server_log.close()
            self.server_log = None
        if self.discovery_stop:
            self.discovery_stop.set()
            self.discovery_stop = None


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="FactoryGuard external RTSP simulator using MediaMTX")
    parser.add_argument("--headless", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--channels", type=int, default=4)
    parser.add_argument("--duration", type=int, default=7200)
    parser.add_argument("--video-dir", type=Path, default=DEFAULT_VIDEO_DIR)
    parser.add_argument("--synthetic", action="store_true", help="Force synthetic test sources")
    args = parser.parse_args(argv)
    runtime = SimulatorRuntime(args.channels, args.duration, args.video_dir, args.synthetic)

    def request_stop(_signum: int, _frame: object) -> None:
        raise KeyboardInterrupt

    signal.signal(signal.SIGTERM, request_stop)
    try:
        code, message = runtime.start()
        if code:
            print(message, file=sys.stderr, flush=True)
            if code == 2:
                _pause_after_error()
            return code
        if runtime.videos:
            print(f"using {len(runtime.videos)} recording(s) from {args.video_dir}", flush=True)
        else:
            print("using synthetic test sources", flush=True)
        for index, process, _ in runtime.publishers:
            video = runtime.videos[(index - 1) % len(runtime.videos)] if runtime.videos else None
            source = video.name if video else "synthetic testsrc2"
            print(f"RTSP channel {index}: rtsp://127.0.0.1:8554/ch{index} source={source} pid={process.pid}", flush=True)
        print("FactoryGuard RTSP simulator is running. Press Ctrl+C to stop.", flush=True)
        while runtime.running() and runtime.publishers_running():
            time.sleep(2)
        if runtime.running() and not runtime.publishers_running():
            print("all RTSP publishers exited", file=sys.stderr, flush=True)
        elif not runtime.running():
            print("MediaMTX exited", file=sys.stderr, flush=True)
        return 1
    except KeyboardInterrupt:
        return 0
    finally:
        runtime.stop()


if __name__ == "__main__":
    raise SystemExit(main())
