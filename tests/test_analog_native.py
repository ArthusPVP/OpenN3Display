"""Exercise the N3 launcher's service lifecycle and the native DSP offline."""
import os
from pathlib import Path
import shutil
import subprocess

import pytest


ROOT = Path(__file__).resolve().parents[1] / "device" / "analog-sdr"


def test_gfsk_lifecycle(tmp_path: Path) -> None:
    shell = shutil.which("sh")
    if os.name == "nt":
        git_sh = Path(os.environ.get("ProgramFiles", "C:/Program Files")) / "Git/bin/sh.exe"
        if git_sh.exists():
            shell = str(git_sh)
    if not shell:
        pytest.skip("No POSIX shell available")
    launcher = (ROOT / "n3_analog_launcher.sh").read_text(encoding="utf-8")
    functions = launcher[launcher.index("GFSK_MARK="):launcher.index("\nstop_daemons() {")]
    # Use only the two functions, with no access to device properties.
    script = r"""
set -eu
RUN_DIR=.
bootid=first
state=running
enabled=1
changes=
duration="up 59 seconds"
uptime() { echo "$duration"; }
cat() {
    if [ "$1" = /proc/sys/kernel/random/boot_id ]; then echo "$bootid"
    else command cat "$@"; fi
}
getprop() {
    case "$1" in
        ro.product.device) echo e3t_zv300 ;;
        dji.prop.external_version) echo 01.00.09.00 ;;
        init.svc.dji_gfsk_agent) echo "$state" ;;
        dji.gfsk_agent_service) echo "$enabled" ;;
    esac
}
setprop() {
    [ "$1" = dji.gfsk_agent_service ] || exit 2
    changes="$changes$2"
    enabled=$2
    if [ "$2" = 0 ]; then state=stopped; else state=running; fi
}
""" + functions + r"""
gfsk_pause
duration="up 0 weeks, 0 days, 0 hours, 0 minutes"
gfsk_pause
duration="up 0 weeks, 0 days, 0 hours, 1 minute"
N3_KEEP_GFSK=1 gfsk_pause
state=stopped
gfsk_pause
gfsk_restore
[ -z "$changes" ]
state=running
gfsk_pause
[ "$changes" = 0 ]
[ -s "$GFSK_MARK" ]
gfsk_restore
gfsk_restore
[ "$changes" = 01 ]
[ ! -f "$GFSK_MARK" ]
gfsk_pause
bootid=second
gfsk_restore
[ "$changes" = 010 ]
[ ! -f "$GFSK_MARK" ]
"""
    result = subprocess.run([shell, "-s"], input=script.encode(), cwd=tmp_path, timeout=15)
    if os.name == "nt" and result.returncode == 0xC0000142:
        pytest.skip("Git Bash runtime could not initialize in this Windows environment")
    result.check_returncode()


def test_analog_scripts_match() -> None:
    for script in ROOT.glob("*.sh"):
        data = script.read_bytes()
        assert b"\r" not in data
        assert (ROOT.parent / "prebuilt" / "analog" / script.name).read_bytes() == data


@pytest.mark.parametrize("suite", ["cvbs", "gain"])
def test_native_replay(tmp_path: Path, suite: str) -> None:
    compiler = shutil.which("gcc") or shutil.which("cc")
    if not compiler:
        pytest.skip("Host C compiler unavailable")
    sdr = ROOT / "sdr"
    sources = [sdr / "test_n3_fast_gain.c"]
    if suite == "cvbs":
        sources = [sdr / "cvbs" / f"{name}.c" for name in
                   ("test_cvbs", "cvbs", "cvbs_sync", "cvbs_line", "cvbs_field")]
    exe = tmp_path / f"test_{suite}.exe"
    subprocess.run([compiler, "-O3", *sources, "-lm", "-o", exe], check=True, timeout=90)
    subprocess.run([exe], check=True, timeout=90)
