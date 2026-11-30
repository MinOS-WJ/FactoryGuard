from __future__ import annotations

import fcntl
import json
import os
import signal
import socket
import subprocess
import sys
import threading
import time
import tkinter as tk
import urllib.request
import webbrowser
from pathlib import Path
from tkinter import ttk

DEFAULT_HOST = "127.0.0.1"
DEFAULT_PORT = 9995


def acquire_launcher_lock():
    path = Path("/tmp") / f"factoryguard-launcher-{os.getuid()}.lock"
    handle = path.open("w", encoding="utf-8")
    try:
        fcntl.flock(handle.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        handle.close()
        return None
    handle.write(str(os.getpid()))
    handle.flush()
    return handle


class LauncherWindow:
    def __init__(self, root: Path):
        self.root = root
        self.service: subprocess.Popen[bytes] | None = None
        self.simulator: subprocess.Popen[bytes] | None = None
        self.console_url = f"http://127.0.0.1:{DEFAULT_PORT}/"
        self.config_path = root / "config" / "launcher.json"
        config = self._load_config()
        self.window = tk.Tk()
        self.window.title("FactoryGuard 智守 3.0")
        self.window.geometry("560x455")
        self.window.resizable(False, False)
        self.window.protocol("WM_DELETE_WINDOW", self.close)
        self.status = tk.StringVar(value="正在准备启动…")
        self.detail = tk.StringVar(value="首次启动将进入唯一 root 管理员初始化页面。")
        self.host = tk.StringVar(value=str(config.get("host", DEFAULT_HOST)))
        self.port = tk.StringVar(value=str(config.get("port", DEFAULT_PORT)))
        self._build()
        self.window.after(300, self.start)

    def _load_config(self) -> dict[str, object]:
        try:
            return json.loads(self.config_path.read_text(encoding="utf-8"))
        except Exception:
            return {}

    def _save_config(self) -> None:
        self.config_path.parent.mkdir(parents=True, exist_ok=True)
        self.config_path.write_text(json.dumps({
            "host": self.host.get().strip(),
            "port": int(self.port.get()),
        }, ensure_ascii=False, indent=2), encoding="utf-8")

    def _host_values(self) -> list[str]:
        values = ["127.0.0.1", "0.0.0.0"]
        try:
            for address in socket.gethostbyname_ex(socket.gethostname())[2]:
                if address not in values:
                    values.append(address)
        except OSError:
            pass
        return values

    def _build(self) -> None:
        style = ttk.Style(self.window)
        style.configure("Title.TLabel", font=("DejaVu Sans", 21, "bold"), foreground="#102a43")
        style.configure("Sub.TLabel", font=("DejaVu Sans", 10), foreground="#667085")
        style.configure("Status.TLabel", font=("DejaVu Sans", 11, "bold"), foreground="#0f766e")
        style.configure("Primary.TButton", font=("DejaVu Sans", 10, "bold"), padding=(18, 10))
        style.configure("Secondary.TButton", font=("DejaVu Sans", 10), padding=(18, 10))

        frame = ttk.Frame(self.window, padding=26)
        frame.pack(fill=tk.BOTH, expand=True)
        ttk.Label(frame, text="FactoryGuard 智守 3.0", style="Title.TLabel").pack(anchor=tk.W)
        ttk.Label(frame, text="安全运营控制台与 Linux 服务控制器", style="Sub.TLabel").pack(anchor=tk.W, pady=(4, 18))
        ttk.Separator(frame).pack(fill=tk.X, pady=(0, 16))

        network = ttk.LabelFrame(frame, text="监听设置", padding=12)
        network.pack(fill=tk.X, pady=(0, 16))
        network.columnconfigure(1, weight=1)
        ttk.Label(network, text="监听地址").grid(row=0, column=0, sticky=tk.W, padx=(0, 10), pady=4)
        self.host_box = ttk.Combobox(network, textvariable=self.host, values=self._host_values())
        self.host_box.grid(row=0, column=1, sticky=tk.EW, pady=4)
        ttk.Label(network, text="端口").grid(row=1, column=0, sticky=tk.W, padx=(0, 10), pady=4)
        self.port_box = ttk.Spinbox(network, from_=1, to=65535, textvariable=self.port)
        self.port_box.grid(row=1, column=1, sticky=tk.EW, pady=4)
        ttk.Label(network, text="0.0.0.0 允许同一网络访问；请同时在 Ubuntu 防火墙放行端口。", style="Sub.TLabel", wraplength=470).grid(row=2, column=0, columnspan=2, sticky=tk.W, pady=(6, 0))

        ttk.Label(frame, textvariable=self.status, style="Status.TLabel").pack(anchor=tk.W, pady=(12, 0))
        ttk.Label(frame, textvariable=self.detail, style="Sub.TLabel", wraplength=500, justify=tk.LEFT).pack(anchor=tk.W, pady=(6, 18))

        actions = ttk.Frame(frame)
        actions.pack(fill=tk.X)
        self.start_button = ttk.Button(actions, text="启动服务", style="Primary.TButton", command=self.start)
        self.stop_button = ttk.Button(actions, text="停止服务", style="Secondary.TButton", command=self.stop)
        self.open_button = ttk.Button(actions, text="打开控制台", style="Secondary.TButton", command=self.open_console)
        self.start_button.pack(side=tk.LEFT)
        self.stop_button.pack(side=tk.LEFT, padx=8)
        self.open_button.pack(side=tk.LEFT)
        self.stop_button.state(["disabled"])
        self.open_button.state(["disabled"])

    def _set_network_enabled(self, enabled: bool) -> None:
        state = "normal" if enabled else "disabled"
        self.host_box.configure(state=state)
        self.port_box.configure(state=state)

    def _runtime_command(self, mode: str) -> list[str]:
        if getattr(sys, "frozen", False):
            return [sys.executable, mode]
        repository = Path(__file__).resolve().parents[2]
        if mode == "--simulator":
            return [sys.executable, str(repository / "simulators" / "rtsp_cli.py"), "--headless"]
        return [sys.executable, str(repository / "python" / "launcher.py"), mode]

    def _path_from_env(self, name: str, default: str) -> Path:
        value = os.environ.get(name, default)
        path = Path(value)
        return path.resolve() if path.is_absolute() else (self.root / path).resolve()

    def _spawn(self, argv: list[str], cwd: Path, name: str, env: dict[str, str]) -> subprocess.Popen[bytes]:
        logs = self.root / "logs"
        logs.mkdir(parents=True, exist_ok=True)
        with (logs / f"{name}.out.log").open("ab") as stdout, (logs / f"{name}.err.log").open("ab") as stderr:
            return subprocess.Popen(
                argv, cwd=str(cwd), env=env, stdin=subprocess.DEVNULL,
                stdout=stdout, stderr=stderr, start_new_session=True,
            )

    def start(self) -> None:
        if self.service and self.service.poll() is None:
            return
        host = self.host.get().strip()
        try:
            port = int(self.port.get())
        except ValueError:
            self._failed("端口必须是 1-65535 的数字。")
            return
        if not host or port < 1 or port > 65535:
            self._failed("请输入有效的监听地址和端口。")
            return
        self._save_config()
        browser_host = "127.0.0.1" if host in {"0.0.0.0", "::"} else host
        self.console_url = f"http://{browser_host}:{port}/"
        self.status.set("正在启动 Linux 服务…")
        self.detail.set(f"监听 {host}:{port}")
        self._set_network_enabled(False)
        simulator_exe = self._path_from_env("FG_SIMULATOR_EXE", "../rtsp-simulator/rtsp-simulator")
        if simulator_exe.exists():
            self.simulator = self._spawn([str(simulator_exe), "--headless"], simulator_exe.parent, "simulator", os.environ.copy())
        else:
            self.simulator = self._spawn(self._runtime_command("--simulator"), self.root, "simulator", os.environ.copy())
        env = os.environ.copy()
        env["FG_HOST"] = host
        env["FG_PORT"] = str(port)
        self.service = self._spawn(self._runtime_command("--service"), self.root, "launcher", env)
        self.stop_button.state(["!disabled"])
        self.start_button.state(["disabled"])
        threading.Thread(target=self._wait_ready, daemon=True).start()

    def _wait_ready(self) -> None:
        health_url = self.console_url + "health"
        for _ in range(120):
            if self.service is None or self.service.poll() is not None:
                self.window.after(0, lambda: self._failed("服务进程已退出，请检查 logs/launcher.err.log。"))
                return
            try:
                with urllib.request.urlopen(health_url, timeout=2) as response:
                    body = response.read().decode("utf-8")
                if '"status":"READY"' in body.replace(" ", ""):
                    self.window.after(0, self._ready)
                    return
            except Exception:
                pass
            time.sleep(0.5)
        self.window.after(0, lambda: self._failed("服务启动超时，请检查日志。"))

    def _ready(self) -> None:
        self.status.set("服务已启动")
        self.detail.set(f"控制台地址：{self.console_url}\n监听地址：{self.host.get()}:{self.port.get()}。关闭此窗口会停止应用和推流服务。")
        self.start_button.state(["disabled"])
        self.stop_button.state(["!disabled"])
        self.open_button.state(["!disabled"])

    def _failed(self, message: str) -> None:
        self.status.set("启动失败")
        self.detail.set(message)
        self.start_button.state(["!disabled"])
        self.stop_button.state(["disabled"])
        self.open_button.state(["disabled"])
        self._set_network_enabled(True)

    def _kill_group(self, process: subprocess.Popen[bytes] | None) -> None:
        if not process or process.poll() is not None:
            return
        try:
            os.killpg(os.getpgid(process.pid), signal.SIGTERM)
        except ProcessLookupError:
            return
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            try:
                os.killpg(os.getpgid(process.pid), signal.SIGKILL)
            except ProcessLookupError:
                pass

    def stop(self) -> None:
        self.status.set("正在停止服务…")
        self.detail.set("正在回收应用进程、模块和推流工具。")
        self.window.update_idletasks()
        self._kill_group(self.service)
        self._kill_group(self.simulator)
        self.service = None
        self.simulator = None
        self.status.set("服务已停止")
        self.detail.set("可以修改监听地址后再次启动。")
        self.start_button.state(["!disabled"])
        self.stop_button.state(["disabled"])
        self.open_button.state(["disabled"])
        self._set_network_enabled(True)

    def open_console(self) -> None:
        webbrowser.open(self.console_url)

    def close(self) -> None:
        self.stop()
        self.window.destroy()

    def run(self) -> None:
        self.window.mainloop()


def main(root: Path) -> None:
    lock = acquire_launcher_lock()
    if not lock:
        return
    try:
        LauncherWindow(root).run()
    finally:
        fcntl.flock(lock.fileno(), fcntl.LOCK_UN)
        lock.close()
