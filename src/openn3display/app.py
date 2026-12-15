# SPDX-License-Identifier: MIT
"""Sleek, minimalistic native dark desktop GUI for OpenN3Display (83 FPS Win32 resize).

Focuses exclusively on the verified zero-/vendor-write VIDEO0 zero-copy pipeline
(25-30 ms with native DXGI->D3D11 NVENC). Legacy OMX /vendor tooling remains
available via the headless CLI (`openn3display --help`) and documented in docs/.
"""

from __future__ import annotations

import ctypes
from dataclasses import replace
from datetime import datetime
from pathlib import Path
import queue
import subprocess
import sys
import threading
import time
import tkinter as tk
from tkinter import messagebox, ttk

from . import __app_name__, __version__
from .analog import FPV_BANDS, AnalogController, channel_freq_mhz
from .config import StreamConfig, load_settings, save_settings
from .device import DeviceController, DeviceStatus
from .diagnostics import RotatingLogWriter, export_support_bundle, log_file_path
from .gpu_probe import detect_best_encoder
from .state import AppState, DeviceTaskRunner, StateMachine
from .streamer import StreamStats, StreamWorker

# Minimalistic OLED-obsidian dark palette
BG_ROOT = "#0d1117"
BG_CARD = "#161b22"
BG_WELL = "#0b0e14"
BORDER = "#262c36"
FG_PRIMARY = "#f0f6fc"
FG_SECONDARY = "#8b949e"
FG_MUTED = "#6e7681"
ACCENT_BLUE = "#2f81f7"
ACCENT_BLUE_H = "#1f6feb"
ACCENT_GREEN = "#238636"
ACCENT_GREEN_H = "#2ea043"
ACCENT_AMBER = "#d29922"
ACCENT_RED = "#da3633"
ACCENT_RED_H = "#b62324"
BTN_GHOST = "#21262d"
BTN_GHOST_H = "#30363d"

TRANSPORT_LABELS: dict[str, str] = {
    "RNDIS USB (Fastest, 25-30 ms)": "rndis-tcp",
    "USB Plug-and-Play (No IP Setup)": "usb-adb",
}
TRANSPORT_TO_LABEL: dict[str, str] = {v: k for k, v in TRANSPORT_LABELS.items()}


