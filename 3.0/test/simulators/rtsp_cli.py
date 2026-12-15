from __future__ import annotations

import os
import subprocess
import sys
import time
import traceback
from pathlib import Path

from dotenv import load_dotenv

FROZEN = bool(getattr(sys, "frozen", False))
ROOT = Path(sys.executable).resolve().parent if FROZEN else Path(__file__).resolve().parents[2]
if FROZEN:
    # Avoid the Conda Tcl library override issue in PyInstaller windowed mode.
    os.environ.pop("TCL_LIBRARY", None)
    os.environ.pop("TK_LIBRARY", None)
load_dotenv(ROOT / ".env")


def _write_fatal(exc_type, exc_value, exc_tb) -> None:
    try:
        logs = ROOT / "test" / "artifacts" / "logs"
        logs.mkdir(parents=True, exist_ok=True)
        with (logs / "gui.fatal.log").open("a", encoding="utf-8") as handle:
            traceback.print_exception(exc_type, exc_value, exc_tb, file=handle)
    finally:
        raise SystemExit(1)


sys.excepthook = _write_fatal

from simulators import rtsp_source  # noqa: E402


class SimulatorWindow:
    def __init__(self, root: Path):
        import tkinter as tk
        from tkinter import messagebox, ttk

        self.tk = tk
        self.messagebox = messagebox
        self.root = root
        self.runtime = rtsp_source.SimulatorRuntime()
        self.running_state = False
        self.active_channels = "4"
        self.window = tk.Tk()
        self.window.title("FactoryGuard RTSP 模拟推流")
        self.window.geometry("640x520")
        self.window.minsize(600, 480)
        self.window.protocol("WM_DELETE_WINDOW", self.close)
        self.status = tk.StringVar(value="未启动")
        self.detail = tk.StringVar(value="点击“启动推流”开始 RTSP 测试源。")
        self.channels = tk.StringVar(value="4")
        self._build(ttk)
        self.window.after(500, self.poll)

    def _build(self, ttk) -> None:
        style = ttk.Style(self.window)
        style.configure("Title.TLabel", font=("DejaVu Sans", 20, "bold"), foreground="#102a43")
        style.configure("Sub.TLabel", font=("DejaVu Sans", 10), foreground="#667085")
        style.configure("Status.TLabel", font=("DejaVu Sans", 12, "bold"), foreground="#b42318")
        style.configure("Primary.TButton", font=("DejaVu Sans", 10, "bold"), padding=(18, 10))
        style.configure("Secondary.TButton", font=("DejaVu Sans", 10), padding=(18, 10))

        frame = ttk.Frame(self.window, padding=24)
        frame.pack(fill="both", expand=True)
        ttk.Label(frame, text="FactoryGuard RTSP 模拟推流", style="Title.TLabel").pack(anchor="w")
        ttk.Label(frame, text="MediaMTX · 测试录像 · ONVIF 发现", style="Sub.TLabel").pack(anchor="w", pady=(4, 18))
        ttk.Separator(frame).pack(fill="x", pady=(0, 18))

        settings = ttk.LabelFrame(frame, text="推流设置", padding=12)
        settings.pack(fill="x")
        settings.columnconfigure(1, weight=1)
        ttk.Label(settings, text="通道数").grid(row=0, column=0, sticky="w", padx=(0, 12), pady=4)
        self.channel_box = ttk.Spinbox(settings, from_=1, to=4, textvariable=self.channels, width=8)
        self.channel_box.grid(row=0, column=1, sticky="w", pady=4)
        ttk.Label(settings, text="使用 videos 目录中的测试录像，自动循环推流。", style="Sub.TLabel").grid(
            row=1, column=0, columnspan=2, sticky="w", pady=(8, 0)
        )

        ttk.Label(frame, textvariable=self.status, style="Status.TLabel").pack(anchor="w", pady=(18, 0))
        ttk.Label(frame, textvariable=self.detail, style="Sub.TLabel", wraplength=570, justify="left").pack(
            anchor="w", pady=(6, 16)
        )

        actions = ttk.Frame(frame)
        actions.pack(fill="x")
        self.start_button = ttk.Button(actions, text="启动推流", style="Primary.TButton", command=self.start)
        self.stop_button = ttk.Button(actions, text="停止推流", style="Secondary.TButton", command=self.stop)
        self.log_button = ttk.Button(actions, text="打开日志目录", style="Secondary.TButton", command=self.open_logs)
        self.start_button.pack(side="left")
        self.stop_button.pack(side="left", padx=8)
        self.log_button.pack(side="left")
        self.stop_button.state(["disabled"])

        urls = ttk.LabelFrame(frame, text="推流地址", padding=12)
        urls.pack(fill="x", pady=(18, 0))
        for index in range(1, 5):
            ttk.Label(urls, text=f"rtsp://127.0.0.1:8554/ch{index}", font=("DejaVu Sans Mono", 10)).grid(
                row=index - 1, column=0, sticky="w", pady=2
            )

        ttk.Label(
            frame,
            text="主程序启动器运行时已经自动启动推流；重复打开本工具会提示端口占用。",
            style="Sub.TLabel",
            wraplength=570,
        ).pack(anchor="w", pady=(16, 0))

    def _set_running_controls(self, running: bool) -> None:
        self.start_button.state(["disabled"] if running else ["!disabled"])
        self.stop_button.state(["!disabled"] if running else ["disabled"])
        self.channel_box.state(["disabled"] if running else ["!disabled"])

    def start(self) -> None:
        if self.runtime.running():
            return
        try:
            channels = int(self.channels.get().strip())
        except ValueError:
            self.messagebox.showwarning("通道数错误", "通道数必须是 1 到 4。")
            return
        self.active_channels = str(channels)
        self.status.set("正在启动…")
        self.detail.set(f"正在准备 {channels} 路 RTSP 测试源。")
        self.window.update_idletasks()
        self.runtime = rtsp_source.SimulatorRuntime(channels=channels)
        code, message = self.runtime.start()
        if code:
            self.status.set("启动失败")
            self.detail.set(message)
            self.messagebox.showerror("无法启动推流", message)
            self._set_running_controls(False)
            return
        self.running_state = True
        self.status.set("运行中")
        self.detail.set(f"{self.active_channels} 路 RTSP 测试源正在运行。点击“停止推流”或关闭窗口即可停止。")
        self._set_running_controls(True)

    def stop(self) -> None:
        if self.runtime.running() or self.runtime.publishers:
            self.status.set("正在停止…")
            self.window.update_idletasks()
        self.runtime.stop()
        self.running_state = False
        self.status.set("未启动")
        self.detail.set("推流已停止。点击“启动推流”可重新开始。")
        self._set_running_controls(False)

    def poll(self) -> None:
        if self.running_state and not (self.runtime.running() and self.runtime.publishers_running()):
            self.running_state = False
            self.runtime.stop()
            self.status.set("已停止")
            self.detail.set("推流进程已结束。请检查 logs 目录中的日志。")
            self._set_running_controls(False)
        self.window.after(700, self.poll)

    def open_logs(self) -> None:
        logs = self.root / "logs"
        logs.mkdir(parents=True, exist_ok=True)
        try:
            subprocess.Popen(
                ["xdg-open", str(logs)],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                start_new_session=True,
            )
        except OSError:
            pass

    def close(self) -> None:
        self.runtime.stop()
        self.window.destroy()

    def run(self) -> int:
        self.window.mainloop()
        return 0


def smoke_test() -> int:
    logs = ROOT / "test" / "artifacts" / "logs"
    logs.mkdir(parents=True, exist_ok=True)
    result = logs / "gui-smoke.log"
    window = SimulatorWindow(ROOT)
    window.window.withdraw()
    try:
        window.channels.set("1")
        window.start()
        for _ in range(10):
            window.window.update()
            time.sleep(0.5)
        started = window.runtime.running() and rtsp_source._port_in_use(8554)
        window.stop()
        for _ in range(5):
            window.window.update()
            time.sleep(0.3)
        stopped = not rtsp_source._port_in_use(8554)
        result.write_text(f"started={started}\nstopped={stopped}\nstatus={window.status.get()}\n", encoding="utf-8")
        return 0 if started and stopped else 1
    finally:
        window.runtime.stop()
        window.window.destroy()


def main() -> int:
    if "--smoke-test" in sys.argv[1:]:
        return smoke_test()
    if "--headless" in sys.argv[1:]:
        args = [value for value in sys.argv[1:] if value != "--headless"]
        return rtsp_source.main(args)
    return SimulatorWindow(ROOT).run()


if __name__ == "__main__":
    raise SystemExit(main())
