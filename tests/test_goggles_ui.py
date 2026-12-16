# SPDX-License-Identifier: MIT
"""Analog menu, HUD and Settings > Analog page on the goggles."""

from __future__ import annotations

import os
import re
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1] / "device" / "analog-sdr"


def _source(name: str) -> str:
    return (ROOT / name).read_text(encoding="utf-8")


def _function(src: str, name: str) -> str:
    start = re.search(rf"^(?:static )?[\w ]+\**{name}\([^;{{]*\)\s*\{{", src, re.M)
    assert start, name
    return src[start.start():src.index("\n}", start.start())]


@pytest.fixture(scope="module")
def ui_test(tmp_path_factory: pytest.TempPathFactory) -> Path:
    compiler = shutil.which("gcc") or shutil.which("cc")
    if not compiler:
        pytest.skip("Host C compiler unavailable")
    exe = tmp_path_factory.mktemp("ui") / "ui.exe"
    extra = os.environ.get("N3_TEST_CFLAGS", "").split()
    subprocess.run([compiler, "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", *extra,
                    ROOT / "test_n3_ui.c", "-o", exe], check=True, timeout=90)
    return exe


@pytest.mark.parametrize("suite", ["conf", "menu", "hud", "draw", "readings"])
def test_native(ui_test: Path, tmp_path: Path, suite: str) -> None:
    out = subprocess.run([ui_test, suite], cwd=tmp_path, capture_output=True, text=True, timeout=120)
    assert out.returncode == 0, out.stdout + out.stderr


# ---------------------------------------------------------------- Settings > Analog

def test_settings_rows_in_order() -> None:
    define = _function(_source("mod_n3_menu.c"), "hook_define_menu")
    titles = ["Start Analog", "Band", "Channel", "Before you fly", "Picture shape", "Recording",
              "Status line", "Test picture"]
    at = [define.index(f'"{t}"') for t in titles]
    assert at == sorted(at)


def test_settings_write_one_conf_key_each() -> None:
    src = _source("mod_n3_menu.c")
    assert sorted(re.findall(r'conf_set_int\(PATH_ANALOG_CONF, "(\w+)"', src)) == ["aspect169", "dvr_mode", "osd"]
    assert '#define PATH_ANALOG_CONF  "/data/dji/analog/analog.conf"' in src
    for forbidden in ("fopen(", "fscanf(", "fprintf("):
        assert forbidden not in _source("n3_conf.h")


def test_settings_stand_down_row_by_row() -> None:
    """A missing row type never takes the whole page, or Start Analog, with it."""
    src = _source("mod_n3_menu.c")
    init = _function(src, "mod_n3_menu_init")
    required = init[init.index("if (!g_ew_new_obj"):]
    required = required[:required.index("{")]
    for name in ("g_action4", "g_switch4", "g_label4"):
        assert name in init and name not in required
    define = _function(src, "hook_define_menu")
    assert define.index("if (g_action4)") < define.index('"Start Analog"') < define.index('"Analog Mode"')
    assert "if (g_label4)" in define


def test_settings_start_requests_are_unchanged() -> None:
    src = _source("mod_n3_menu.c")
    assert '"start %c %d %u\\n"' in _function(src, "start_analog")
    assert '"synth 6\\n"' in _function(src, "start_test")
    mode = _function(src, "set_mode")  # the fallback list asks for the same things
    assert "start_analog(" in mode and "start_test(" in mode


def test_settings_follow_a_channel_changed_in_flight() -> None:
    src = _source("mod_n3_menu.c")
    load = _function(src, "load_choice")
    assert "st_mtim" in load
    for getter in ("get_band", "get_ch", "start_title"):
        assert "load_choice();" in _function(src, getter), getter


# ---------------------------------------------------------------- font licence

def test_font_licence_travels_with_the_font() -> None:
    repo = ROOT.parents[1]
    header = _source("n3_ui_font.h")
    assert "SPDX-License-Identifier: Apache-2.0" in header and "Roboto Medium" in header
    assert "Version 2.0, January 2004" in _source("LICENSE-Roboto.txt")
    notices = (repo / "THIRD_PARTY_NOTICES.md").read_text(encoding="utf-8")
    assert "n3_ui_font.h" in notices and "Roboto" in notices
    assert '"LICENSE-Roboto.txt"' in (repo / "build_exe.ps1").read_text(encoding="utf-8")
    assert "device/analog-sdr/LICENSE-Roboto.txt" in (repo / ".github/workflows/ci.yml").read_text(encoding="utf-8")
