# SPDX-License-Identifier: GPL-3.0-or-later
"""The user's own home screen picture: conversion on the PC, copy to the goggles, and the settings next to it."""

from __future__ import annotations

from pathlib import Path
import re
import shutil
import subprocess
from types import SimpleNamespace

import pytest

from openn3display import analog, cli
from openn3display.config import StreamConfig

LOOK = (Path(__file__).resolve().parents[1] / "device" / "analog-sdr" / "n3_look.h").read_text(encoding="utf-8")
FFMPEG = shutil.which("ffmpeg")
SH = shutil.which("sh")


def _baseline(jpeg: bytes) -> tuple[int, int, str] | None:
    """Width, height and colour layout, only for the plain kind of JPEG that picture_ok() in n3_look.h lets through."""
    at = 2
    while jpeg[at] == 0xFF and jpeg[at + 1] != 0xDA:
        if jpeg[at + 1] == 0xC0:
            return int.from_bytes(jpeg[at + 7:at + 9]), int.from_bytes(jpeg[at + 5:at + 7]), jpeg[at + 11:at + 18:3].hex()
        at += 2 + int.from_bytes(jpeg[at + 2:at + 4])
    return None


@pytest.mark.skipif(not FFMPEG, reason="ffmpeg is not installed")
@pytest.mark.parametrize("size", ["600x900", "4000x1000", "64x64"])
def test_any_picture_becomes_one_the_goggles_accept(tmp_path: Path, size: str) -> None:
    src, out = tmp_path / "in.png", tmp_path / "out.jpg"
    subprocess.run([FFMPEG, "-loglevel", "error", "-f", "lavfi", "-i", f"testsrc=s={size}", "-frames:v", "1", src],
                   check=True, timeout=30)
    assert analog.convert_picture(src, out, FFMPEG) == ""
    # 4:2:0. The goggles' JPEG chip refused ffmpeg's 4:4:4, which is 121212 here.
    assert _baseline(out.read_bytes()) == (1920, 1080, "221111")
    assert out.stat().st_size <= analog.PICTURE_LIMIT


@pytest.mark.skipif(not FFMPEG, reason="ffmpeg is not installed")
def test_a_file_that_is_no_picture_is_refused(tmp_path: Path) -> None:
    src = tmp_path / "in.jpg"
    src.write_text("no picture")
    assert "can't be read" in analog.convert_picture(src, tmp_path / "out.jpg", FFMPEG)
    assert "missing" in analog.convert_picture(src, tmp_path / "out.jpg", str(tmp_path / "nowhere"))


def test_size_limit_and_number_match_the_goggles() -> None:
    assert "st.st_size <= 8 << 20" in LOOK and analog.PICTURE_LIMIT == 8 << 20
    names = re.search(r"enum \{ (PICTURE_DJI[^}]*) \}", LOOK)[1].split(", ")
    assert names.index("PICTURE_MINE") == 4


class _Goggles:
    """Runs the device scripts in a folder on this PC."""

    def __init__(self, home: Path, damaged: bool = False) -> None:
        self.home, self.damaged = home, damaged

    def adb(self, *args: str, timeout: float = 0) -> SimpleNamespace:
        if args[0] == "push":
            data = Path(args[1]).read_bytes()
            (self.home / args[2].rsplit("/", 1)[1]).write_bytes(data[:-1] if self.damaged else data)
        return SimpleNamespace(returncode=0, stdout="device", stderr="")

    def shell(self, command: str, timeout: float = 0) -> SimpleNamespace:
        home = self.home.as_posix()              # Git's sh on Windows: a backslash would escape the next letter
        command = command.replace("/vendor/mod_n3_menu.so", f"{home}/menu.so")
        return subprocess.run([SH, "-c", command.replace(analog.DEVICE_ANALOG_HOME, home)],
                              capture_output=True, text=True, timeout=20)


