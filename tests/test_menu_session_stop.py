# SPDX-License-Identifier: MIT
"""PC Stop during a session started from Settings > Analog (found live on 2026-12-15).

After a power-on that session runs as start_dji_system. su can neither see nor stop its
processes, so `stop` has to ask the session to end and wait for its own recovery."""

from __future__ import annotations

from pathlib import Path

import pytest

from test_wave4_lifecycle import _func, _read, _run_sh

BOOT = "11111111-2222-3333-4444-555555555555"


def _stop(tmp: Path, *, marker: str | None = f"{BOOT}:77", renderer_at: int = 0, ends_after: int | None = 4,
          ui_at: int = 0, hooked: int = 0) -> tuple[str, int]:
    """Run `stop`. The fake session starts its renderer at tick renderer_at, sees disp_stop, and is
    done ends_after ticks later; its UI is bound ui_at ticks after that."""
    src = _read("n3_analog_launcher.sh")
    funcs = "".join(_func(src, f) for f in ("mark_is_ours", "end_menu_session"))
    case = src[src.index("\n    stop)\n") + len("\n    stop)\n"):]
    case = case[:case.index(";;")]
    (tmp / "boot_id").write_bytes(f"{BOOT}\n".encode())
    if marker:
        (tmp / "menu_session").write_bytes(f"{marker}\n".encode())
    script = f"""RUN_DIR=.
MENU_SESSION=./menu_session
DISP_PID=./disp.pid
GFSK_MARK=./gfsk.saved; PERF_MARK=./perf.saved; MEDIA_MARK=./media.saved
T=0; SEEN=; DONE=
world() {{
    [ "$T" != {renderer_at} ] || [ ! -e menu_session ] || echo 5 > disp.pid
    if [ -z "$SEEN" ] && [ -e disp_stop ]; then
        [ -e disp.pid ] || echo "EARLY disp_stop"
        SEEN=$T
    fi
    if [ -n "$SEEN" ] && [ -z "$DONE" ] && [ {-1 if ends_after is None else ends_after} -ge 0 ] &&
       [ $((T - SEEN)) -ge {ends_after or 0} ]; then
        rm -f menu_session disp.pid; DONE=$T
    fi
}}
sleep() {{ T=$((T + 1)); world; }}
ui_sockets() {{ if [ -z "$SEEN" ] || {{ [ -n "$DONE" ] && [ $((T - DONE)) -ge {ui_at} ]; }}; then echo 1; else echo 0; fi; }}
hook_live() {{ [ {hooked} = 1 ]; }}
do_stop() {{ echo DIRECT; }}
world
""" + funcs.replace("/proc/sys/kernel/random/boot_id", "./boot_id") + f"main() {{\n{case}\n}}\nmain 2>&1\necho RC=$? T=$T\n"
    out = _run_sh(script, tmp).stdout.decode()
    return out, int(out.rsplit("T=", 1)[1])


def test_stop_lets_the_menu_session_end_itself(tmp_path: Path) -> None:
    out, _ = _stop(tmp_path, ends_after=20, ui_at=3)
    assert "ANALOG_STOPPED" in out and "DIRECT" not in out and "RC=0" in out
    assert not (tmp_path / "disp_stop").exists()


def test_stop_while_the_session_is_still_starting(tmp_path: Path) -> None:
    # prepare_live removes disp_stop, so a request before the renderer is up would be lost.
    out, ticks = _stop(tmp_path, renderer_at=15)
    assert "EARLY" not in out and "ANALOG_STOPPED" in out and ticks >= 15


@pytest.mark.parametrize("marker", [None, "an-older-boot:77"])
def test_stop_without_a_menu_session_is_unchanged(tmp_path: Path, marker: str | None) -> None:
    out, ticks = _stop(tmp_path, marker=marker)
    assert "DIRECT" in out and ticks == 0 and not (tmp_path / "disp_stop").exists()


def test_stop_takes_over_when_the_session_does_not_end(tmp_path: Path) -> None:
    out, ticks = _stop(tmp_path, ends_after=None)
    assert "WARN:" in out and "DIRECT" in out and 250 <= ticks <= 400
    assert not (tmp_path / "disp_stop").exists()


def test_stop_does_not_report_success_while_the_radio_is_hooked(tmp_path: Path) -> None:
    # Start c1 on 2026-12-15: the PC said OK while the radio still ran the Analog image.
    out, _ = _stop(tmp_path, hooked=1)
    assert "ANALOG_STOPPED" not in out and "DIRECT" in out


def test_supervisor_marks_the_whole_session() -> None:
    src = _read("n3_menu_supervisor.sh")
    body = src[src.index('log "Menu triggered Analog'):]
    mark, start = body.index('> "$MENU_SESSION"'), body.index("start-menu")
    assert mark < start
    # Removed on both ways out, and only after the UI is back.
    still_bound = body.index("Analog session ended with UI still bound")
    assert body.index('rm -f "$MENU_SESSION"', still_bound) < body.index("continue", still_bound)
    assert body.rindex('rm -f "$MENU_SESSION"') > body.rindex("launch_glasses_with_menu_once")
    assert '"$RUN_DIR/menu_session"' in src and '"$RUN_DIR/menu_session"' in _read("n3_analog_launcher.sh")


def test_a_marker_from_another_boot_is_cleaned_up() -> None:
    src = _read("n3_analog_launcher.sh")
    stale = src[src.index("    cleanup-stale)"):]
    assert "$MENU_SESSION" in stale[:stale.index("done")]
