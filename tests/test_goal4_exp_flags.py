# SPDX-License-Identifier: GPL-3.0-or-later
"""Goal 4 weak-signal decoder experiments (weak_adapt, chroma_smooth): off by default, on only with the file
ODJI_DIR/exp_<name> at start or analog.cmd set-<name> 1, and with both off the decoder output stays byte-identical
to main. The identity itself is the golden-hash check in sdr/cvbs/test_cvbs_quality.c (suite cvbs_quality in
test_analog_native.py). This file checks the wiring and, when the main ref is there, rebuilds main's decoder and
compares hashes. Offline checks only."""

from __future__ import annotations

import os
import re
import shutil
import subprocess
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[1]
ROOT = REPO / "device" / "analog-sdr"
CVBS = ROOT / "sdr" / "cvbs"
DAEMON = (ROOT / "s2_sdr_daemon_n3.c").read_text(encoding="utf-8")

FLAGS = {  # analog.cmd prefix: (global, exp file)
    "set-weak-adapt ": ("g_weak_adapt", "exp_weak_adapt"),
    "set-chroma-smooth ": ("g_chroma_smooth", "exp_chroma_smooth"),
}


def _function(src: str, name: str) -> str:
    start = re.search(rf"^(?:static )?[\w ]+\**\b{name}\([^;{{]*\)\s*\{{", src, re.M)
    assert start, name
    return src[start.start():src.index("\n}", start.start()) + 2]


@pytest.mark.parametrize("prefix", sorted(FLAGS))
def test_flag_is_off_by_default_and_opt_in(prefix: str) -> None:
    var, exp = FLAGS[prefix]
    path = "PATH_EXP_" + exp[len("exp_"):].upper()
    assert f'#define {path}' in DAEMON and f'ODJI_DIR "/{exp}"' in DAEMON
    assert re.search(rf"^static int {var}\s*= 0;", DAEMON, re.M), var
    main = _function(DAEMON, "c_main")
    assert f"{var} = path_exists({path}) ? 1 : 0;" in main
    # the analog.cmd handler: its own offset, 0|1 only, next to the other decoder commands
    m = re.search(rf'starts_with\(line, "{re.escape(prefix)}"\)\) \{{\s*{var} = parse_dec\(line \+ (\d+)\) \? 1 : 0;', DAEMON)
    assert m and int(m[1]) == len(prefix), prefix
    assert DAEMON.count(f'"{prefix}"') == 1
    assert DAEMON.index('"set-auto-level "') < DAEMON.index(f'"{prefix}"') < DAEMON.index('"set-bw "')


def test_decoder_config_gets_the_flags_as_0_or_1() -> None:
    cfg = _function(DAEMON, "demod_ensure_config")
    assert "c.weak_adapt    = (u8)(g_weak_adapt ? 1 : 0);" in cfg
    assert "c.chroma_smooth = (u8)(g_chroma_smooth ? 1 : 0);" in cfg
    assert cfg.index("c.ext_magic") < cfg.index("c.weak_adapt")


def test_decoder_ignores_the_fields_without_the_magic() -> None:
    src = (CVBS / "cvbs.c").read_text(encoding="utf-8")
    gate = src[src.index("if (k->ext_magic != CVBS_CFG_EXT_MAGIC) {"):]
    gate = gate[:gate.index("}")]
    assert "k->weak_adapt = k->chroma_smooth = 0;" in gate


def test_closed_library_sources_do_not_include_the_decoder() -> None:
    for rel in ("device/analog-sdr/n3_analog_disp.c", "device/analog-sdr/mod_n3_menu.c",
                "device/video0-rx/n3_video0_rx.c", "host/dxgi-nvenc-sender/n3_dxgi_nvenc.cpp"):
        text = (REPO / rel).read_text(encoding="utf-8", errors="replace")
        assert not re.search(r'#\s*include\s*"[^"]*(sdr/|cvbs|s2_|atan2_)', text), rel


def _git(*args: str) -> subprocess.CompletedProcess[bytes]:
    return subprocess.run(["git", *args], cwd=REPO, capture_output=True, timeout=30)


def test_default_output_hashes_match_main(tmp_path: Path) -> None:
    """Build the bench against main's decoder sources and against this tree: the 'hash' lines must be equal."""
    compiler = shutil.which("gcc") or shutil.which("cc")
    if not compiler or not shutil.which("git"):
        pytest.skip("Host C compiler or git unavailable")
    assert compiler
    if _git("rev-parse", "--verify", "--quiet", "main^{commit}").returncode:
        pytest.skip("No main ref in this checkout")
    main_dir = tmp_path / "main"
    main_dir.mkdir()
    names = ("cvbs.c", "cvbs_sync.c", "cvbs_line.c", "cvbs_field.c", "cvbs_yuv.c", "cvbs.h", "cvbs_int.h",
             "cvbs_math.h", "cvbs_render.inc", "cvbs_std.h", "cvbs_yuv_neon.h", "channel.h")
    for name in names:
        blob = _git("show", f"main:device/analog-sdr/sdr/cvbs/{name}")
        if blob.returncode:
            pytest.skip(f"main has no {name}")
        (main_dir / name).write_bytes(blob.stdout)
    sdr = tmp_path / "sdr"  # test_cvbs.c includes ../video_lock.h
    sdr.mkdir()
    shutil.copy(ROOT / "sdr" / "video_lock.h", sdr / "video_lock.h")
    shutil.move(str(main_dir), str(sdr / "cvbs"))
    main_cvbs = sdr / "cvbs"
    for name in ("test_cvbs_quality.c", "test_cvbs.c", "test_neon_shim.h"):
        shutil.copy(CVBS / name, main_cvbs / name)
    extra = os.environ.get("N3_TEST_CFLAGS", "").split()
    inc = ["-I", str(ROOT.parent / "pc-display" / "include")]
    outs = []
    for tag, d in (("main", main_cvbs), ("tree", CVBS)):
        exe = tmp_path / f"q_{tag}.exe"
        srcs = [str(d / n) for n in ("test_cvbs_quality.c", "cvbs.c", "cvbs_sync.c", "cvbs_line.c", "cvbs_field.c", "cvbs_yuv.c")]
        subprocess.run([compiler, "-O3", *extra, *inc, *srcs, "-lm", "-o", str(exe)], check=True, timeout=120)
        run = subprocess.run([str(exe), "hash"], cwd=tmp_path, capture_output=True, check=True,
                             timeout=300 if extra else 120)
        outs.append([ln for ln in run.stdout.decode().splitlines() if ln.startswith("hash case")])
    assert outs[0] and outs[0] == outs[1]
    assert not any("garbage" in ln for ln in outs[1])