@pytest.fixture
def ctl(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> analog.AnalogController:
    if not SH or not shutil.which("sha256sum"):
        pytest.skip("needs a Unix shell")
    c = analog.AnalogController(StreamConfig())
    c.dev = _Goggles(tmp_path)
    monkeypatch.setattr(c, "_has_adb", lambda: True)
    monkeypatch.setattr(analog, "convert_picture", lambda _i, out, _f: out.write_bytes(b"new picture") and "")
    for name in ("bg_stars.jpg", "menu.so"):
        (tmp_path / name).write_bytes(b"x")
    return c


def test_sending_keeps_the_sound_settings(ctl: analog.AnalogController, tmp_path: Path) -> None:
    (tmp_path / "look.conf").write_text("picture=1\nsound=2\nvolume=150", newline="\n")
    ok, _ = ctl.send_background(tmp_path / "me.png")
    assert ok
    assert (tmp_path / "bg_mine.jpg").read_bytes() == b"new picture"
    assert (tmp_path / "look.conf").read_text().split() == ["sound=2", "volume=150", "picture=4"]
    assert not (tmp_path / "bg_mine.jpg.new").exists()


def test_a_damaged_copy_leaves_everything_as_it_was(ctl: analog.AnalogController, tmp_path: Path) -> None:
    (tmp_path / "bg_mine.jpg").write_bytes(b"old picture")
    (tmp_path / "look.conf").write_text("picture=2\n", newline="\n")
    ctl.dev.damaged = True
    ok, msg = ctl.send_background(tmp_path / "me.png")
    assert not ok and "complete" in msg
    assert (tmp_path / "bg_mine.jpg").read_bytes() == b"old picture"
    assert (tmp_path / "look.conf").read_text() == "picture=2\n"
    assert not (tmp_path / "bg_mine.jpg.new").exists()


def test_goggles_without_the_new_menu_are_not_written(ctl: analog.AnalogController, tmp_path: Path) -> None:
    (tmp_path / "menu.so").unlink()
    ok, msg = ctl.send_background(tmp_path / "me.png")
    assert not ok and "Install or update" in msg
    assert not (tmp_path / "bg_mine.jpg").exists() and not (tmp_path / "look.conf").exists()


def test_own_menu_color_keeps_the_other_settings(ctl: analog.AnalogController, tmp_path: Path) -> None:
    (tmp_path / "look.conf").write_text("panel=1\npicture=3\nmy_color=5\nsound=2\n", newline="\n")
    assert ctl.send_menu_color(0x2040FF)[0]
    assert (tmp_path / "look.conf").read_text().split() == ["picture=3", "sound=2", f"my_color={0x2040FF}", "panel=9"]
    assert not ctl.send_menu_color(-1)[0] and not ctl.send_menu_color(0x1000000)[0]
    (tmp_path / "menu.so").unlink()
    assert not ctl.send_menu_color(0)[0]
    assert "panel=9" in (tmp_path / "look.conf").read_text()


def test_own_choices_have_the_numbers_the_goggles_read() -> None:
    root = Path(__file__).resolve().parents[1] / "device" / "analog-sdr"
    for header, first, mine, number in (("n3_look.h", "PICTURE_DJI", "PICTURE_MINE", 4),
                                        ("n3_accent.h", "COLOR_DJI", "COLOR_MINE", 9)):
        text = (root / header).read_text(encoding="utf-8")
        names = [n.strip() for n in text[text.index(f"enum {{ {first}") + 7:].split("}")[0].split(",")]
        assert names.index(mine) == number


def test_every_command_reaches_the_command_line_instead_of_opening_the_window() -> None:
    src = Path(cli.__file__).parent
    commands = set(re.findall(r'add_parser\("([^"]+)"', (src / "cli.py").read_text(encoding="utf-8")))
    entry = set(re.findall(r'^        "([a-z-]+)",$', (src / "__main__.py").read_text(encoding="utf-8"), re.M))
    assert len(commands) > 20 and commands <= entry


def test_command_line(monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]) -> None:
    sent = []
    monkeypatch.setattr(cli.AnalogController, "send_background", lambda _s, p: sent.append(p) or (True, "Done."))
    assert cli.main(["analog-background", "me.png"]) == 0
    assert sent == [Path("me.png")] and "OK: Done." in capsys.readouterr().out
