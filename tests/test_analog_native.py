"""Exercise the N3 launcher's service lifecycle and the native DSP offline."""
import os
from pathlib import Path
import shutil
import subprocess

import pytest


ROOT = Path(__file__).resolve().parents[1] / "device" / "analog-sdr"


def _posix_shell() -> str:
    shell = shutil.which("sh")
    if os.name == "nt":
        git_sh = Path(os.environ.get("ProgramFiles", "C:/Program Files")) / "Git/bin/sh.exe"
        if git_sh.exists():
            shell = str(git_sh)
    if not shell:
        pytest.skip("No POSIX shell available")
    return shell


def test_gfsk_lifecycle(tmp_path: Path) -> None:
    shell = _posix_shell()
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


def test_bg_services_lifecycle(tmp_path: Path) -> None:
    shell = _posix_shell()
    launcher = (ROOT / "n3_analog_launcher.sh").read_text(encoding="utf-8")
    functions = launcher[launcher.index("PERF_MARK="):launcher.index("\n# Only sessions that actually paused")]
    script = r"""
set -eu
RUN_DIR=.
bootid=first
perf_state=running
media_state=running
media_prop=1
changes=
cat() {
    if [ "$1" = /proc/sys/kernel/random/boot_id ]; then echo "$bootid"
    else command cat "$@"; fi
}
getprop() {
    case "$1" in
        ro.product.device) echo e3t_zv300 ;;
        dji.prop.external_version) echo 01.00.09.00 ;;
        init.svc.sys_perf_log) echo "$perf_state" ;;
        init.svc.dji_media_server) echo "$media_state" ;;
        dji.media_server) echo "$media_prop" ;;
    esac
}
setprop() {
    case "$1:$2" in
        ctl.stop:sys_perf_log) perf_state=stopped; changes="${changes}P-" ;;
        ctl.start:sys_perf_log) perf_state=running; changes="${changes}P+" ;;
        dji.media_server:0) media_prop=0; media_state=stopped; changes="${changes}M-" ;;
        dji.media_server:1) media_prop=1; media_state=running; changes="${changes}M+" ;;
        *) exit 2 ;;
    esac
}
""" + functions + r"""
N3_KEEP_PERF=1 N3_KEEP_MEDIA=1 bg_services_pause
bg_services_restore
[ -z "$changes" ]
bg_services_pause
[ "$changes" = "P-M-" ]
[ -s "$PERF_MARK" ] && [ -s "$MEDIA_MARK" ]
bg_services_restore
bg_services_restore
[ "$changes" = "P-M-M+P+" ]
[ ! -f "$PERF_MARK" ] && [ ! -f "$MEDIA_MARK" ]
bg_services_pause
bootid=second
bg_services_restore
[ "$changes" = "P-M-M+P+P-M-" ]
[ ! -f "$PERF_MARK" ] && [ ! -f "$MEDIA_MARK" ]
"""
    result = subprocess.run([shell, "-s"], input=script.encode(), cwd=tmp_path, timeout=15)
    if os.name == "nt" and result.returncode == 0xC0000142:
        pytest.skip("Git Bash runtime could not initialize in this Windows environment")
    result.check_returncode()


def test_generated_analog_boot_hook_claims_each_boot_once(tmp_path: Path) -> None:
    from types import SimpleNamespace
    from unittest.mock import MagicMock

    from openn3display.analog import AnalogController
    from openn3display.config import StreamConfig

    shell = _posix_shell()

    controller = AnalogController(StreamConfig())
    controller._ensure_adb = MagicMock(return_value=(True, ""))
    controller.dev = MagicMock()
    controller.dev.adb.return_value = SimpleNamespace(returncode=0, stdout="", stderr="")
    assert controller.install_bundle()[0]
    heredoc = next(
        c.args[0]
        for c in controller.dev.shell.call_args_list
        if c.args[0].startswith("cat > /data/dji/on_boot.sh")
    )
    hook = heredoc.split("\n", 1)[1].split("\nEOF\n", 1)[0]
    assert "n3_menu_supervisor.sh </dev/null" in hook
    hook = (
        hook.replace("/data/local/tmp", "./tmp")
        .replace("/data/dji", "./dji")
        .replace("/vendor/", "./vendor/")
    )
    (tmp_path / "on_boot.sh").write_bytes((hook + "\n").encode())
    script = r"""
set -eu
mkdir -p dji/analog tmp/odji
touch dji/analog/die_probe
echo running > tmp/odji/menu_supervisor.pid
cat() {
    if [ "$1" = /proc/sys/kernel/random/boot_id ]; then echo "$BOOT_ID_MOCK"
    else command cat "$@"; fi
}
cp() { echo copy >> copies; command cp "$@"; }
for BOOT_ID_MOCK in a1 b2 c3; do
    echo stale > tmp/odji/menu_supervisor.pid
    (. ./on_boot.sh) &
    one=$!
    (. ./on_boot.sh) &
    two=$!
    wait "$one"
    wait "$two"
    [ ! -e tmp/odji/menu_supervisor.pid ]
    echo running > tmp/odji/menu_supervisor.pid
    (. ./on_boot.sh)
    [ "$(cat tmp/odji/menu_supervisor.pid)" = running ]
done
[ "$(wc -l < copies)" -eq 3 ]
"""
    result = subprocess.run([shell, "-s"], input=script.encode(), cwd=tmp_path, timeout=15)
    if os.name == "nt" and result.returncode == 0xC0000142:
        pytest.skip("Git Bash runtime could not initialize in this Windows environment")
    result.check_returncode()


def test_persist_script_and_menu_constructor_locking() -> None:
    from openn3display.device import PERSIST_SCRIPT
    from openn3display.elf_validate import validate_bytes

    assert "persist_boot_${BOOT_ID}.done" in PERSIST_SCRIPT
    src = (ROOT / "mod_n3_menu.c").read_text(encoding="utf-8")
    for forbidden in ("fopen(", "fscanf(", "fprintf("):
        assert forbidden not in src
    assert "flock(fd, LOCK_EX)" in src
    report = validate_bytes((ROOT.parent / "prebuilt" / "analog" / "mod_n3_menu.so").read_bytes(), require_entry=True)
    assert report.entry_found is True


def test_analog_scripts_match() -> None:
    for script in ROOT.glob("*.sh"):
        data = script.read_bytes()
        assert b"\r" not in data
        assert (ROOT.parent / "prebuilt" / "analog" / script.name).read_bytes() == data


@pytest.mark.parametrize("suite", ["cvbs", "gain", "scale_yuv", "dvr_mjpeg"])
def test_native_replay(tmp_path: Path, suite: str) -> None:
    compiler = shutil.which("gcc") or shutil.which("cc")
    if not compiler:
        pytest.skip("Host C compiler unavailable")
    sdr = ROOT / "sdr"
    sources = [sdr / "test_n3_fast_gain.c"]
    if suite == "cvbs":
        sources = [sdr / "cvbs" / f"{name}.c" for name in
                   ("test_cvbs", "cvbs", "cvbs_sync", "cvbs_line", "cvbs_field", "cvbs_yuv")]
    elif suite == "scale_yuv":
        sources = [ROOT / "test_n3_scale_yuv.c"]
    elif suite == "dvr_mjpeg":
        sources = [sdr / "test_dvr_mjpeg.c"]
    exe = tmp_path / f"test_{suite}.exe"
    subprocess.run([compiler, "-O3", *sources, "-lm", "-o", exe], check=True, timeout=90)
    subprocess.run([exe], check=True, timeout=90)
