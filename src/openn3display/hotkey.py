# SPDX-License-Identifier: LicenseRef-PolyForm-Strict-1.0.0
"""A keyboard shortcut that works in every program, also in a full-screen game.

Windows posts the key press to the thread that registered it. On the Tk thread Tk's own loop
takes that message and drops it, so the shortcut has a thread and a message loop of its own.
"""

from __future__ import annotations

import ctypes
import sys
import threading

WM_QUIT, WM_HOTKEY = 0x0012, 0x0312
CTRL_ALT = 0x4003  # with MOD_NOREPEAT


class GlobalHotkey:
    ID = 0x4E33

    def __init__(self, key: int = ord("S"), modifiers: int = CTRL_ALT) -> None:
        self._key, self._modifiers = key, modifiers
        self._ready, self._hit = threading.Event(), threading.Event()
        self._thread: threading.Thread | None = None
        self._registered = False
        self.thread_id = 0

    def start(self) -> bool:
        """False when another program, or another copy of this one, has the shortcut."""
        if sys.platform != "win32":
            return False
        self._ready.clear()
        self._thread = threading.Thread(target=self._loop, name="hotkey", daemon=True)
        self._thread.start()
        self._ready.wait(2.0)
        return self._registered

    @property
    def running(self) -> bool:
        return self._thread is not None and self._thread.is_alive()

    def pressed(self) -> bool:
        """True once after a press."""
        if not self._hit.is_set():
            return False
        self._hit.clear()
        return True

    def stop(self) -> None:
        if self._thread is not None and self._registered:
            ctypes.windll.user32.PostThreadMessageW(self.thread_id, WM_QUIT, 0, 0)
            self._thread.join(2.0)

    def _loop(self) -> None:
        from ctypes import wintypes

        user32, msg = ctypes.windll.user32, wintypes.MSG()
        self.thread_id = ctypes.windll.kernel32.GetCurrentThreadId()
        self._registered = bool(user32.RegisterHotKey(None, self.ID, self._modifiers, self._key))
        self._ready.set()
        if not self._registered:
            return
        try:
            while user32.GetMessageW(ctypes.byref(msg), None, 0, 0) > 0:
                if msg.message == WM_HOTKEY:
                    self._hit.set()
        finally:
            user32.UnregisterHotKey(None, self.ID)
