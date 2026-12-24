# SPDX-License-Identifier: GPL-3.0-or-later
"""Overnight sub-30 ms work, renderer side (n3_analog_disp.c, n3_vsync.h). Offline checks only.

The vsync probe and the race run by default (docs/ANALOG_RESEARCH.md 44); no_race turns both off, and exp_vsync keeps
the probe for its numbers. The race rule itself is unit-tested in C
(device/analog-sdr/test_n3_vsync.c, suite vsync of tests/test_analog_native.py); the latency it buys comes from
tools/audit/latency_model.py --race (tests/test_latency_race_model.py). The prestage chunks and restage= are on
by default and change no pixel."""

from __future__ import annotations

import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1] / "device" / "analog-sdr"


def _source(name: str) -> str:
    return (ROOT / name).read_text(encoding="utf-8")


def _function(src: str, name: str) -> str:
    start = re.search(rf"^(?:static )?[\w ]+\**\b{name}\([^;{{]*\)\s*\{{", src, re.M)
    assert start, name
    return src[start.start():src.index("\n}", start.start()) + 2]


DISP = _source("n3_analog_disp.c")
VS = _source("n3_vsync.h")


def test_header_is_ours_and_pure() -> None:
    assert VS.startswith("/* SPDX-License-Identifier: GPL-3.0-or-later */")
    includes = re.findall(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', VS, re.M)
    assert includes == ["stddef.h", "stdint.h"]
    assert '#include "n3_vsync.h"' in DISP
    assert '#define N3_VS_FLAG_PATH     "/data/local/tmp/odji/exp_vsync"' in VS
    assert '#define N3_RACE_FLAG_PATH   "/data/local/tmp/odji/exp_race"' in VS


def test_race_is_on_with_an_opt_out() -> None:
    assert "if (!present) return c;" in _function(VS, "n3_race_parse")
    assert "if (!c->on ||" in _function(VS, "n3_race_ok")
    update = _function(DISP, "exp_vsync_update")
    assert "exp_flag_read(N3_RACE_FLAG_PATH" in update and "exp_flag_read(N3_VS_FLAG_PATH" in update
    assert '#define N3_RACE_OFF_PATH    "/data/local/tmp/odji/no_race"' in VS
    assert "n3_race_parse(access(N3_RACE_OFF_PATH, F_OK) != 0, buf, n);" in update
    # the probe thread starts only for the race or its flag file, and only once
    assert update.index("if (!want || g_vs_started) return;") < update.index("pthread_create(&t, NULL, vsync_probe_main")
    read = _function(DISP, "exp_flag_read")
    assert "if (fd < 0) return 0;" in read
    main = _function(DISP, "main")
    # the files are re-read at start and at every 2 s report
    assert main.count("exp_vsync_update(ic.method == METHOD_LOW_DELAY);") == 3   # and when the method changes
    # the HAL symbols are looked up without must_sym (no "missing symbol" line on a stock run) and never called here
    assert 'dlsym(h_hal, "duss_hal_display_wait_sync_signal")' in main
    assert main.count("g_vs_wait(") == 0 and main.count("g_vs_timing_get(") == 0


def test_every_method_races_and_low_delay_has_the_smaller_margin() -> None:
    """tests/test_latency_race_model.py has its delay: about 12 ms less than the normal push, in the model."""
    update = _function(DISP, "exp_vsync_update")
    assert "if (!race) c.margin_us = low_delay ? N3_RACE_MARGIN_DEFAULT_US : N3_RACE_MARGIN_SAFE_US;" in update
    assert "c.margin_us += g_race_guard.extra_us;" in update
    assert "const int want = c.on || exp_flag_read(N3_VS_FLAG_PATH" in update
    main = _function(DISP, "main")
    assert "n3_race_guard_step(&g_race_guard, g_rc.late);" in main
    # the switch waits until a field is finished: no raced surface is left behind when the rule goes off
    switch = main.index("if (g_low_delay != (ic.method == METHOD_LOW_DELAY)) exp_vsync_update(")
    assert main.index("if (g_vs_want) race_field_end(") < switch < main.index("if (now - t_report >= 2000000ULL)")


def test_shown_us_counts_from_the_first_line_of_the_field() -> None:
    main = _function(DISP, "main")
    assert "uint64_t edge = raced ? g_rc.v_us : 0u;" in main
    assert "if (g_vs_want) edge = vsync_note_push(now_us());" in main
    assert "if (edge && g_rc.field_us) n3_lat_add(&g_shown, sts - g_rc.field_us, edge);" in main


def test_probe_stops_itself_and_stays_off_the_rt_budget_of_other_cores() -> None:
    probe = _function(DISP, "vsync_probe_main")
    assert "CPU_SET(3, &cores);" in probe                      # the display core, never the daemon's 1-2
    assert ".sched_priority = DISPLAY_FIFO_PRIO + 1" in probe
    assert "if (n3_vs_dead(&vs)) break;" in probe              # a wait that does not block
    assert "if (++errs >= 32u) break;" in probe                # a wait that keeps failing
    assert "usleep(2000);" in probe                            # never spins on errors
    assert "__atomic_store_n(&g_vs_stopped, 1u, __ATOMIC_RELEASE);" in probe
    grid = _function(DISP, "vsync_grid")
    assert "__atomic_load_n(&g_vs_stopped, __ATOMIC_ACQUIRE)" in grid and "return n3_vs_healthy(&s, now);" in grid


def test_race_push_is_gated_and_a_raced_surface_is_never_pushed_twice() -> None:
    decide = _function(DISP, "race_decide")
    gate = decide[:decide.index("return;")]
    for cond in ("!g_race.on", "g_dl.cap", "g_rc.surf >= 0", "g_rc.strip_on", "g_rc.cur.n == 0u",
                 "g_rc.field_us == 0u", "!vsync_grid(now, &last, &per)"):
        assert cond in gate, cond
    assert decide.index("n3_race_ok(") < decide.index("disp_push_counted(inst, plane, desc[surf])")
    main = _function(DISP, "main")
    # looked at after every staged piece, not only between the receiver's strips: the push may fall into one
    step = _function(DISP, "race_step")
    assert step.index("if (!g_race.on) return;") < step.index("race_track(") < step.index("race_decide(")
    stage = _function(DISP, "try_prestage_yuv")
    assert stage.index("st->done_y = y = y1;") < stage.index("race_step(st);") < stage.index("!= commit0) break;")
    assert main.index("g_rc.staging = pending_slot;") < main.index("try_prestage_yuv(") < main.index("race_step(&staged);")
    # at the commit: the normal push is skipped for a raced surface; a raced surface of another field is given up
    commit = main[main.index("const int same_field ="):]
    assert commit.index("if (raced && !same_field) {") < commit.index("slot = next_surface(surf_seq++);")
    skip = commit.index("if (!raced) {")
    assert skip < commit.index("if (g_dl.cap) {") < commit.index("rc = disp_push(disp_inst, plane, desc[slot]);")
    # the surface on VIDEO0 only ever takes rows of its own field
    assert "g_rc.surf >= 0 ? g_rc.gen : 0u, g_rc.slot);" in main
    stage = _function(DISP, "try_prestage_yuv")
    assert "if (only_gen && (gen != only_gen || b != only_slot)) return 0;" in stage
    # dropped fields, replays and stale draws give the raced surface up before drawing elsewhere
    assert main.count("g_rc.aborts++;") == 4


def test_prestage_chunks_change_no_pixel_and_finish_on_all_cores() -> None:
    assert "#define PRESTAGE_CHUNK 64" in DISP
    stage = _function(DISP, "try_prestage_yuv")
    loop = stage[stage.index("while (y < upto) {"):stage.index("uint64_t dt = now_us() - t0;")]
    assert "cubic_render_rows(" in loop and "y, y1, NULL, NULL);" in loop
    assert "!= commit0) break;" in loop
    assert "st->done_y = y;" in stage and "st->done_y = upto;" not in stage


def test_restage_counts_frames_scaled_from_row_zero() -> None:
    main = _function(DISP, "main")
    assert main.index("int y_from = staged_ok ? staged.done_y : 0;") < main.index("if (!staged_ok) restage_n++;")
    report = main[main.index('"shm3: frames=%u'):]
    assert "(unsigned)restage_n, dl, vs);" in report
    assert report.index("(unsigned)restage_n, dl, vs);") < report.index("restage_n = 0;")


def test_last_rows_do_not_wait_for_a_held_up_helper() -> None:
    finish = _function(DISP, "render_yuv_finish")
    # the helpers' last field is done before its description is overwritten, and the pieces are claimed once
    assert finish.index("render_join();") < finish.index("tail.src =") < finish.index("jobs[i].busy = 1;")
    assert "while (!__atomic_load_n(&tail.done[k], __ATOMIC_ACQUIRE))" in finish
    assert "if (now_us() >= until) tail_draw(k, &yuv_cache);" in finish
    # the canvas and the overlay are not touched again before the helpers are through
    main = _function(DISP, "main")
    assert main.index("rc = disp_push(disp_inst, plane, desc[slot]);") < main.index("render_join();")
    avc = _source("n3_avc.h")
    assert avc.index("render_yuv_finish(") < avc.index("render_join();")


def test_experiment_fields_only_reach_the_line_when_on() -> None:
    main = _function(DISP, "main")
    report = main[main.index('char vs[256] = "";'):main.index('"shm3: frames=%u')]
    assert report.index("if (g_vs_want) {") < report.index("vs_ok=%d")
    assert report.index("if (g_race.on && k > 0") < report.index("race=%u race_late=%u race_abort=%u")


def test_helper_cores_default_and_opt_in() -> None:
    """exp_helper_cores: the Core 1-2 affinity A/B of the bench plan, without a rebuild. Default unchanged."""
    assert "static int g_helper_core[2] = { 2, 1 };" in DISP
    assert '#define N3_HELPER_CORES_FLAG "/data/local/tmp/odji/exp_helper_cores"' in DISP
    read = _function(DISP, "helper_cores_read")
    assert "if (fd < 0) return;" in read and "a <= 3u" in read and "b <= 3u" in read
    helper = _function(DISP, "render_lower")
    assert "CPU_SET(g_helper_core[idx], &cores);" in helper
    main = _function(DISP, "main")
    assert main.index("helper_cores_read();") < main.index("render_helpers_start()")
