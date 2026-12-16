# SPDX-License-Identifier: LicenseRef-PolyForm-Strict-1.0.0
"""MP4 recording quality and smoothness (docs/ANALOG_RESEARCH.md §25).

Clips recorded on the goggles on 2026-12-14 held 54-55 of 59.94 pictures/s at 2.7 Mbit/s.
"""

from __future__ import annotations

import re
import shutil
import subprocess
from pathlib import Path

import pytest

SDR = Path(__file__).resolve().parents[1] / "device" / "analog-sdr"


def _source(name: str) -> str:
    return (SDR / name).read_text(encoding="utf-8")


def _function(src: str, name: str) -> str:
    match = re.search(rf"^static [^\n;]*\b{name}\([^;{{]*\{{", src, re.M)
    assert match, name
    depth = 0
    for i in range(match.end() - 1, len(src)):
        depth += {"{": 1, "}": -1}.get(src[i], 0)
        if depth == 0:
            return src[match.start() : i + 1]
    raise AssertionError(name)


def test_native_queue_ring_and_file_thread(tmp_path: Path) -> None:
    compiler = shutil.which("gcc") or shutil.which("cc")
    if not compiler:
        pytest.skip("Host C compiler unavailable")
    exe = tmp_path / "writer.exe"
    subprocess.run([compiler, "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-cpp",
                    "-I", str(SDR.parent / "pc-display" / "include"), str(SDR / "test_n3_avc_writer.c"),
                    "-pthread", "-o", str(exe)], check=True, timeout=120)
    run = subprocess.run([str(exe)], cwd=tmp_path, capture_output=True, text=True, timeout=120)
    assert run.returncode == 0, run.stdout + run.stderr
    assert "all tests passed" in run.stdout


def test_bitrate_fits_a_1080p_recording() -> None:
    avc = _source("n3_avc.h")
    sd = int(re.search(r"#define AVC_BITRATE_SD (\d+)u", avc).group(1))
    assert 10_000_000 <= sd <= 16_000_000
    run = _function(avc, "avc_run")
    assert "nBitrate = 3000000" not in run
    assert run.index("AVC_BITRATE_SD") < run.index("OMX_SetParameter(")


def test_encoder_loop_never_touches_the_file() -> None:
    """A checkpoint (three fsync calls) every 3 s in the encoder loop cost pictures."""
    avc = _source("n3_avc.h")
    run, writer = _function(avc, "avc_run"), _function(avc, "avc_writer_main")
    loop = run[run.index("while (!failed && !enc.error) {") : run.index("wr.closing = 1;")]
    for call in ("avc_write(", "mp4_checkpoint(", "avc_space(", "avc_close(", "avc_start_file("):
        assert call not in loop, call
    assert "avc_write(" in writer and "mp4_checkpoint(" in writer and "avc_space(" in writer
    assert "OMX_" not in writer  # only the encoder loop talks to the encoder
    assert "wr.beat" in writer  # a hung encoder loop still lets avc.status go stale
    assert "pthread_join(wr.thread" in run


def test_pictures_are_copied_before_they_are_scaled() -> None:
    avc = _source("n3_avc.h")
    capture = _function(avc, "avc_capture_main")
    assert "avc_raw_take(" in capture and "FUTEX_WAIT" in capture and "shm_attach(" in capture
    assert "sdr_shm3_t *s" not in avc[avc.index("static void avc_render("):][:200]


def test_nothing_records_without_an_sd_card() -> None:
    """The owner's rule (2026-12-15): no SD card, no recording, in any format and from menu or PC."""
    avc, dvr = _source("n3_avc.h"), _source("n3_dvr.h")
    present = _function(avc, "sd_card_present")
    assert "SD_ROOT" in present and "st_dev !=" in present  # a bare folder is not a card
    control = _function(dvr, "record_control")
    refuse = control.index("if (!sd_card_present()) {")
    assert '"NO SD CARD - NOT RECORDING", 1, "No SD card, not recording"' in control[refuse:] and refuse < control.index("AVC_REQUEST, O_CREAT")
    assert refuse < control.index('"record-start')
    # A card pulled out while recording must not continue as AVI somewhere else.
    poll = _function(dvr, "dvr_poll")
    assert re.search(r"int again = [^;]*sd_card_present\(\)", poll)
    # Only the colour-bar bench (--avc-synth) may write to /data.
    assert "int internal = synth;" in _function(avc, "avc_run")


def test_avi_recorder_has_no_internal_folder() -> None:
    daemon = _source("s2_sdr_daemon_n3.c")
    clip = _function(daemon, "dvr_open_clip")
    assert "dvr_sd_mounted()" in clip
    for path in ("/sdcard/", "emulated", "ODJI_DIR"):
        assert path not in clip, path
    # A new card has no DCIM folder yet.
    assert clip.index('sys_mkdir("/mnt/media_rw/sdcard0/DCIM", ') < clip.index("sys_mkdir(root, ")


def test_format_label_names_one_format() -> None:
    control = _function(_source("n3_dvr.h"), "record_control")
    assert "if (mode != 1) {" in control
    assert '"MP4 CLEAN / AVI"' not in _source("n3_analog_disp.c")