class OpenN3DisplayApp(tk.Tk):
    def __init__(self) -> None:
        super().__init__()
        self.title(f"{__app_name__} v{__version__}")
        self.geometry("880x670")
        self.minsize(760, 560)
        self.configure(bg=BG_ROOT)
        self._apply_dark_theme()

        settings_warnings: list[str] = []
        self.cfg = load_settings(on_warn=settings_warnings.append)
        self.cfg.receiver_backend = "video0"

        self._destroyed = False
        self._log_queue: queue.Queue[str] = queue.Queue(maxsize=500)
        self._file_logger = RotatingLogWriter()
        self._file_logger.write(f"=== {__app_name__} v{__version__} session started ===")
        for warn in settings_warnings:
            self._log(f"WARNING: {warn}")
        self._stats_queue: queue.Queue[StreamStats] = queue.Queue(maxsize=16)
        self._stream_worker: StreamWorker | None = None
        self._started_device = False
        self._fsm = StateMachine(on_change=self._on_fsm_state_changed)
        self._tasks = DeviceTaskRunner(self._fsm)
        self._resizing_until = 0.0
        self._last_win_size = (0, 0)
        self._resize_hidden = False
        self._resize_restore_id: str | None = None
        self._hotkey_registered = False
        self._device_action_buttons: list[tk.Button] = []

        # Background activity loader state (ref-counted for concurrent tasks)
        self._busy_seq = 0
        self._busy_tasks: dict[int, str] = {}
        self._loader_after_id: str | None = None
        self._loader_phase = 0
        self._spinner_frames = ("⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏")

        # Interactive first-time setup checklist state
        self._checklist_expanded = True
        self._checklist_user_toggled = False
        self._last_status: DeviceStatus | None = None
        self._last_mi04_state = "unknown"
        self._last_mi04_str = "Checking..."
        self._last_persist_ok = False
        self._last_persist_str = "unknown"
        self._last_analog_status: dict[str, object] = {}
        self._status_epoch = 0
        self._status_refresh_pending = False

        self._build_ui()
        self._apply_cfg_to_ui(self.cfg)
        self._register_global_hotkey()
        self.bind("<Configure>", self._on_root_configure)
        self.protocol("WM_DELETE_WINDOW", self._on_close)
        self.after(100, self._drain_queues)
        self.after(400, self._refresh_status_async)
        self.after(700, self._probe_gpu_async)

    @property
    def _closing(self) -> bool:
        return self._fsm.is_closing

    @property
    def _streaming(self) -> bool:
        return self._fsm.is_streaming_lifecycle

    def _on_fsm_state_changed(self, state: AppState, label: str) -> None:
        """Central UI sync driven by StateMachine transitions."""
        if state == AppState.CLOSING:
            return

        def _apply() -> None:
            if state == AppState.IDLE:
                self._set_device_ops_enabled(True)
                self.btn_stop.configure(state="disabled")
                self._set_badge("IDLE", BTN_GHOST, FG_SECONDARY)
            elif state == AppState.STREAMING:
                self._set_device_ops_enabled(False)
                self.btn_stop.configure(state="normal")
                self._set_badge(label or "LIVE", ACCENT_GREEN)
            elif state in (AppState.PREPARING_RECEIVER, AppState.STOPPING, AppState.RESTORING_STOCK):
                self._set_device_ops_enabled(False)
                self.btn_stop.configure(state="normal" if state == AppState.PREPARING_RECEIVER else "disabled")
                self._set_badge(label, "#9e6a03")
            else:
                self._set_device_ops_enabled(False)
                self.btn_stop.configure(state="disabled")
                self._set_badge(label, "#9e6a03")

        self._safe_after(0, _apply)

    def _apply_dark_theme(self) -> None:
        """Configure minimalistic dark ttk combobox styling and Win10/11 DWM dark titlebar."""
        style = ttk.Style(self)
        try:
            style.theme_use("clam")
        except tk.TclError:
            pass
        style.configure(
            "Dark.TCombobox",
            fieldbackground=BG_WELL,
            background=BTN_GHOST,
            foreground=FG_PRIMARY,
            arrowcolor=FG_SECONDARY,
            bordercolor=BORDER,
            lightcolor=BTN_GHOST,
            darkcolor=BG_WELL,
            padding=(8, 5),
        )
        style.map(
            "Dark.TCombobox",
            fieldbackground=[("readonly", BG_WELL)],
            foreground=[("readonly", FG_PRIMARY)],
            selectbackground=[("readonly", ACCENT_BLUE)],
            selectforeground=[("readonly", "#ffffff")],
        )
        style.configure(
            "Dark.Vertical.TScrollbar",
            troughcolor=BG_ROOT,
            background=BTN_GHOST,
            bordercolor=BG_ROOT,
            arrowcolor=FG_MUTED,
            darkcolor=BTN_GHOST,
            lightcolor=BTN_GHOST,
            gripcount=0,
            width=10,
        )
        style.map(
            "Dark.Vertical.TScrollbar",
            background=[("active", BTN_GHOST_H), ("pressed", FG_MUTED)],
        )
        self.option_add("*TCombobox*Listbox.background", BG_CARD)
        self.option_add("*TCombobox*Listbox.foreground", FG_PRIMARY)
        self.option_add("*TCombobox*Listbox.selectBackground", ACCENT_BLUE)
        self.option_add("*TCombobox*Listbox.selectForeground", "#ffffff")

        if sys.platform == "win32":
            try:
                self.update_idletasks()
                hwnd = ctypes.windll.user32.GetParent(self.winfo_id())
                val = ctypes.c_int(1)
                for attr in (20, 19):
                    ctypes.windll.dwmapi.DwmSetWindowAttribute(
                        hwnd, attr, ctypes.byref(val), ctypes.sizeof(val)
                    )
            except Exception:
                pass

    def _mk_button(
        self,
        parent: tk.Misc,
        *,
        text: str,
        command,
        bg: str = BTN_GHOST,
        hover: str = BTN_GHOST_H,
        fg: str = FG_PRIMARY,
        bold: bool = False,
        padx: int = 14,
        pady: int = 7,
        state: str = "normal",
    ) -> tk.Button:
        btn = tk.Button(
            parent,
            text=text,
            command=command,
            bg=bg,
            fg=fg,
            activebackground=hover,
            activeforeground=fg,
            disabledforeground=FG_MUTED,
            relief="flat",
            bd=0,
            highlightthickness=0,
            cursor="hand2",
            padx=padx,
            pady=pady,
            state=state,
            font=("Segoe UI", 9, "bold" if bold else "normal"),
        )
        btn._normal_bg = bg  # type: ignore[attr-defined]
        btn._hover_bg = hover  # type: ignore[attr-defined]
        btn.bind("<Enter>", lambda _e, b=btn: b.configure(bg=b._hover_bg) if str(b["state"]) == "normal" else None)
        btn.bind("<Leave>", lambda _e, b=btn: b.configure(bg=b._normal_bg))
        return btn

    def _mk_check(self, parent: tk.Misc, *, text: str, variable: tk.BooleanVar, bg: str) -> tk.Checkbutton:
        return tk.Checkbutton(
            parent,
            text=text,
            variable=variable,
            bg=bg,
            fg=FG_SECONDARY,
            activebackground=bg,
            activeforeground=FG_PRIMARY,
            selectcolor=BG_WELL,
            highlightthickness=0,
            bd=0,
            font=("Segoe UI", 9),
        )

    # ------------------------------------------------------------------ UI --

    def _build_ui(self) -> None:
        # Unified minimalistic top navigation bar
        topbar = tk.Frame(self, bg=BG_CARD, highlightthickness=0, bd=0)
        topbar.pack(fill="x")

        tk.Label(
            topbar,
            text=__app_name__,
            bg=BG_CARD,
            fg=FG_PRIMARY,
            font=("Segoe UI", 14, "bold"),
        ).pack(side="left", padx=(20, 22), pady=13)

        nav = tk.Frame(topbar, bg=BG_CARD, highlightthickness=0, bd=0)
        nav.pack(side="left", pady=10)

        self.badge_status = tk.Label(
            topbar,
            text="●  IDLE",
            bg=BTN_GHOST,
            fg=FG_SECONDARY,
            font=("Segoe UI", 9, "bold"),
            padx=12,
            pady=4,
        )
        self.badge_status.pack(side="right", padx=(8, 20), pady=12)

        self.lbl_busy = tk.Label(
            topbar,
            text="",
            bg=BG_CARD,
            fg=ACCENT_BLUE,
            font=("Segoe UI", 9),
            anchor="e",
        )
        self.lbl_busy.pack(side="right", padx=(8, 4), pady=12)

        # Animated 3px indeterminate progress strip under header (renders as subtle border when idle)
        self._loader_canvas = tk.Canvas(
            self, bg=BORDER, height=3, highlightthickness=0, bd=0
        )
        self._loader_canvas.pack(fill="x")
        self._loader_bar = self._loader_canvas.create_rectangle(0, 0, 0, 3, fill=ACCENT_BLUE, outline="")

        # Main content area
        shell = tk.Frame(self, bg=BG_ROOT, highlightthickness=0, bd=0)
        shell.pack(fill="both", expand=True, padx=20, pady=16)

        self._tab_container = tk.Frame(shell, bg=BG_ROOT, highlightthickness=0, bd=0)
        self._tab_container.pack(fill="both", expand=True)

        self._resize_placeholder = tk.Frame(shell, bg=BG_ROOT, highlightthickness=0, bd=0)

        self._tab_frames: dict[str, tk.Frame] = {}
        self._tab_buttons: dict[str, tk.Button] = {}
        self._active_tab = ""

        for name in ("Stream", "Analog", "Device", "Logs"):
            btn = self._mk_button(
                nav,
                text=name,
                bg=BG_CARD,
                hover=BTN_GHOST,
                fg=FG_SECONDARY,
                padx=14,
                pady=5,
                command=lambda n=name: self._select_tab(n),
            )
            btn.pack(side="left", padx=(0, 4))
            self._tab_buttons[name] = btn
            self._tab_frames[name] = tk.Frame(self._tab_container, bg=BG_ROOT, highlightthickness=0, bd=0)

        self.tab_stream = self._tab_frames["Stream"]
        self.tab_analog = self._tab_frames["Analog"]
        self.tab_device = self._tab_frames["Device"]
        self.tab_logs = self._tab_frames["Logs"]

        self._build_stream_tab()
        self._build_analog_tab()
        self._build_device_tab()
        self._build_logs_tab()
        self._select_tab("Stream")

    def _select_tab(self, name: str) -> None:
        if self._active_tab == name:
            return
        for tname, frame in self._tab_frames.items():
            btn = self._tab_buttons[tname]
            if tname == name:
                frame.pack(fill="both", expand=True)
                btn._normal_bg = BTN_GHOST  # type: ignore[attr-defined]
                btn._hover_bg = BTN_GHOST_H  # type: ignore[attr-defined]
                btn.configure(bg=BTN_GHOST, fg=FG_PRIMARY, font=("Segoe UI", 9, "bold"))
            else:
                frame.pack_forget()
                btn._normal_bg = BG_CARD  # type: ignore[attr-defined]
                btn._hover_bg = BTN_GHOST  # type: ignore[attr-defined]
                btn.configure(bg=BG_CARD, fg=FG_SECONDARY, font=("Segoe UI", 9, "normal"))
        self._active_tab = name
        if name == "Analog":
            self._refresh_analog_status_async()

    def _build_stream_tab(self) -> None:
        # Auto-hiding scrollable viewport so nothing is ever clipped on smaller windows or high DPI
        self._stream_canvas = tk.Canvas(
            self.tab_stream, bg=BG_ROOT, highlightthickness=0, bd=0
        )
        self._stream_scrollbar = ttk.Scrollbar(
            self.tab_stream,
            orient="vertical",
            command=self._stream_canvas.yview,
            style="Dark.Vertical.TScrollbar",
        )
        self._stream_canvas.configure(yscrollcommand=self._stream_scrollbar.set)
        self._stream_canvas.pack(side="left", fill="both", expand=True)

        body = tk.Frame(self._stream_canvas, bg=BG_ROOT, highlightthickness=0, bd=0)
        self._stream_body = body
        self._stream_window = self._stream_canvas.create_window((0, 0), window=body, anchor="nw")
        self._stream_sb_visible = False

        def _sync_stream_scroll(_event: tk.Event | None = None) -> None:
            if self._closing:
                return
            try:
                cw = self._stream_canvas.winfo_width()
                ch = self._stream_canvas.winfo_height()
                if cw > 10:
                    self._stream_canvas.itemconfigure(self._stream_window, width=cw)
                req_h = body.winfo_reqheight()
                self._stream_canvas.configure(scrollregion=(0, 0, max(cw, 1), max(req_h, ch, 1)))
                need_sb = req_h > ch + 2 and ch > 20
                if need_sb and not self._stream_sb_visible:
                    self._stream_scrollbar.pack(side="right", fill="y", padx=(4, 0))
                    self._stream_sb_visible = True
                elif not need_sb and self._stream_sb_visible:
                    self._stream_scrollbar.pack_forget()
                    self._stream_canvas.yview_moveto(0.0)
                    self._stream_sb_visible = False
            except tk.TclError:
                pass

        self._sync_stream_scroll = _sync_stream_scroll
        body.bind("<Configure>", _sync_stream_scroll)
        self._stream_canvas.bind("<Configure>", _sync_stream_scroll)

        def _on_mousewheel(event: tk.Event) -> None:
            if self._active_tab == "Stream" and self._stream_sb_visible:
                delta = -1 if event.delta > 0 else 1
                self._stream_canvas.yview_scroll(delta, "units")

        self.bind_all("<MouseWheel>", _on_mousewheel)

        # 4 minimalistic KPI metric cards
        cards = tk.Frame(body, bg=BG_ROOT, highlightthickness=0, bd=0)
        cards.pack(fill="x", pady=(0, 10))
        cards.grid_columnconfigure((0, 1, 2, 3), weight=1, uniform="kpi")

        self.val_fps = self._stat_card(cards, 0, "FPS", "0.0")
        self.val_mbps = self._stat_card(cards, 1, "BITRATE", "0.0 Mbps")
        self.val_send = self._stat_card(cards, 2, "TCP SEND", "0.00 ms")
        self.val_frames = self._stat_card(cards, 3, "FRAMES / IDR", "0 / 0")

        # Hero Start / Stop action card
        hero = tk.Frame(body, bg=BG_CARD, highlightthickness=1, highlightbackground=BORDER, bd=0)
        hero.pack(fill="x", pady=(0, 10))

        self.btn_start = self._mk_button(
            hero,
            text="▶  Start Streaming",
            bg=ACCENT_GREEN,
            hover=ACCENT_GREEN_H,
            bold=True,
            padx=22,
            pady=9,
            command=self._on_start_stream,
        )
        self.btn_start.pack(side="left", padx=(16, 8), pady=12)

        self.btn_stop = self._mk_button(
            hero,
            text="■  Stop & Restore",
            bg=ACCENT_RED,
            hover=ACCENT_RED_H,
            padx=18,
            pady=9,
            state="disabled",
            command=self._on_stop_stream,
        )
        self.btn_stop.pack(side="left", padx=4, pady=12)

        meta = tk.Frame(hero, bg=BG_CARD, highlightthickness=0, bd=0)
        meta.pack(side="right", padx=16, pady=8)
        self.lbl_gpu_hint = tk.Label(
            meta, text="GPU: detecting...", bg=BG_CARD, fg=FG_PRIMARY, font=("Segoe UI", 9, "bold"), anchor="e"
        )
        self.lbl_gpu_hint.pack(anchor="e")
        tk.Label(
            meta, text="VIDEO0 Zero-Copy · Ctrl+Alt+S Toggle", bg=BG_CARD, fg=FG_MUTED, font=("Segoe UI", 8), anchor="e"
        ).pack(anchor="e")

        # Interactive First-Time Setup Checklist (auto-collapses once ready)
        self._build_checklist_card(body)

        # Compact 2-column configuration card so all controls & buttons fit cleanly on one screen
        settings = tk.Frame(body, bg=BG_CARD, highlightthickness=1, highlightbackground=BORDER, bd=0)
        settings.pack(fill="x", pady=(0, 4))
        settings.grid_columnconfigure(1, weight=3)
        settings.grid_columnconfigure(3, weight=2)

        tk.Label(
            settings,
            text="CONFIGURATION",
            bg=BG_CARD,
            fg=FG_MUTED,
            font=("Segoe UI", 8, "bold"),
        ).grid(row=0, column=0, columnspan=4, sticky="w", padx=16, pady=(12, 6))

        self.var_transport_label = tk.StringVar()
        self.var_transport_label.trace_add("write", lambda *_: self._refresh_checklist_view())
        self.var_bitrate = tk.StringVar()
        self.var_output_idx = tk.StringVar()
        self.var_mode = tk.StringVar()
        self.var_show_hud = tk.BooleanVar()

        self._grid_combo(
            settings, 1, 0, "Connection", self.var_transport_label, list(TRANSPORT_LABELS.keys()), readonly=True
        )
        self._grid_combo(
            settings,
            1,
            2,
            "Encoder",
            self.var_mode,
            ["auto", "dxgi-nvenc", "d3d11-nvenc", "qsv-zc", "amf-d3d11"],
            readonly=True,
        )
        self._grid_combo(settings, 2, 0, "Bitrate", self.var_bitrate, ["8M", "12M", "16M", "20M"], readonly=False)
        self._grid_combo(settings, 2, 2, "Monitor", self.var_output_idx, ["0", "1", "2", "3"], readonly=True)

        self._mk_check(
            settings,
            text="Show native on-goggles Battery % & SoC Temp OSD (invisible on PC)",
            variable=self.var_show_hud,
            bg=BG_CARD,
        ).grid(row=3, column=0, columnspan=4, sticky="w", padx=16, pady=(8, 4))

        footer = tk.Frame(settings, bg=BG_CARD, highlightthickness=0, bd=0)
        footer.grid(row=4, column=0, columnspan=4, sticky="ew", padx=16, pady=(8, 12))

        self._mk_button(
            footer, text="Save Settings", bg=ACCENT_BLUE, hover=ACCENT_BLUE_H, padx=16, pady=6, command=self._on_save_settings
        ).pack(side="left")
        self.btn_restore_quick = self._mk_button(
            footer, text="Restore Stock UI", bg=BTN_GHOST, hover=BTN_GHOST_H, padx=14, pady=6, command=self._on_force_restore
        )
        self.btn_restore_quick.pack(side="right")
        self._device_action_buttons.extend([self.btn_start, self.btn_restore_quick])

    def _build_analog_tab(self) -> None:
        # 4 minimalistic Analog KPI status cards (matching Stream tab)
        acards = tk.Frame(self.tab_analog, bg=BG_ROOT, highlightthickness=0, bd=0)
        acards.pack(fill="x", pady=(0, 10))
        acards.grid_columnconfigure((0, 1, 2, 3), weight=1, uniform="akpi")

        self.val_analog_state = self._stat_card(acards, 0, "ANALOG STATUS", "IDLE (O4)")
        self.val_analog_chan = self._stat_card(acards, 1, "CHANNEL", "R5 · 5806")
        self.val_analog_rf = self._stat_card(acards, 2, "SPARROW2 RF", "Stock O4")
        self.val_analog_menu = self._stat_card(acards, 3, "NATIVE MENU", "Checking...")
        for lbl in (self.val_analog_state, self.val_analog_chan, self.val_analog_rf, self.val_analog_menu):
            lbl.configure(font=("Segoe UI", 15, "bold"))

        # Hero Analog Start / Stop / Synth card
        hero = tk.Frame(self.tab_analog, bg=BG_CARD, highlightthickness=1, highlightbackground=BORDER, bd=0)
        hero.pack(fill="x", pady=(0, 10))

        self.btn_analog_start = self._mk_button(
            hero,
            text="▶  Start 5.8 GHz Analog",
            bg=ACCENT_GREEN,
            hover=ACCENT_GREEN_H,
            bold=True,
            padx=18,
            pady=9,
            command=self._on_analog_start,
        )
        self.btn_analog_start.pack(side="left", padx=(14, 6), pady=12)

        self.btn_analog_stop = self._mk_button(
            hero,
            text="■  Stop & Restore O4",
            bg=ACCENT_RED,
            hover=ACCENT_RED_H,
            padx=16,
            pady=9,
            command=self._on_analog_stop,
        )
        self.btn_analog_stop.pack(side="left", padx=4, pady=12)

        self.btn_analog_synth = self._mk_button(
            hero,
            text="Synth Color Bars (6s)",
            padx=12,
            pady=9,
            command=self._on_analog_synth,
        )
        self.btn_analog_synth.pack(side="left", padx=4, pady=12)

        self.btn_analog_dvr = self._mk_button(
            hero,
            text="●  Record DVR",
            padx=12,
            pady=9,
            command=self._on_analog_dvr_toggle,
        )
        self.btn_analog_dvr.pack(side="left", padx=4, pady=12)

        self.btn_analog_pull_dvr = self._mk_button(
            hero,
            text="Pull Last Clip",
            padx=10,
            pady=9,
            command=self._on_analog_pull_dvr,
        )
        self.btn_analog_pull_dvr.pack(side="left", padx=4, pady=12)

        meta = tk.Frame(hero, bg=BG_CARD, highlightthickness=0, bd=0)
        meta.pack(side="right", padx=14, pady=8)
        tk.Label(
            meta, text="NV12 · VIDEO0", bg=BG_CARD, fg=FG_PRIMARY, font=("Segoe UI", 9, "bold"), anchor="e"
        ).pack(anchor="e")
        tk.Label(
            meta, text="5D OK = Menu · Hold Back = O4", bg=BG_CARD, fg=FG_MUTED, font=("Segoe UI", 8), anchor="e"
        ).pack(anchor="e")

        # Guided Analog Setup Checklist (matching Stream tab's First-Time Setup Checklist)
        self._analog_chk_card = tk.Frame(self.tab_analog, bg=BG_CARD, highlightthickness=1, highlightbackground=BORDER, bd=0)
        self._analog_chk_card.pack(fill="x", pady=(0, 10))

        ahdr = tk.Frame(self._analog_chk_card, bg=BG_CARD, highlightthickness=0, bd=0)
        ahdr.pack(fill="x", padx=14, pady=(8, 4))
        tk.Label(
            ahdr, text="ANALOG SETUP CHECKLIST", bg=BG_CARD, fg=FG_MUTED, font=("Segoe UI", 8, "bold")
        ).pack(side="left")
        self.lbl_analog_chk_summary = tk.Label(
            ahdr, text="Checking goggles...", bg=BG_CARD, fg=FG_SECONDARY, font=("Segoe UI", 8, "bold")
        )
        self.lbl_analog_chk_summary.pack(side="left", padx=(10, 0))

        self._analog_chk_collapsed = False
        self.btn_analog_chk_toggle = self._mk_button(
            ahdr, text="Hide", bg=BTN_GHOST, hover=BTN_GHOST_H, padx=10, pady=2, command=self._toggle_analog_checklist
        )
        self.btn_analog_chk_toggle.pack(side="right")
        self._mk_button(
            ahdr, text="↻ Refresh", bg=BTN_GHOST, hover=BTN_GHOST_H, padx=10, pady=2, command=self._refresh_analog_status_async
        ).pack(side="right", padx=(0, 6))

        self._analog_chk_body = tk.Frame(self._analog_chk_card, bg=BG_CARD, highlightthickness=0, bd=0)
        self._analog_chk_body.pack(fill="x", padx=14, pady=(0, 8))

        self._analog_chk_rows: dict[str, tuple[tk.Label, tk.Label, tk.Button]] = {}
        asteps = [
            ("adb", "1. Enable ADB (Session) first — required to detect goggles status or install anything", "Enable ADB", self._on_enable_adb),
            ("persist", "2. Install Persistent Root — required for standalone Settings > Analog menu on cold boot", "Install Persistent Root", self._on_install_persist),
            ("menu", "3. Install Analog + Native Settings > Analog Menu (bundle + on-goggles menu)", "Install Analog + Menu", self._on_analog_install_menu),
        ]
        for key, text, btxt, cmd in asteps:
            row = tk.Frame(self._analog_chk_body, bg=BG_CARD, highlightthickness=0, bd=0)
            row.pack(fill="x", pady=1)
            ic = tk.Label(row, text="○", bg=BG_CARD, fg=FG_MUTED, font=("Segoe UI", 10, "bold"), width=2, anchor="w")
            ic.pack(side="left")
            lb = tk.Label(row, text=text, bg=BG_CARD, fg=FG_SECONDARY, font=("Segoe UI", 9), anchor="w")
            lb.pack(side="left", fill="x", expand=True, padx=(2, 8))
            bt = self._mk_button(row, text=btxt, bg=BTN_GHOST, hover=BTN_GHOST_H, padx=10, pady=2, command=cmd)
            bt.pack(side="right")
            self._analog_chk_rows[key] = (ic, lb, bt)

        # Band / Channel Tuner + Raceband Scanner card
        tuner = tk.Frame(self.tab_analog, bg=BG_CARD, highlightthickness=1, highlightbackground=BORDER, bd=0)
        tuner.pack(fill="x", pady=(0, 10))

        tk.Label(tuner, text="BAND", bg=BG_CARD, fg=FG_MUTED, font=("Segoe UI", 8, "bold")).pack(side="left", padx=(14, 6), pady=10)
        self.var_analog_band = tk.StringVar(value="R")
        self.var_analog_ch = tk.StringVar(value="5")
        self.lbl_analog_freq = tk.Label(tuner, text="5806 MHz", bg=BG_CARD, fg=ACCENT_BLUE, font=("Segoe UI", 9, "bold"), width=10)

        def _update_freq_lbl(*_args) -> None:
            try:
                f = channel_freq_mhz(self.var_analog_band.get(), int(self.var_analog_ch.get()))
                self.lbl_analog_freq.configure(text=f"{f} MHz")
            except Exception:
                self.lbl_analog_freq.configure(text="--- MHz")

        self.var_analog_band.trace_add("write", _update_freq_lbl)
        self.var_analog_ch.trace_add("write", _update_freq_lbl)

        ttk.Combobox(
            tuner, textvariable=self.var_analog_band, values=list(FPV_BANDS.keys()), width=5, state="readonly", style="Dark.TCombobox"
        ).pack(side="left", padx=(0, 10), pady=8)

        tk.Label(tuner, text="CH", bg=BG_CARD, fg=FG_MUTED, font=("Segoe UI", 8, "bold")).pack(side="left", padx=(0, 6), pady=10)
        ttk.Combobox(
            tuner, textvariable=self.var_analog_ch, values=[str(i) for i in range(1, 9)], width=5, state="readonly", style="Dark.TCombobox"
        ).pack(side="left", padx=(0, 10), pady=8)

        self.lbl_analog_freq.pack(side="left", padx=(0, 10))

        self.btn_analog_tune = self._mk_button(
            tuner, text="Tune Live", bg=ACCENT_BLUE, hover=ACCENT_BLUE_H, padx=14, pady=5, command=self._on_analog_tune
        )
        self.btn_analog_tune.pack(side="left", padx=4, pady=8)

        self.btn_analog_scan = self._mk_button(
            tuner, text="Scan Raceband (R1-R8)", padx=14, pady=5, command=self._on_analog_scan
        )
        self.btn_analog_scan.pack(side="right", padx=12, pady=8)

        # Unified On-Goggles Install & Clean Uninstall bar
        bundle = tk.Frame(self.tab_analog, bg=BG_CARD, highlightthickness=1, highlightbackground=BORDER, bd=0)
        bundle.pack(fill="x", pady=(0, 10))
        tk.Label(
            bundle,
            text="ON-GOGGLES INSTALL",
            bg=BG_CARD,
            fg=FG_SECONDARY,
            font=("Segoe UI", 8, "bold"),
        ).pack(side="left", padx=(14, 10), pady=10)

        self.btn_uninstall_all_analog = self._mk_button(
            bundle,
            text="Uninstall Everything (100% Stock)",
            bg="#5c2323",
            hover="#732b2b",
            padx=12,
            pady=5,
            command=self._on_uninstall_everything,
        )
        self.btn_uninstall_all_analog.pack(side="right", padx=(6, 12), pady=8)

        self.btn_menu_install = self._mk_button(
            bundle,
            text="Install Analog + Menu",
            bg=ACCENT_BLUE,
            hover=ACCENT_BLUE_H,
            padx=14,
            pady=5,
            command=self._on_analog_install_menu,
        )
        self.btn_menu_install.pack(side="right", padx=4, pady=8)

        self._device_action_buttons.extend([
            self.btn_analog_start,
            self.btn_analog_stop,
            self.btn_analog_synth,
            self.btn_analog_dvr,
            self.btn_analog_pull_dvr,
            self.btn_analog_tune,
            self.btn_analog_scan,
            self.btn_menu_install,
            self.btn_uninstall_all_analog,
        ])

        self.txt_analog_out = self._make_textbox(self.tab_analog, height_lines=14, font_size=9, expand=True)
        self._set_textbox(
            self.txt_analog_out,
            "Native 5.8 GHz Sparrow2 Analog FPV (DJI Goggles N3 fw 01.00.0900)\n"
            "-----------------------------------------------------------------\n"
            "- Zero /vendor writes, zero modem flash writes (100% volatile RAM-only hook).\n"
            "- Uses N3's built-in LHCP antennas (ANT2+ANT3) with automatic selection at startup.\n"
            "- No analog drone yet? Click 'Scan Raceband (R1-R8)' to see live 5 GHz Wi-Fi spikes\n"
            "  or 'Synth Color Bars (6s)' to verify 1080p60 direct /dev/dji_display rendering.\n"
            "- On-goggles 5D Joystick controls while in Analog mode:\n"
            "    Center (OK) = Open On-Screen Analog Settings Menu (Band, Channel, Auto-Scan, OSD, Exit)\n"
            "    Left/Right  = Quick-tune Channel (1-8) | Up/Down = Quick-tune Band (R/F/E/B/A)\n"
            "    Hold Back (1.2s) or Double-Tap Back = Exit back to Digital O4\n",
        )

    def _build_device_tab(self) -> None:
        top = tk.Frame(self.tab_device, bg=BG_CARD, highlightthickness=1, highlightbackground=BORDER, bd=0)
        top.pack(fill="x", pady=(0, 10))

        self._mk_button(top, text="Refresh", bg=ACCENT_BLUE, hover=ACCENT_BLUE_H, command=self._refresh_status_async).pack(
            side="left", padx=(12, 6), pady=10
        )
        self.btn_enable_adb = self._mk_button(
            top, text="Enable ADB", bg=ACCENT_GREEN, hover=ACCENT_GREEN_H, command=self._on_enable_adb
        )
        self.btn_enable_adb.pack(side="left", padx=5, pady=10)
        self._device_action_buttons.append(self.btn_enable_adb)

        self._mk_button(top, text="Auto-Setup RNDIS", command=self._on_assign_rndis).pack(side="left", padx=5, pady=10)
        self._mk_button(top, text="USB Driver (MI_04)", command=self._on_install_usb_driver).pack(side="left", padx=5, pady=10)
        self._mk_button(top, text="Detect GPU", command=self._probe_gpu_async).pack(side="left", padx=5, pady=10)
        self._mk_button(top, text="Device Logs", command=self._on_pull_device_logs).pack(side="left", padx=5, pady=10)

        self.btn_restore_dev = self._mk_button(
            top, text="Restore Stock UI", bg=ACCENT_RED, hover=ACCENT_RED_H, command=self._on_force_restore
        )
        self.btn_restore_dev.pack(side="right", padx=12, pady=10)
        self._device_action_buttons.append(self.btn_restore_dev)

        persist_bar = tk.Frame(self.tab_device, bg=BG_CARD, highlightthickness=1, highlightbackground=BORDER, bd=0)
        persist_bar.pack(fill="x", pady=(0, 12))
        tk.Label(
            persist_bar,
            text="PERSISTENT ROOT (auto-ADB on boot & required for standalone Settings > Analog menu)",
            bg=BG_CARD,
            fg=FG_SECONDARY,
            font=("Segoe UI", 8, "bold"),
        ).pack(side="left", padx=(14, 10), pady=10)
        self.btn_uninstall_all_dev = self._mk_button(
            persist_bar,
            text="Uninstall Everything (100% Stock)",
            bg="#5c2323",
            hover="#732b2b",
            padx=12,
            pady=5,
            command=self._on_uninstall_everything,
        )
        self.btn_uninstall_all_dev.pack(side="right", padx=(6, 12), pady=8)
        self.btn_install_persist = self._mk_button(
            persist_bar, text="Install Persistent Root", bg=ACCENT_GREEN, hover=ACCENT_GREEN_H, padx=12, pady=5, command=self._on_install_persist
        )
        self.btn_install_persist.pack(side="right", padx=4, pady=8)
        self._device_action_buttons.extend([self.btn_install_persist, self.btn_uninstall_all_dev])

        self.txt_status = self._make_textbox(self.tab_device, height_lines=8, font_size=10, expand=False)
        self.txt_dev_logs = self._make_textbox(self.tab_device, height_lines=10, font_size=9, expand=True)

    def _build_logs_tab(self) -> None:
        bar = tk.Frame(self.tab_logs, bg=BG_ROOT, highlightthickness=0, bd=0)
        bar.pack(fill="x", pady=(0, 8))
        tk.Label(bar, text="LIVE SESSION LOGS", bg=BG_ROOT, fg=FG_MUTED, font=("Segoe UI", 8, "bold")).pack(
            side="left", pady=4
        )
        tk.Label(
            bar,
            text=f"Auto-saved: {log_file_path()}",
            bg=BG_ROOT,
            fg=FG_MUTED,
            font=("Segoe UI", 8),
        ).pack(side="left", padx=(12, 0), pady=4)
        self._mk_button(bar, text="Clear", padx=12, pady=4, command=lambda: self.txt_logs.delete("1.0", "end")).pack(
            side="right"
        )
        self._mk_button(
            bar, text="Open Log Folder", padx=12, pady=4, command=self._on_open_log_folder
        ).pack(side="right", padx=(0, 6))
        self.btn_export_support = self._mk_button(
            bar,
            text="Export Support Bundle (.zip)",
            bg=ACCENT_BLUE,
            hover=ACCENT_BLUE_H,
            padx=12,
            pady=4,
            command=self._on_export_support_bundle,
        )
        self.btn_export_support.pack(side="right", padx=(0, 6))
        self.txt_logs = self._make_textbox(self.tab_logs, height_lines=20, font_size=9, expand=True)

    # ------------------------------------------------- Checklist & Loader --

    def _build_checklist_card(self, parent: tk.Misc) -> None:
        self._checklist_card = tk.Frame(
            parent, bg=BG_CARD, highlightthickness=1, highlightbackground=BORDER, bd=0
        )
        self._checklist_card.pack(fill="x", pady=(0, 14))

        hdr = tk.Frame(self._checklist_card, bg=BG_CARD, highlightthickness=0, bd=0)
        hdr.pack(fill="x", padx=16, pady=(10, 8))

        tk.Label(
            hdr,
            text="FIRST-TIME SETUP CHECKLIST",
            bg=BG_CARD,
            fg=FG_MUTED,
            font=("Segoe UI", 8, "bold"),
        ).pack(side="left")

        self.lbl_checklist_summary = tk.Label(
            hdr,
            text="Checking goggles connection...",
            bg=BG_CARD,
            fg=ACCENT_BLUE,
            font=("Segoe UI", 8, "bold"),
        )
        self.lbl_checklist_summary.pack(side="left", padx=(12, 0))

        self.btn_checklist_toggle = self._mk_button(
            hdr,
            text="Hide",
            bg=BTN_GHOST,
            hover=BTN_GHOST_H,
            padx=10,
            pady=2,
            command=self._toggle_checklist,
        )
        self.btn_checklist_toggle.pack(side="right")

        self.btn_checklist_refresh = self._mk_button(
            hdr,
            text="↻ Refresh",
            bg=BTN_GHOST,
            hover=BTN_GHOST_H,
            padx=10,
            pady=2,
            command=self._refresh_status_async,
        )
        self.btn_checklist_refresh.pack(side="right", padx=(0, 6))

        self._checklist_body = tk.Frame(self._checklist_card, bg=BG_CARD, highlightthickness=0, bd=0)
        self._checklist_body.pack(fill="x", padx=16, pady=(0, 10))

        self._chk_rows: dict[str, tuple[tk.Label, tk.Label, tk.Button]] = {}
        steps = [
            ("usb", "1. Connect Goggles & USB Driver (MI_04)", "Install Driver", self._on_install_usb_driver),
            ("adb", "2. Unlock Goggles ADB Session", "Enable ADB", self._on_enable_adb),
            ("net", "3. Setup RNDIS Network (25-30 ms) or switch to USB Plug-and-Play", "Setup RNDIS", self._on_assign_rndis),
            ("persist", "4. Optional: Install Persistent Root (auto-connect after reboot, no Zadig on other PCs)", "Install", self._on_install_persist),
        ]
        for key, default_text, btn_text, cmd in steps:
            row = tk.Frame(self._checklist_body, bg=BG_CARD, highlightthickness=0, bd=0)
            row.pack(fill="x", pady=2)
            icon = tk.Label(
                row,
                text="○",
                bg=BG_CARD,
                fg=FG_MUTED,
                font=("Segoe UI", 10, "bold"),
                width=2,
                anchor="w",
            )
            icon.pack(side="left")
            lbl = tk.Label(
                row,
                text=default_text,
                bg=BG_CARD,
                fg=FG_SECONDARY,
                font=("Segoe UI", 9),
                anchor="w",
            )
            lbl.pack(side="left", fill="x", expand=True, padx=(2, 8))
            btn = self._mk_button(
                row,
                text=btn_text,
                bg=BTN_GHOST,
                hover=BTN_GHOST_H,
                padx=10,
                pady=3,
                command=cmd,
            )
            btn.pack(side="right")
            self._device_action_buttons.append(btn)
            self._chk_rows[key] = (icon, lbl, btn)

    def _toggle_checklist(self) -> None:
        self._checklist_user_toggled = True
        self._set_checklist_expanded(not self._checklist_expanded)

    def _set_checklist_expanded(self, expanded: bool) -> None:
        if self._checklist_expanded == expanded:
            return
        self._checklist_expanded = expanded
        if expanded:
            self._checklist_body.pack(fill="x", padx=16, pady=(0, 10))
            self.btn_checklist_toggle.configure(text="Hide")
        else:
            self._checklist_body.pack_forget()
            self.btn_checklist_toggle.configure(text="Show")
        if hasattr(self, "_sync_stream_scroll"):
            self._safe_after(10, self._sync_stream_scroll)

    def _refresh_checklist_view(self) -> None:
        if not hasattr(self, "_chk_rows"):
            return
        st = self._last_status
        if st is None:
            return

        transport = TRANSPORT_LABELS.get(self.var_transport_label.get().strip(), "rndis-tcp")
        mi04_state = self._last_mi04_state

        # Step 1: USB connection + MI_04 WinUSB driver (bypassed if ADB is already active)
        step1_ok = st.adb_ok or mi04_state == "ok"
        icon1, lbl1, btn1 = self._chk_rows["usb"]
        if st.adb_ok:
            icon1.configure(text="✓", fg="#3fb950")
            lbl1.configure(text="1. Goggles connected over USB (ADB active)", fg=FG_SECONDARY)
            btn1.pack_forget()
        elif mi04_state == "ok":
            icon1.configure(text="✓", fg="#3fb950")
            lbl1.configure(text="1. Goggles connected & MI_04 WinUSB driver ready", fg=FG_SECONDARY)
            btn1.pack_forget()
        elif mi04_state == "disconnected":
            icon1.configure(text="○", fg="#d29922")
            lbl1.configure(
                text="1. Plug in powered-on Goggles N3 via USB-C (ensure OTG Wired Connection is OFF)",
                fg=FG_PRIMARY,
            )
            btn1.configure(text="Check Again", command=self._refresh_status_async)
            btn1.pack(side="right")
        else:
            icon1.configure(text="○", fg="#d29922")
            lbl1.configure(
                text="1. First time on this PC: install WinUSB driver on Interface 4 (MI_04)",
                fg=FG_PRIMARY,
            )
            btn1.configure(text="Install Driver", command=self._on_install_usb_driver)
            btn1.pack(side="right")

        # Step 2: ADB session
        step2_ok = st.adb_ok
        icon2, lbl2, btn2 = self._chk_rows["adb"]
        if step2_ok:
            suffix = " (Persistent Root)" if self._last_persist_ok else ""
            icon2.configure(text="✓", fg="#3fb950")
            lbl2.configure(text=f"2. Goggles ADB root session unlocked{suffix}", fg=FG_SECONDARY)
            btn2.pack_forget()
        else:
            icon2.configure(text="○", fg="#d29922")
            lbl2.configure(
                text="2. Enable ADB (Session) first — without ADB the app cannot detect goggles status, battery, or installed features",
                fg=FG_PRIMARY,
            )
            btn2.pack(side="right")

        # Step 3: Network link (RNDIS or USB Plug-and-Play)
        step3_ok = st.rndis_ok or transport == "usb-adb"
        icon3, lbl3, btn3 = self._chk_rows["net"]
        if st.rndis_ok:
            icon3.configure(text="✓", fg="#3fb950")
            lbl3.configure(text="3. RNDIS USB network ready (192.168.60.2 · fastest 25-30 ms)", fg=FG_SECONDARY)
            btn3.pack_forget()
        elif transport == "usb-adb":
            icon3.configure(text="✓", fg="#3fb950")
            lbl3.configure(text="3. Using USB Plug-and-Play transport (no static IP required)", fg=FG_SECONDARY)
            btn3.pack_forget()
        else:
            icon3.configure(text="○", fg="#d29922")
            lbl3.configure(
                text="3. Assign 192.168.60.1 to RNDIS adapter (fastest 25-30 ms) or switch to USB Plug-and-Play",
                fg=FG_PRIMARY,
            )
            btn3.pack(side="right")

        # Step 4: Optional Persistent Root
        icon4, lbl4, btn4 = self._chk_rows["persist"]
        if not st.adb_ok:
            icon4.configure(text="◌", fg=FG_MUTED)
            lbl4.configure(
                text="4. Enable ADB above to detect Persistent Root status",
                fg=FG_MUTED,
            )
            btn4.pack_forget()
        elif self._last_persist_ok:
            icon4.configure(text="✓", fg="#3fb950")
            lbl4.configure(
                text="4. Persistent Root armed — auto-enables ADB on boot & ready for standalone Settings > Analog menu",
                fg=FG_SECONDARY,
            )
            btn4.pack_forget()
        else:
            icon4.configure(text="◌", fg=FG_MUTED)
            lbl4.configure(
                text="4. Optional: Install Persistent Root (auto-ADB on reboot & required for standalone Settings > Analog menu)",
                fg=FG_MUTED,
            )
            btn4.pack(side="right")

        done_req = sum((step1_ok, step2_ok, step3_ok))
        if done_req == 3:
            self.lbl_checklist_summary.configure(
                text="✓ All set — Click Start Streaming or press Ctrl+Alt+S",
                fg="#3fb950",
            )
            if not self._checklist_user_toggled:
                self._set_checklist_expanded(False)
        else:
            self.lbl_checklist_summary.configure(
                text=f"{done_req} / 3 required steps ready",
                fg="#d29922",
            )
            if not self._checklist_user_toggled:
                self._set_checklist_expanded(True)

    def _begin_busy(self, label: str) -> int:
        self._busy_seq += 1
        token = self._busy_seq
        self._busy_tasks[token] = label
        self._update_busy_indicator()
        if self._loader_after_id is None:
            self._tick_loader()
        return token

    def _end_busy(self, token: int) -> None:
        self._busy_tasks.pop(token, None)
        self._update_busy_indicator()
        if not self._busy_tasks:
            if self._loader_after_id is not None:
                try:
                    self.after_cancel(self._loader_after_id)
                except tk.TclError:
                    pass
                self._loader_after_id = None
            try:
                self._loader_canvas.coords(self._loader_bar, 0, 0, 0, 3)
            except tk.TclError:
                pass

    def _update_busy_indicator(self) -> None:
        if self._closing:
            return
        try:
            if not self._busy_tasks:
                self.lbl_busy.configure(text="")
            else:
                latest_label = list(self._busy_tasks.values())[-1]
                frame = self._spinner_frames[self._loader_phase % len(self._spinner_frames)]
                self.lbl_busy.configure(text=f"{frame}  {latest_label}")
        except tk.TclError:
            pass

    def _tick_loader(self) -> None:
        if self._closing or not self._busy_tasks:
            self._loader_after_id = None
            return
        self._loader_phase = (self._loader_phase + 1) % 60
        if time.monotonic() >= self._resizing_until:
            try:
                w = max(self._loader_canvas.winfo_width(), 200)
                seg = max(int(w * 0.28), 80)
                pos = (self._loader_phase / 60.0) * (w + seg) - seg
                self._loader_canvas.coords(self._loader_bar, pos, 0, pos + seg, 3)
                latest_label = list(self._busy_tasks.values())[-1]
                frame = self._spinner_frames[(self._loader_phase // 2) % len(self._spinner_frames)]
                self.lbl_busy.configure(text=f"{frame}  {latest_label}")
            except tk.TclError:
                pass
        self._loader_after_id = self.after(40, self._tick_loader)

    # ------------------------------------------------------------ Helpers --

    def _make_textbox(self, parent: tk.Misc, *, height_lines: int, font_size: int, expand: bool) -> tk.Text:
        wrap = tk.Frame(parent, bg=BG_WELL, highlightthickness=1, highlightbackground=BORDER, bd=0)
        wrap.pack(fill="both" if expand else "x", expand=expand, pady=(0, 10))
        txt = tk.Text(
            wrap,
            height=height_lines,
            bg=BG_WELL,
            fg="#c9d1d9",
            insertbackground=FG_PRIMARY,
            selectbackground=ACCENT_BLUE,
            font=("Consolas", font_size),
            relief="flat",
            borderwidth=0,
            padx=10,
            pady=8,
            wrap="word",
        )
        sb = tk.Scrollbar(wrap, orient="vertical", command=txt.yview)
        txt.configure(yscrollcommand=sb.set)
        sb.pack(side="right", fill="y")
        txt.pack(side="left", fill="both", expand=True)
        return txt

    def _stat_card(self, parent: tk.Misc, col: int, label: str, initial: str) -> tk.Label:
        card = tk.Frame(parent, bg=BG_CARD, highlightthickness=1, highlightbackground=BORDER, bd=0)
        pad_l = 0 if col == 0 else 6
        pad_r = 0 if col == 3 else 6
        card.grid(row=0, column=col, sticky="ew", padx=(pad_l, pad_r))
        tk.Label(card, text=label, bg=BG_CARD, fg=FG_MUTED, font=("Segoe UI", 8, "bold")).pack(
            anchor="w", padx=14, pady=(10, 2)
        )
        val = tk.Label(card, text=initial, bg=BG_CARD, fg=FG_PRIMARY, font=("Segoe UI", 17, "bold"))
        val.pack(anchor="w", padx=14, pady=(0, 12))
        return val

    def _grid_combo(
        self,
        parent: tk.Misc,
        row: int,
        col: int,
        label: str,
        var: tk.StringVar,
        values: list[str],
        *,
        readonly: bool = True,
    ) -> None:
        pad_l = 16 if col == 0 else 10
        tk.Label(parent, text=label, bg=BG_CARD, fg=FG_SECONDARY, font=("Segoe UI", 9)).grid(
            row=row, column=col, sticky="w", padx=(pad_l, 8), pady=6
        )
        ttk.Combobox(
            parent,
            textvariable=var,
            values=values,
            width=22 if col == 0 else 16,
            state="readonly" if readonly else "normal",
            style="Dark.TCombobox",
            font=("Segoe UI", 9),
        ).grid(row=row, column=col + 1, sticky="ew", padx=(0, 16), pady=6)

    def _set_badge(self, text: str, bg: str, fg: str = "#ffffff") -> None:
        self.badge_status.configure(text=f"●  {text}", bg=bg, fg=fg)

    def _log(self, msg: str) -> None:
        self._file_logger.write(msg)
        ts = datetime.now().strftime("%H:%M:%S")
        line = f"[{ts}] {msg}"
        try:
            self._log_queue.put_nowait(line)
        except queue.Full:
            try:
                self._log_queue.get_nowait()
            except queue.Empty:
                pass
            try:
                self._log_queue.put_nowait(line)
            except queue.Full:
                pass

    def _on_open_log_folder(self) -> None:
        folder = log_file_path().parent
        folder.mkdir(parents=True, exist_ok=True)
        try:
            if sys.platform == "win32":
                subprocess.Popen(["explorer", str(folder)])
            else:
                subprocess.Popen(["xdg-open", str(folder)])
        except Exception as exc:
            self._log(f"Could not open log folder {folder}: {exc}")

    def _on_export_support_bundle(self) -> None:
        token = self._begin_busy("Exporting support bundle...")
        status_snapshot = ""
        try:
            status_snapshot = self.txt_status.get("1.0", "end").strip()
        except Exception:
            pass

        def _work() -> None:
            try:
                dev = DeviceController(self.cfg, on_log=self._log)
                zip_path, included = export_support_bundle(dev, status_text=status_snapshot)
                self._log(f"Support bundle exported ({len(included)} files): {zip_path}")

                def _done() -> None:
                    self._end_busy(token)
                    try:
                        if sys.platform == "win32":
                            subprocess.Popen(["explorer", f"/select,{zip_path}"])
                    except Exception:
                        pass
                    messagebox.showinfo(
                        "Support Bundle Exported",
                        f"Saved {len(included)} diagnostic files to:\n\n{zip_path}\n\n"
                        "Attach this ZIP when reporting an issue on GitHub or Reddit.",
                    )

                self._safe_after(0, _done)
            except Exception as exc:
                self._log(f"Support bundle export failed: {exc}")

                def _fail(err: str = str(exc)) -> None:
                    self._end_busy(token)
                    messagebox.showerror("Support Bundle Error", f"Failed to export support bundle:\n{err}")

                self._safe_after(0, _fail)

        self._tasks.submit_background("export-support-bundle", _work)

    def _push_stats(self, stats: StreamStats) -> None:
        try:
            self._stats_queue.put_nowait(stats)
        except queue.Full:
            try:
                self._stats_queue.get_nowait()
            except queue.Empty:
                pass
            try:
                self._stats_queue.put_nowait(stats)
            except queue.Full:
                pass

    def _safe_after(self, ms: int, fn) -> None:
        if self._closing or self._destroyed:
            return
        try:
            def _wrapped() -> None:
                if self._closing or self._destroyed:
                    return
                try:
                    fn()
                except (tk.TclError, RuntimeError):
                    pass
            self.after(ms, _wrapped)
        except (tk.TclError, RuntimeError):
            pass

    def _sync_install_button_states(self) -> None:
        """Disable Install buttons for components already installed (and Remove/Uninstall when absent)."""
        if not self._fsm.is_idle:
            return
        st = self._last_analog_status
        adb_ok = bool(st.get("adb_ok")) or bool(self._last_status and self._last_status.adb_ok)
        bundle_ok = bool(st.get("bundle_installed"))
        menu_ok = bool(st.get("menu_installed"))
        persist_ok = bool(self._last_persist_ok)

        try:
            self.btn_install_persist.configure(
                text="Persistent Root Installed" if persist_ok else "Install Persistent Root",
                state="disabled" if (persist_ok or not adb_ok) else "normal",
            )
            if menu_ok and bundle_ok and persist_ok:
                self.btn_menu_install.configure(text="Analog + Menu Installed", state="disabled")
            elif not adb_ok:
                self.btn_menu_install.configure(text="Install Analog + Menu (Enable ADB first)", state="disabled")
            elif not persist_ok:
                self.btn_menu_install.configure(text="Install Analog + Menu (Requires Persistent Root)", state="disabled")
            else:
                self.btn_menu_install.configure(text="Install Analog + Menu", state="normal")
        except tk.TclError:
            pass

    def _set_device_ops_enabled(self, enabled: bool) -> None:
        state = "normal" if enabled else "disabled"
        for btn in self._device_action_buttons:
            try:
                btn.configure(state=state)
            except tk.TclError:
                pass
        if enabled:
            self._sync_install_button_states()

    def _on_root_configure(self, event: tk.Event) -> None:
        if event.widget is self:
            sz = (event.width, event.height)
            if self._last_win_size == (0, 0):
                self._last_win_size = sz
                return
            if sz != self._last_win_size:
                self._last_win_size = sz
                self._resizing_until = time.monotonic() + 0.18
                if not self._resize_hidden:
                    self._resize_hidden = True
                    self._tab_container.pack_forget()
                    self._resize_placeholder.pack(fill="both", expand=True)
                if self._resize_restore_id is not None:
                    try:
                        self.after_cancel(self._resize_restore_id)
                    except tk.TclError:
                        pass
                self._resize_restore_id = self.after(120, self._finish_resize)

    def _finish_resize(self) -> None:
        self._resize_restore_id = None
        if self._closing or not self._resize_hidden:
            return
        self._resize_hidden = False
        self._resize_placeholder.pack_forget()
        self._tab_container.pack(fill="both", expand=True)

    def _register_global_hotkey(self) -> None:
        """Register Windows global hotkey Ctrl+Alt+S to toggle Start/Stop from fullscreen sims."""
        if sys.platform != "win32":
            return
        try:
            if ctypes.windll.user32.RegisterHotKey(None, 0x4E33, 0x4003, 0x53):
                self._hotkey_registered = True
        except Exception:
            pass

    def _poll_global_hotkey(self) -> None:
        if not self._hotkey_registered or sys.platform != "win32":
            return
        try:
            from ctypes import wintypes

            msg = wintypes.MSG()
            while ctypes.windll.user32.PeekMessageW(ctypes.byref(msg), None, 0x0312, 0x0312, 0x0001):
                if msg.wParam == 0x4E33:
                    if self._streaming:
                        self._log("Global hotkey Ctrl+Alt+S -> stopping stream...")
                        self._on_stop_stream()
                    else:
                        self._log("Global hotkey Ctrl+Alt+S -> starting stream...")
                        self._on_start_stream()
        except Exception:
            pass

    def _drain_queues(self) -> None:
        if self._closing:
            return
        self._poll_global_hotkey()
        if time.monotonic() < self._resizing_until:
            self._safe_after(150, self._drain_queues)
            return
        while not self._log_queue.empty():
            line = self._log_queue.get_nowait()
            self.txt_logs.insert("end", line + "\n")
            self.txt_logs.see("end")
        latest: StreamStats | None = None
        while not self._stats_queue.empty():
            latest = self._stats_queue.get_nowait()
        if latest is not None:
            self.val_fps.configure(text=f"{latest.fps:.1f}")
            self.val_mbps.configure(text=f"{latest.bitrate_mbps:.1f} Mbps")
            self.val_send.configure(text=f"{latest.last_send_ms:.2f} ms")
            self.val_frames.configure(text=f"{latest.frames} / {latest.idr_frames}")
        self._safe_after(100, self._drain_queues)

    def _apply_cfg_to_ui(self, cfg: StreamConfig) -> None:
        self.var_transport_label.set(
            TRANSPORT_TO_LABEL.get(cfg.transport_mode, "RNDIS USB (Fastest, 25-30 ms)")
        )
        self.var_bitrate.set(cfg.bitrate)
        self.var_output_idx.set(str(cfg.output_idx))
        self.var_mode.set(cfg.encoder_mode)
        self.var_show_hud.set(cfg.show_hud)

    def _collect_cfg_from_ui(self) -> StreamConfig:
        transport = TRANSPORT_LABELS.get(self.var_transport_label.get().strip(), "rndis-tcp")
        cfg = replace(
            self.cfg,
            transport_mode=transport,  # type: ignore[arg-type]
            receiver_backend="video0",
            encoder_mode=self.var_mode.get().strip() or "auto",  # type: ignore[arg-type]
            output_idx=int(self.var_output_idx.get().strip() or "0"),
            bitrate=self.var_bitrate.get().strip() or "12M",
            auto_start_device=True,
            auto_enable_adb=True,
            show_hud=self.var_show_hud.get(),
        )
        cfg.validate()
        return cfg

    # ------------------------------------------------------------ Actions --

    def _on_save_settings(self) -> None:
        try:
            self.cfg = self._collect_cfg_from_ui()
            p = save_settings(self.cfg)
            self._log(f"Saved settings to {p}")
        except Exception as exc:
            messagebox.showerror("Invalid Settings", str(exc))

    def _on_start_stream(self) -> None:
        if not self._fsm.is_idle:
            if not self._streaming:
                messagebox.showwarning("Device Busy", "Another goggles operation is currently in progress.")
            return
        try:
            cfg = self._collect_cfg_from_ui()
        except Exception as exc:
            messagebox.showerror("Invalid Settings", str(exc))
            return

        self.cfg = cfg
        save_settings(cfg)
        self._started_device = False
        start_busy = self._begin_busy("Starting VIDEO0 receiver on goggles...")
        err_holder: list[str] = [""]

        def work(cancel_ev: threading.Event) -> None:
            dev = DeviceController(cfg, on_log=self._log)
            start_cleared = False
            try:
                ok, msg = dev.start_receiver(cancel_event=cancel_ev)
                if not ok:
                    if not cancel_ev.is_set():
                        err_holder[0] = msg
                    else:
                        self._log(f"Startup cancelled: {msg}")
                    return
                self._started_device = True
                if cancel_ev.is_set():
                    self._log("Startup cancelled right after receiver launch; restoring stock UI...")
                    return
                worker = StreamWorker(
                    cfg,
                    on_stats=self._push_stats,
                    on_log=self._log,
                )
                # Publish the worker before the last cancel check: a Stop pressed
                # from here on either sees the worker or is seen by this thread.
                self._stream_worker = worker
                if cancel_ev.is_set() or not self._fsm.transition(AppState.STREAMING, label="LIVE"):
                    self._log("Startup cancelled before streaming began; restoring stock UI...")
                    return
                start_cleared = True
                self._safe_after(0, lambda t=start_busy: self._end_busy(t))
                stats = worker.run()
                self._log(f"Stream ended after {stats.frames} frames ({stats.elapsed_sec:.1f}s).")
            except Exception as exc:
                if not cancel_ev.is_set():
                    err_holder[0] = str(exc)
                self._log(f"Stream error: {exc}")
            finally:
                if not start_cleared:
                    self._safe_after(0, lambda t=start_busy: self._end_busy(t))
                self._stream_worker = None
                if self._started_device:
                    restore_holder: list[int] = []
                    self._fsm.transition(AppState.RESTORING_STOCK, label="RESTORING...")
                    self._safe_after(0, lambda: restore_holder.append(self._begin_busy("Restoring stock goggle UI...")))
                    try:
                        r_ok, r_msg = dev.restore_stock_ui()
                        if not r_ok:
                            self._log(f"Stock UI restore failed: {r_msg}")
                            if not err_holder[0]:
                                err_holder[0] = f"Failed to restore stock goggle UI: {r_msg}"
                    except Exception as r_exc:
                        self._log(f"Stock UI restore exception: {r_exc}")
                        if not err_holder[0]:
                            err_holder[0] = f"Stock UI restore error: {r_exc}"
                    finally:
                        self._started_device = False
                        self._safe_after(0, lambda: [self._end_busy(t) for t in restore_holder])

        started = self._tasks.submit_exclusive(
            AppState.PREPARING_RECEIVER,
            "STARTING...",
            work,
            on_finally=lambda: self._safe_after(0, lambda: self._on_stream_finished(err_holder[0])),
        )
        if not started:
            self._end_busy(start_busy)
            messagebox.showwarning("Device Busy", "Another goggles operation is currently in progress.")

    def _on_stream_finished(self, err_msg: str) -> None:
        self._refresh_status_async()
        if err_msg:
            messagebox.showerror("Stream Error", err_msg)

    def _on_stop_stream(self) -> None:
        self._log("Stop requested by user...")
        self._fsm.transition(AppState.STOPPING, label="STOPPING...")
        self._tasks.cancel_active()
        if self._stream_worker:
            self._stream_worker.stop()

    def _run_serialized_device_op(
        self,
        badge: str,
        fn,
        busy_label: str = "",
        *,
        refresh_after: bool = False,
        critical: bool = False,
    ) -> None:
        busy_tok = self._begin_busy(busy_label or badge.title())

        def _work(_cancel_ev: threading.Event) -> None:
            fn()

        def _on_err(exc: Exception) -> None:
            self._log(f"Device operation error: {exc}")
            self._safe_after(0, lambda e=str(exc): messagebox.showerror("Device Operation Error", e))

        def _on_fin() -> None:
            def _ui_fin() -> None:
                self._end_busy(busy_tok)
                self._sync_install_button_states()
                if refresh_after:
                    self._refresh_all_status_async()

            self._safe_after(0, _ui_fin)

        started = self._tasks.submit_exclusive(
            AppState.DEVICE_OP,
            badge,
            _work,
            on_error=_on_err,
            on_finally=_on_fin,
            critical=critical,
        )
        if not started:
            self._end_busy(busy_tok)
            messagebox.showwarning("Device Busy", "Wait for the current stream or device operation to finish.")

    def _on_force_restore(self) -> None:
        try:
            cfg = self._collect_cfg_from_ui()
        except Exception as exc:
            messagebox.showerror("Invalid Settings", str(exc))
            return

        def work() -> None:
            ok, msg = DeviceController(cfg, on_log=self._log).restore_stock_ui()
            self._log(f"Restore result: {ok} ({msg})")
            if not ok:
                self._safe_after(0, lambda m=msg: messagebox.showwarning("Restore Stock UI", m))

        if self._tasks.has_active_exclusive:
            self._log("Force Restore requested — cancelling active task before restoring stock UI...")
            self._tasks.cancel_active()
            if self._stream_worker:
                self._stream_worker.stop()
            wait_tok = self._begin_busy("Waiting for active task to stop before restoring...")

            def _wait_and_restore() -> None:
                deadline = time.monotonic() + 10.0
                while self._tasks.has_active_exclusive and time.monotonic() < deadline:
                    time.sleep(0.1)
                self._safe_after(0, lambda t=wait_tok: self._end_busy(t))
                self._safe_after(
                    0,
                    lambda: self._run_serialized_device_op(
                        "RESTORING...", work, "Restoring stock goggle UI...", refresh_after=True
                    ),
                )

            self._tasks.submit_background("force-restore-wait", _wait_and_restore)
            return

        self._run_serialized_device_op(
            "RESTORING...", work, "Restoring stock goggle UI...", refresh_after=True
        )

    def _on_install_persist(self) -> None:
        if not messagebox.askyesno(
            "Privileged Action: Install Persistent Root",
            "WARNING — Persistent Device Modification (DJI Goggles N3 fw 01.00.0900 ONLY):\n\n"
            "• Session ADB (default) is volatile and clears completely on every reboot.\n"
            "• Persistent Root writes a self-rearming boot trigger to /cache/upgrade_test/persist.sh\n"
            "  that re-arms itself on every boot (zero /vendor or /system writes, zero devmem).\n"
            "• Existing /cache/upgrade_test files are backed up automatically to\n"
            "  ~/.openn3display/persist-backups/ before installation.\n"
            "• If /cache is formatted or DJI firmware updates, goggles fall back to stock boot.\n"
            "• After installing, reboot once to verify untethered boot re-arm.\n\n"
            "Proceed with installing Persistent Root?",
        ):
            return
        cfg = self.cfg

        def work() -> None:
            ok, msg = DeviceController(cfg, on_log=self._log).install_persistent_root()
            if ok:
                self._safe_after(0, lambda m=msg: messagebox.showinfo("Persistent Root Installed", m))
            else:
                self._safe_after(0, lambda m=msg: messagebox.showwarning("Persistent Root", m))

        self._run_serialized_device_op(
            "INSTALLING...", work, "Installing persistent root...", refresh_after=True
        )

    def _on_uninstall_persist(self) -> None:
        if not messagebox.askyesno(
            "Uninstall Persistent Root",
            "Remove /cache/upgrade_test/persist.sh and trigger files?\n"
            "Your goggles will boot 100% stock on the next reboot.",
        ):
            return
        cfg = self.cfg

        def work() -> None:
            ok, msg = DeviceController(cfg, on_log=self._log).uninstall_persistent_root()
            if ok:
                self._safe_after(0, lambda m=msg: messagebox.showinfo("Persistent Root Removed", m))
            else:
                self._safe_after(0, lambda m=msg: messagebox.showwarning("Persistent Root", m))

        self._run_serialized_device_op(
            "REMOVING...", work, "Removing persistent root...", refresh_after=True
        )

    def _on_enable_adb(self) -> None:
        try:
            cfg = self._collect_cfg_from_ui()
        except Exception as exc:
            messagebox.showerror("Invalid Settings", str(exc))
            return

        def work() -> None:
            ok, msg = DeviceController(cfg, on_log=self._log).enable_adb_session()
            self._log(f"Enable ADB Session: {ok} ({msg})")
            if ok:
                self._safe_after(0, lambda m=msg: messagebox.showinfo("Enable ADB Session", m))
            else:
                self._safe_after(0, lambda m=msg: messagebox.showwarning("Enable ADB Session", m))

        self._run_serialized_device_op(
            "ENABLING ADB...", work, "Enabling ADB session on goggles...", refresh_after=True
        )

    def _probe_gpu_async(self) -> None:
        if self._streaming:
            return
        ff = self.cfg.ffmpeg_path
        busy_tok = self._begin_busy("Detecting GPU encoder...")

        def work() -> None:
            try:
                if self._streaming:
                    return
                res = detect_best_encoder(ff)
                self._log(f"GPU Encoder Probe: {res.summary()}")
                for k, v in res.details.items():
                    self._log(f"  encoder {k}: {v}")
                self._safe_after(0, lambda s=f"GPU: {res.selected_mode}": self.lbl_gpu_hint.configure(text=s))
            finally:
                self._safe_after(0, lambda t=busy_tok: self._end_busy(t))

        if not self._tasks.submit_background("gpu_probe", work):
            self._end_busy(busy_tok)

    def _adb_restart_unsafe(self) -> bool:
        """True while a stream or exclusive device task depends on the running adb server."""
        return (not self._fsm.is_idle) or self._tasks.has_active_exclusive or bool(self._streaming)

    def _refresh_all_status_async(self) -> None:
        """Refresh Stream, Device, Persistent Root, and Analog state in a single serialized snapshot."""
        try:
            cfg = self._collect_cfg_from_ui()
        except Exception:
            cfg = self.cfg
        self._status_epoch += 1
        req_epoch = self._status_epoch
        busy_tok = self._begin_busy("Checking goggles & Analog status...")

        def work() -> None:
            try:
                dev = DeviceController(cfg)
                st = dev.query_status()
                mi04_state, mi04_str = dev.check_mi04_driver()
                persist_ok = False
                persist_str = "NOT INSTALLED (enable ADB first)"

                def _probe_persist() -> tuple[bool, str]:
                    # check_persistent_root runs through the USB helper, which restarts
                    # the adb server: that drops `adb forward` under a usb-adb stream and
                    # fails in-flight commands of an exclusive operation. Reuse the last
                    # answer while anything else is talking to the goggles.
                    if self._adb_restart_unsafe():
                        return self._last_persist_ok, self._last_persist_str
                    return dev.check_persistent_root()

                if st.adb_ok:
                    persist_ok, persist_str = _probe_persist()

                analog_ctl = AnalogController(cfg, on_log=self._log)
                analog_st = analog_ctl.query_analog_status(persist_armed=persist_ok if st.adb_ok else None)
                if st.adb_ok and not analog_st.get("adb_ok"):
                    time.sleep(0.5)
                    analog_st = analog_ctl.query_analog_status(persist_armed=persist_ok)
                elif not st.adb_ok and analog_st.get("adb_ok"):
                    st = dev.query_status()
                    if st.adb_ok:
                        persist_ok, persist_str = _probe_persist()
                        analog_st["persist_armed"] = bool(persist_ok)
                        analog_st["menu_persistent"] = bool(
                            analog_st.get("menu_installed") and persist_ok and analog_st.get("on_boot_menu_ok")
                        )

                text = self._format_status(st, cfg, persist_str, mi04_str)

                def _apply() -> None:
                    if req_epoch != self._status_epoch:
                        return
                    self._last_status = st
                    self._last_mi04_state = mi04_state
                    self._last_mi04_str = mi04_str
                    self._last_persist_ok = persist_ok
                    self._last_persist_str = persist_str
                    self._set_textbox(self.txt_status, text)
                    self._refresh_checklist_view()
                    self._apply_analog_status_ui(analog_st)

                self._safe_after(0, _apply)
            finally:
                def _done() -> None:
                    self._end_busy(busy_tok)
                    if self._status_refresh_pending and not self._closing:
                        self._status_refresh_pending = False
                        self._refresh_all_status_async()

                self._safe_after(0, _done)

        if not self._tasks.submit_background("all_status", work):
            self._status_refresh_pending = True
            self._end_busy(busy_tok)

    def _refresh_status_async(self) -> None:
        self._refresh_all_status_async()

    @staticmethod
    def _format_status(
        st: DeviceStatus,
        cfg: StreamConfig,
        persist_str: str = "unknown",
        mi04_str: str = "unknown",
    ) -> str:
        bat = f"{st.battery_percent}%" if st.battery_percent is not None else "unknown (check goggle OSD)"
        lines = [
            f"ADB Connected       : {'YES' if st.adb_ok else 'NO — Enable ADB first (without ADB, status, battery, and installed features cannot be detected)'}",
            f"USB Bulk (MI_04)    : {mi04_str}",
            f"RNDIS ({cfg.host}) : {'PING OK' if st.rndis_ok else 'UNREACHABLE (use Auto-Setup RNDIS or USB Plug-and-Play)'}",
            f"Stock Goggle UI     : {'RUNNING' if st.stock_ui_up else 'STOPPED'} "
            f"(prop={st.glasses_service_prop or '?'}, svc={st.init_svc_state or '?'}, 0x1c00={st.mailbox_0x1c00})",
            f"Port {cfg.port} LISTEN    : {'YES' if st.port_5572_listening else 'NO'}",
            f"Goggles Battery     : {bat}",
            f"Persistent Root     : {persist_str}",
            f"Receiver Backend    : VIDEO0 Zero-Copy (zero /vendor writes)",
        ]
        if st.error:
            lines.append(f"Error               : {st.error}")
        return "\n".join(lines)

    def _on_install_usb_driver(self) -> None:
        cfg = self.cfg

        def work() -> None:
            ok, msg = DeviceController(cfg, on_log=self._log).launch_mi04_driver_installer()
            if ok:
                self._safe_after(0, lambda m=msg: messagebox.showinfo("USB Driver (MI_04 WinUSB)", m))
            else:
                self._safe_after(0, lambda m=msg: messagebox.showwarning("USB Driver (MI_04 WinUSB)", m))

        self._run_serialized_device_op(
            "USB DRIVER...", work, "Checking / launching USB Driver (MI_04)...", refresh_after=True
        )

    def _on_assign_rndis(self) -> None:
        cfg = self.cfg

        def work() -> None:
            ok, msg = DeviceController(cfg, on_log=self._log).assign_windows_rndis_ip()
            if ok:
                self._safe_after(0, lambda m=msg: messagebox.showinfo("RNDIS IP", m))
            else:
                self._safe_after(0, lambda m=msg: messagebox.showwarning("RNDIS IP", m))

        self._run_serialized_device_op(
            "SETTING RNDIS...", work, "Assigning RNDIS IP (192.168.60.1)...", refresh_after=True
        )

    def _on_pull_device_logs(self) -> None:
        cfg = self.cfg
        busy_tok = self._begin_busy("Pulling device logs...")

        def work() -> None:
            try:
                v0_log, pc_log = DeviceController(cfg).read_device_logs()
                combined = f"=== v0.log (VIDEO0 receiver) ===\n{v0_log}\n\n=== pc-display.log ===\n{pc_log}"
                self._safe_after(0, lambda c=combined: self._set_textbox(self.txt_dev_logs, c))
            finally:
                self._safe_after(0, lambda t=busy_tok: self._end_busy(t))

        if not self._tasks.submit_background("device_logs", work):
            self._end_busy(busy_tok)

    # ------------------------------------------------------ Analog Actions --

    def _toggle_analog_checklist(self) -> None:
        self._analog_chk_collapsed = not self._analog_chk_collapsed
        if self._analog_chk_collapsed:
            self._analog_chk_body.pack_forget()
            self.btn_analog_chk_toggle.configure(text="Show Steps")
        else:
            self._analog_chk_body.pack(fill="x", padx=14, pady=(0, 8))
            self.btn_analog_chk_toggle.configure(text="Hide")

    def _apply_analog_status_ui(self, st: dict[str, object]) -> None:
        self._last_analog_status = st
        adb_ok = bool(st.get("adb_ok"))
        bundle_ok = bool(st.get("bundle_installed"))
        menu_ok = bool(st.get("menu_installed"))
        persist_ok = bool(st.get("persist_armed"))
        if adb_ok:
            self._last_persist_ok = persist_ok
        menu_persistent = bool(st.get("menu_persistent"))
        running = bool(st.get("analog_running"))
        recording = bool(st.get("recording"))
        hooked = bool(st.get("sparrow2_hook"))
        freq = st.get("freq_mhz")
        rssi = st.get("rssi_db")

        btn_dvr = self.__dict__.get("btn_analog_dvr")

        # Update 4 KPI cards
        if not adb_ok:
            self.val_analog_state.configure(text="NO ADB", fg=FG_MUTED)
            self.val_analog_rf.configure(text="Offline", fg=FG_MUTED)
            self.val_analog_menu.configure(text="Enable ADB", fg=ACCENT_AMBER)
            if btn_dvr is not None:
                btn_dvr.configure(text="●  Record DVR", bg=BTN_GHOST)
        else:
            if running and recording:
                nfr = int(st.get("dvr_frames") or 0)
                kind = Path(str(st.get("dvr_file") or "")).suffix[1:].upper()
                self.val_analog_state.configure(text=f"REC {kind} · {nfr}f", fg=ACCENT_RED)
                if btn_dvr is not None:
                    btn_dvr.configure(text="■  Stop DVR", bg=ACCENT_RED, hover=ACCENT_RED_H)
            elif running:
                self.val_analog_state.configure(text="LIVE ANALOG", fg=ACCENT_GREEN)
                if btn_dvr is not None:
                    btn_dvr.configure(text="●  Record DVR", bg=BTN_GHOST, hover=BTN_GHOST_H)
            else:
                self.val_analog_state.configure(text="IDLE (O4)", fg=FG_PRIMARY)
                if btn_dvr is not None:
                    btn_dvr.configure(text="●  Record DVR", bg=BTN_GHOST, hover=BTN_GHOST_H)
            if freq:
                rtxt = f"{freq} MHz" + (f" ({rssi}dB)" if rssi is not None else "")
                self.val_analog_chan.configure(text=rtxt)
            else:
                b = self.var_analog_band.get() or "R"
                c = int(self.var_analog_ch.get() or "5")
                self.val_analog_chan.configure(text=f"{b}{c} · {channel_freq_mhz(b, c)}")
            self.val_analog_rf.configure(
                text="Hooked (5.8G)" if hooked else "Stock O4",
                fg=ACCENT_BLUE if hooked else FG_PRIMARY,
            )
            if menu_persistent:
                self.val_analog_menu.configure(text="Persistent ✓", fg=ACCENT_GREEN)
            elif menu_ok:
                self.val_analog_menu.configure(text="Session Only", fg=ACCENT_AMBER)
            else:
                self.val_analog_menu.configure(text="Not Installed", fg=FG_MUTED)

        # Update checklist rows
        def _set_arow(key: str, done: bool, msg: str, show_btn: bool, optional: bool = False) -> None:
            ic, lb, bt = self._analog_chk_rows[key]
            if done:
                ic.configure(text="✓", fg=ACCENT_GREEN)
                lb.configure(text=msg, fg=FG_SECONDARY)
            elif optional:
                ic.configure(text="○", fg=FG_MUTED)
                lb.configure(text=msg, fg=FG_MUTED)
            else:
                ic.configure(text="!", fg=ACCENT_AMBER)
                lb.configure(text=msg, fg=FG_PRIMARY)
            if show_btn:
                bt.pack(side="right")
            else:
                bt.pack_forget()

        _set_arow(
            "adb",
            adb_ok,
            "1. Goggles ADB root session active" if adb_ok else "1. Enable ADB (Session) first — without ADB the app cannot detect goggles status or installed features",
            not adb_ok,
        )
        if not adb_ok:
            _set_arow("persist", False, "2. Enable ADB above to check Persistent Root status", False, optional=True)
            _set_arow("menu", False, "3. Enable ADB above to check Analog + Settings Menu status", False, optional=True)
            self.lbl_analog_chk_summary.configure(
                text="Enable ADB first — without ADB we cannot detect goggles state or installed features",
                fg=ACCENT_AMBER,
            )
        else:
            _set_arow(
                "persist",
                persist_ok,
                "2. Persistent Root armed (required for cold-boot Settings > Analog menu)"
                if persist_ok
                else "2. Install Persistent Root first — required so Settings > Analog survives reboots",
                not persist_ok,
            )
            if menu_persistent and bundle_ok:
                menu_msg = "3. Analog + Native Settings > Analog menu installed (persistent on cold boot)"
            elif menu_ok and not persist_ok:
                menu_msg = "3. Settings > Analog menu present, but Persistent Root (Step 2) is required for cold boot"
            elif not persist_ok:
                menu_msg = "3. Install Analog + Native Settings > Analog menu (complete Step 2 Persistent Root first)"
            else:
                menu_msg = "3. Install Analog + Native Settings > Analog menu (bundle + on-goggles menu in 1 click)"
            _set_arow("menu", bool(menu_persistent and bundle_ok), menu_msg, bool(persist_ok and not (menu_persistent and bundle_ok)))

            if bundle_ok and menu_persistent:
                self.lbl_analog_chk_summary.configure(
                    text="✓ Ready — Standalone Settings > Analog menu active on every boot",
                    fg=ACCENT_GREEN,
                )
            elif not persist_ok:
                self.lbl_analog_chk_summary.configure(
                    text="Install Persistent Root (Step 2) for standalone menu, or click Start Analog for PC-tethered mode",
                    fg=ACCENT_AMBER,
                )
            else:
                self.lbl_analog_chk_summary.configure(
                    text="Persistent Root ready — click Install Analog + Menu (Step 3)",
                    fg=ACCENT_BLUE,
                )

        self._sync_install_button_states()

    def _refresh_analog_status_async(self) -> None:
        self._refresh_all_status_async()

    def _on_analog_install(self) -> None:
        cfg = self.cfg

        def work() -> None:
            ok, msg = AnalogController(cfg, on_log=self._log).install_bundle()
            self._safe_after(0, lambda m=msg: self._set_textbox(self.txt_analog_out, m))
            if ok:
                self._safe_after(0, lambda m=msg: messagebox.showinfo("Analog Bundle Installed", m))
            else:
                self._safe_after(0, lambda m=msg: messagebox.showwarning("Analog Bundle", m))

        self._run_serialized_device_op(
            "INSTALLING...", work, "Installing N3 5.8 GHz Analog bundle...", refresh_after=True
        )

    def _on_analog_uninstall(self) -> None:
        if not messagebox.askyesno(
            "Uninstall Analog Bundle",
            "Remove /data/dji/analog/ and restore stock Digital O4?",
        ):
            return
        cfg = self.cfg

        def work() -> None:
            ok, msg = AnalogController(cfg, on_log=self._log).uninstall_bundle()
            self._safe_after(0, lambda m=msg: self._set_textbox(self.txt_analog_out, m))
            if ok:
                self._safe_after(0, lambda m=msg: messagebox.showinfo("Analog Removed", m))
            else:
                self._safe_after(0, lambda m=msg: messagebox.showwarning("Analog Uninstall", m))

        self._run_serialized_device_op(
            "REMOVING...", work, "Removing N3 Analog bundle...", refresh_after=True
        )

    def _on_analog_install_menu(self) -> None:
        if not self._last_persist_ok:
            messagebox.showwarning(
                "Persistent Root Required",
                "Install Persistent Root (Step 2) first.\n\n"
                "Without Persistent Root, the native DJI Settings > Analog menu cannot auto-attach "
                "after a goggles reboot.\n\n"
                "Tip: If you only want PC-tethered Analog with zero /vendor writes, just click "
                "'Start 5.8 GHz Analog' above (it stages the bundle automatically).",
            )
            return
        if not messagebox.askyesno(
            "Install Analog + Native Settings > Analog Menu",
            "Install the 5.8 GHz Analog bundle (/data/dji/analog) AND the native DJI "
            "Settings > Analog menu (/vendor/mod_n3_menu.so + helpers) in one step?\n\n"
            "- Adds Analog Mode / Band / Channel right below About in DJI Settings\n"
            "- Auto-attaches on every cold boot via your installed Persistent Root\n"
            "- Validated ELF64, single transactional /vendor commit, remounted ro\n"
            "- 1-click 'Uninstall Everything (100% Stock)' removes all files anytime",
        ):
            return
        cfg = self.cfg

        def work() -> None:
            ok, msg = AnalogController(cfg, on_log=self._log).install_native_menu()
            self._safe_after(0, lambda m=msg: self._set_textbox(self.txt_analog_out, m))
            if ok:
                self._safe_after(0, lambda m=msg: messagebox.showinfo("Analog + Menu Installed", m))
            else:
                self._safe_after(0, lambda m=msg: messagebox.showwarning("Analog + Menu Install", m))

        self._run_serialized_device_op(
            "INSTALLING MENU...",
            work,
            "Installing Analog bundle + native Settings menu...",
            refresh_after=True,
            critical=True,
        )

    def _on_uninstall_everything(self) -> None:
        if not messagebox.askyesno(
            "Uninstall Everything (Restore 100% Stock)",
            "Scan your goggles and remove ALL OpenN3Display components?\n\n"
            "- Automatically enables temporary session-only ADB if ADB is not active\n"
            "- If Analog or PC streaming is running, stops it first & verifies Digital O4 returns before deleting files\n"
            "- Detects & removes: active sessions, native Settings > Analog menu "
            "(/vendor/mod_n3_menu.so & /vendor/odji_*), legacy v0.1-v0.3 OMX mod if present, "
            "/data/dji/analog, /data/dji/on_boot.sh, scratch files, and Persistent Root (/cache/upgrade_test)\n"
            "- Restores stock DJI O4 UI and remounts /vendor read-only\n\n"
            "Proceed with full uninstall?",
        ):
            return
        cfg = self.cfg

        def work() -> None:
            ok, msg = AnalogController(cfg, on_log=self._log).uninstall_everything()
            self._safe_after(0, lambda m=msg: self._set_textbox(self.txt_analog_out, m))
            if ok:
                self._safe_after(0, lambda m=msg: messagebox.showinfo("Uninstall Complete — Reboot Goggles", m))
            else:
                self._safe_after(0, lambda m=msg: messagebox.showwarning("Uninstall Everything", m))

        self._run_serialized_device_op(
            "UNINSTALLING ALL...",
            work,
            "Detecting & removing all OpenN3Display files...",
            refresh_after=True,
            critical=True,
        )

    def _on_analog_remove_menu(self) -> None:
        if not messagebox.askyesno(
            "Remove Native Settings > Analog Menu",
            "Remove /vendor/mod_n3_menu.so and restore 100% stock DJI Settings UI?",
        ):
            return
        cfg = self.cfg

        def work() -> None:
            ok, msg = AnalogController(cfg, on_log=self._log).remove_native_menu()
            self._safe_after(0, lambda m=msg: self._set_textbox(self.txt_analog_out, m))
            if ok:
                self._safe_after(0, lambda m=msg: messagebox.showinfo("Native Menu Removed", m))
            else:
                self._safe_after(0, lambda m=msg: messagebox.showwarning("Remove Menu", m))

        self._run_serialized_device_op(
            "REMOVING MENU...",
            work,
            "Removing native Settings > Analog menu...",
            refresh_after=True,
            critical=True,
        )

    def _on_analog_start(self) -> None:
        cfg = self.cfg
        band = self.var_analog_band.get().strip() or "R"
        ch = int(self.var_analog_ch.get().strip() or "5")

        def work() -> None:
            ok, msg = AnalogController(cfg, on_log=self._log).start_analog(band=band, ch=ch)
            self._safe_after(0, lambda m=msg: self._set_textbox(self.txt_analog_out, m))
            if not ok:
                self._safe_after(0, lambda m=msg: messagebox.showwarning("Analog Start", m))

        self._run_serialized_device_op(
            "ANALOG...", work, f"Starting 5.8 GHz Analog ({band}{ch})...", refresh_after=True
        )

    def _on_analog_stop(self) -> None:
        cfg = self.cfg

        def work() -> None:
            ok, msg = AnalogController(cfg, on_log=self._log).stop_analog()
            self._safe_after(0, lambda m=msg: self._set_textbox(self.txt_analog_out, m))
            if not ok:
                self._safe_after(0, lambda m=msg: messagebox.showwarning("Analog Stop", m))

        self._run_serialized_device_op(
            "RESTORING...", work, "Stopping Analog & restoring Digital O4...", refresh_after=True
        )

    def _on_analog_tune(self) -> None:
        cfg = self.cfg
        band = self.var_analog_band.get().strip() or "R"
        ch = int(self.var_analog_ch.get().strip() or "5")

        def work() -> None:
            ok, msg = AnalogController(cfg, on_log=self._log).tune(band, ch)
            self._safe_after(0, lambda m=msg: self._set_textbox(self.txt_analog_out, m))
            if not ok:
                self._safe_after(0, lambda m=msg: messagebox.showwarning("Analog Tune", m))

        self._run_serialized_device_op(
            "TUNING...", work, f"Tuning Analog RX to {band}{ch}...", refresh_after=True
        )

    def _on_analog_synth(self) -> None:
        cfg = self.cfg

        def work() -> None:
            ok, msg = AnalogController(cfg, on_log=self._log).run_synth_test(duration_sec=6)
            self._safe_after(0, lambda m=msg: self._set_textbox(self.txt_analog_out, m))
            if not ok:
                self._safe_after(0, lambda m=msg: messagebox.showwarning("Synth Color Bars", m))

        self._run_serialized_device_op("SYNTH TEST...", work, "Running 6s 1080p60 synthetic color-bars test...")

    def _on_analog_dvr_toggle(self) -> None:
        cfg = self.cfg

        def work() -> None:
            ok, msg = AnalogController(cfg, on_log=self._log).set_dvr("toggle")
            self._safe_after(0, lambda m=msg: self._set_textbox(self.txt_analog_out, m))
            if not ok:
                self._safe_after(0, lambda m=msg: messagebox.showwarning("Analog DVR", m))

        self._run_serialized_device_op(
            "DVR...", work, "Toggling Analog DVR recording...", refresh_after=True
        )

    def _on_analog_pull_dvr(self) -> None:
        cfg = self.cfg

        def work() -> None:
            ctl = AnalogController(cfg, on_log=self._log)
            ok, clips, cmsg = ctl.list_dvr_clips()
            if not ok:
                self._safe_after(0, lambda m=cmsg: self._set_textbox(self.txt_analog_out, m))
                self._safe_after(0, lambda m=cmsg: messagebox.showwarning("Pull DVR Clip", m))
                return
            if not clips:
                self._safe_after(0, lambda m=cmsg: self._set_textbox(self.txt_analog_out, m))
                self._safe_after(0, lambda m=cmsg: messagebox.showinfo("Pull DVR Clip", m))
                return
            pok, dest, pmsg = ctl.pull_dvr_clip(str(clips[0]["path"]))
            listing = "\n".join(
                f"  - {c['path']} ({int(c['size_bytes']) / (1024 * 1024):.2f} MiB)" for c in clips[:10]
            )
            full_msg = f"{pmsg}\n\nClips on goggles:\n{listing}"
            self._safe_after(0, lambda t=full_msg: self._set_textbox(self.txt_analog_out, t))
            if not pok:
                self._safe_after(0, lambda m=pmsg: messagebox.showwarning("Pull DVR Clip", m))

        self._run_serialized_device_op("PULLING CLIP...", work, "Pulling latest DVR clip from goggles...")

    def _on_analog_scan(self) -> None:
        cfg = self.cfg

        def work() -> None:
            ok, rows, msg = AnalogController(cfg, on_log=self._log).scan_raceband()
            if not ok:
                self._safe_after(0, lambda m=msg: self._set_textbox(self.txt_analog_out, m))
                self._safe_after(0, lambda m=msg: messagebox.showwarning("Raceband Scan", m))
                return
            lines = ["5.8 GHz Raceband Spectrum Scan (Sparrow2 ANT2 + ANT3):", ""]
            for row in rows:
                rms = max(float(row["rms2"]), float(row["rms3"]))
                bars = "#" * min(32, max(1, int(rms / 12.0)))
                lines.append(
                    f"  {row['channel']} ({row['freq_mhz']} MHz)  "
                    f"ANT2={row['rms2']:6.1f} (pk={row['pk2']:4d})  "
                    f"ANT3={row['rms3']:6.1f} (pk={row['pk3']:4d})  {bars}"
                )
            lines.append("")
            lines.append("Tip: Strong peaks (>200 RMS) without a drone are nearby 5 GHz Wi-Fi routers.")
            out_txt = "\n".join(lines)
            self._safe_after(0, lambda t=out_txt: self._set_textbox(self.txt_analog_out, t))

        self._run_serialized_device_op("SCANNING...", work, "Scanning 5.8 GHz Raceband R1-R8...")

    @staticmethod
    def _set_textbox(widget: tk.Text, text: str) -> None:
        widget.delete("1.0", "end")
        widget.insert("1.0", text)

    def _on_close(self) -> None:
        if self._tasks.has_active_critical:
            messagebox.showwarning(
                "Goggles Update In Progress",
                "A /vendor menu change is running on the goggles.\n\n"
                "Closing now could leave it half-applied. Wait for it to finish, then close.",
            )
            return
        if self._hotkey_registered and sys.platform == "win32":
            try:
                ctypes.windll.user32.UnregisterHotKey(None, 0x4E33)
            except Exception:
                pass
            self._hotkey_registered = False
        if self._stream_worker:
            self._stream_worker.stop()
        if self._tasks.has_active_exclusive:
            try:
                self.title(f"{__app_name__} — Restoring goggles UI...")
                self.update_idletasks()
            except tk.TclError:
                pass
        # Transition to CLOSING, cancel active work, and wait up to 45s for clean goggles UI restoration
        if not self._tasks.shutdown(timeout=45.0):
            print("WARNING: active device task did not finish within 45s shutdown timeout", file=sys.stderr)
        self._destroyed = True
        self.destroy()


def launch_gui() -> int:
    app = OpenN3DisplayApp()
    app.mainloop()
    return 0
