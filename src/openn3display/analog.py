"""Native 5.8 GHz Sparrow2 Analog FPV controller for DJI Goggles N3 (01.00.0900).

100% zero-/vendor-write architecture:
- Stages verified prebuilt binaries into /data/dji/analog/ (survives reboots)
- Runs volatile RAM-only Sparrow2 AP hook + 2-word N3 L1C2 Mute-Lock (s2_rf_switch.sh)
- Decodes NTSC/PAL video in four strips per field (s2_sdr_daemon)
- Renders full-screen 1080p NV12 directly on /dev/dji_display (n3_analog_disp)
  with 5D joystick channel/band tuning and Back-hold Digital O4 restore.
"""

from __future__ import annotations

import hashlib
import re
import subprocess
import time
import uuid
from pathlib import Path
from typing import Callable

from .compat import check_device_compatibility
from .config import StreamConfig
from .device import DeviceController
from .paths import bundled_analog_dir

FPV_BANDS: dict[str, list[int]] = {
    "R": [5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917],
    "F": [5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880],
    "E": [5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945],
    "B": [5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866],
    "A": [5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725],
}

ANALOG_FILES = (
    "die_probe",
    "s2_usb3_ctl",
    "s2_ap_hook.bin",
    "s2_cp_hook_n3.bin",
    "n3_cp_offsets.conf",
    "s2_sdr_daemon",
    "n3_analog_disp",
    "s2_rf_switch.sh",
    "n3_analog_launcher.sh",
    "n3_menu_supervisor.sh",
    "mod_n3_menu.so",
)

DEVICE_ANALOG_HOME = "/data/dji/analog"
DEVICE_LAUNCHER = f"{DEVICE_ANALOG_HOME}/n3_analog_launcher.sh"
START_LOG = "/data/local/tmp/odji/analog_start.log"
DEVICE_MENU_SUPERVISOR = f"{DEVICE_ANALOG_HOME}/n3_menu_supervisor.sh"
DEVICE_MENU_SO = "/vendor/mod_n3_menu.so"
DVR_ROOTS = (
    "/mnt/media_rw/sdcard0/DCIM/100MEDIA",
    "/mnt/media_rw/sdcard0/DCIM/OpenN3Display",
    "/sdcard/DCIM/OpenN3Display",
    "/mnt/media_rw/emulated/DCIM/OpenN3Display",
    "/data/local/tmp/odji/dvr",
    "/mnt/media_rw/sdcard0/DCIM/AnalG3N",
    "/sdcard/DCIM/AnalG3N",
)


MENU_FILES = {
    "die_probe": "odji_die_probe",
    "s2_usb3_ctl": "odji_s2_usb3_ctl",
    "s2_sdr_daemon": "odji_s2_sdr_daemon",
    "n3_analog_disp": "odji_n3_analog_disp",
    "mod_n3_menu.so": "mod_n3_menu.so",
}


def _menu_transaction(remove: bool = False) -> str:
    """Stage and verify every file before renaming. Keep backups through UI validation."""
    names = " ".join(MENU_FILES.values())
    script = """#!/system/bin/sh
cd /vendor || exit 1
names='""" + names + """'
rollback() {
    trap - EXIT HUP INT TERM
    rc=0
    for name in $names; do
        if [ -f ".odji_prev_$name" ]; then
            mv -f ".odji_prev_$name" "$name" || rc=1
        elif [ -f ".odji_absent_$name" ]; then
            rm -f "$name" || rc=1
        fi
        rm -f ".odji_stage_$name" ".odji_absent_$name" || rc=1
    done
    sync
    return "$rc"
}
case "$1" in
    rollback) rollback; exit $? ;;
    finish)
        for name in $names; do
            rm -f ".odji_prev_$name" ".odji_absent_$name" ".odji_stage_$name" || exit 1
        done
        rm -f .odji_stage_menu.so .odji_stage_die_probe .odji_stage_s2_usb3_ctl .odji_stage_s2_sdr_daemon .odji_stage_n3_analog_disp || exit 1
        sync
        exit $? ;;
    apply) ;;
    *) exit 1 ;;
esac
for name in $names; do
    for f in "$name" ".odji_prev_$name" ".odji_absent_$name" ".odji_stage_$name"; do
        [ ! -L "$f" ] || exit 1
        [ ! -e "$f" ] || { [ "$f" = "$name" ] && [ -f "$f" ]; } || exit 1
    done
done
trap 'rollback; exit 1' EXIT HUP INT TERM
"""
    checks = []
    if not remove:
        for asset, name in MENU_FILES.items():
            digest = hashlib.sha256((bundled_analog_dir() / asset).read_bytes()).hexdigest()
            script += f"cp {DEVICE_ANALOG_HOME}/{asset} .odji_stage_{name} && chmod 755 .odji_stage_{name} || exit 1\n"
            check = f'[ "$(sha256sum {name} | cut -d " " -f1)" = {digest} ] || exit 1\n'
            checks.append(check)
            script += check.replace(f"sha256sum {name}", f"sha256sum .odji_stage_{name}")
    script += """sync || exit 1
for name in $names; do
    if [ -e "$name" ]; then
        mv "$name" ".odji_prev_$name" || exit 1
    else
        : > ".odji_absent_$name" || exit 1
    fi
"""
    if not remove:
        script += '    mv ".odji_stage_$name" "$name" || exit 1\n'
    return script + "done\n" + "".join(checks) + "sync || exit 1\ntrap - EXIT HUP INT TERM\n"


def _clip_path(path: str) -> bool:
    root, _, name = path.rpartition("/")
    return root in DVR_ROOTS and bool(re.fullmatch(r"(?:N3|DJI)_[0-9]{4}\.(?:avi|mp4|mov)", name, re.I))



def channel_freq_mhz(band: str, ch: int) -> int:
    b = band.upper().strip()
    if b not in FPV_BANDS:
        raise ValueError(f"Invalid FPV band {band!r} (expected one of {', '.join(FPV_BANDS)})")
    if not (1 <= ch <= 8):
        raise ValueError(f"Invalid FPV channel {ch} (expected 1..8)")
    return FPV_BANDS[b][ch - 1]


def verify_analog_bundle(bundle_dir: Path | None = None) -> tuple[bool, str]:
    """Verify all bundled N3 analog binaries against SHA256SUMS.txt."""
    d = bundle_dir or bundled_analog_dir()
    sums_file = d / "SHA256SUMS.txt"
    if not sums_file.is_file():
        return False, f"Analog SHA256SUMS.txt missing at {sums_file}"
    expected: dict[str, str] = {}
    for line in sums_file.read_text(encoding="utf-8").splitlines():
        parts = line.strip().split()
        if len(parts) == 2:
            expected[parts[1]] = parts[0].lower()
    for name in ANALOG_FILES:
        fp = d / name
        if not fp.is_file():
            return False, f"Missing analog asset: {fp}"
        exp = expected.get(name)
        if not exp:
            return False, f"Missing SHA-256 entry for {name}"
        got = hashlib.sha256(fp.read_bytes()).hexdigest().lower()
        if got != exp:
            return False, f"SHA-256 mismatch for {name}: expected {exp[:12]}, got {got[:12]}"
    return True, f"All {len(ANALOG_FILES)} N3 analog assets verified"


class AnalogController:
    def __init__(self, cfg: StreamConfig, on_log: Callable[[str], None] | None = None) -> None:
        self.cfg = cfg
        self.dev = DeviceController(cfg, on_log=on_log)
        self.on_log = on_log or (lambda _m: None)

    def _has_adb(self) -> bool:
        try:
            r = self.dev.adb("get-state", timeout=4.0)
            if r.returncode == 0 and "device" in r.stdout:
                return True
            from . import device as _devmod

            if (time.monotonic() - _devmod._LAST_ADB_RESTART_AT) < 5.0:
                return self.dev.wait_for_adb_ready(timeout=3.0)
            return False
        except Exception:
            return False

    def _ensure_adb(self) -> tuple[bool, str]:
        if self._has_adb():
            return True, "ADB connected"
        if self.cfg.auto_enable_adb:
            return self.dev.enable_adb_session()
        return False, "ADB not connected. Enable ADB or install Persistent Root first."

    def install_bundle(self, *, enable_boot_sync: bool = True) -> tuple[bool, str]:
        """Stage SHA-256-verified N3 analog bundle into /data/dji/analog (zero /vendor writes)."""
        ok, msg = verify_analog_bundle()
        if not ok:
            return False, msg
        adb_ok, adb_msg = self._ensure_adb()
        if not adb_ok:
            return False, adb_msg

        d = bundled_analog_dir()
        self.on_log("Staging N3 5.8 GHz Analog bundle to /data/dji/analog (zero /vendor writes)...")
        self.dev.shell(f"mkdir -p {DEVICE_ANALOG_HOME} /data/local/tmp/odji")
        for name in ANALOG_FILES:
            r = self.dev.adb("push", str(d / name), f"{DEVICE_ANALOG_HOME}/{name}", timeout=25.0)
            if r.returncode != 0:
                return False, f"adb push {name} failed: {(r.stderr or r.stdout).strip()}"
        self.dev.shell(
            f"chmod 755 {DEVICE_ANALOG_HOME}/*; "
            f"cp {DEVICE_ANALOG_HOME}/die_probe /data/local/tmp/die_probe; "
            f"cp {DEVICE_ANALOG_HOME}/s2_usb3_ctl /data/local/tmp/s2_usb3_ctl; "
            f"for f in s2_ap_hook.bin s2_sdr_daemon n3_analog_disp s2_rf_switch.sh; do "
            f"cp {DEVICE_ANALOG_HOME}/$f /data/local/tmp/odji/$f; done; "
            f"chmod 755 /data/local/tmp/die_probe /data/local/tmp/s2_usb3_ctl /data/local/tmp/odji/*"
        )
        if enable_boot_sync:
            # Lightweight /data/dji/on_boot.sh sync so Persistent Root restores runtime copies,
            # clears stale pre-reboot PID/IPC files, and starts the Settings > Analog supervisor.
            # NOTE: Must use `[ -f ... ]` (not `-x`) because u:r:start_dji_system:s0 may be denied
            # SELinux execute-check on system_data_file while `/system/bin/sh <script>` only needs read!
            self.dev.shell(
                "cat > /data/dji/on_boot.sh << 'EOF'\n"
                "#!/system/bin/sh\n"
                "BOOT_ID=$(cat /proc/sys/kernel/random/boot_id 2>/dev/null)\n"
                "case \"$BOOT_ID\" in ''|*[!0-9a-f-]*) exit 0 ;; esac\n"
                "mkdir -p /data/local/tmp/odji || exit 1\n"
                "mkdir \"/data/local/tmp/odji/boot_${BOOT_ID}.done\" 2>/dev/null || exit 0\n"
                "rm -f /data/local/tmp/odji/menu_supervisor.pid /data/local/tmp/odji/menu_helper.pid "
                "/data/local/tmp/odji/glasses_stop /data/local/tmp/odji/glasses_start "
                "/data/local/tmp/odji/menu_trigger /data/local/tmp/odji/menu_guard "
                "/data/local/tmp/odji/analog-on /data/local/tmp/odji/analog-ack "
                "/data/local/tmp/odji/avc.status /data/local/tmp/odji/avc.request /data/local/tmp/odji/dvr.request\n"
                "for f in die_probe s2_usb3_ctl; do [ -f /data/dji/analog/$f ] && cp /data/dji/analog/$f /data/local/tmp/$f && chmod 755 /data/local/tmp/$f; done\n"
                "for f in s2_ap_hook.bin s2_sdr_daemon n3_analog_disp s2_rf_switch.sh; do [ -f /data/dji/analog/$f ] && cp /data/dji/analog/$f /data/local/tmp/odji/$f && chmod 755 /data/local/tmp/odji/$f; done\n"
                "if [ -f /vendor/mod_n3_menu.so ] && [ -f /data/dji/analog/n3_menu_supervisor.sh ]; then\n"
                "    nohup /system/bin/sh /data/dji/analog/n3_menu_supervisor.sh </dev/null >/dev/null 2>&1 &\n"
                "fi\n"
                "EOF\n"
                "chmod 755 /data/dji/on_boot.sh"
            )
        self.on_log("Analog bundle installed cleanly to /data/dji/analog/ (zero /vendor writes).")
        return True, "Analog bundle installed to /data/dji/analog/ (zero /vendor writes)."

    def _stop_glasses_clean(self) -> None:
        """Stop dji_glasses cleanly: setprop 0 FIRST, then graceful SIGTERM, escalate to SIGKILL only if needed."""
        import time

        self.dev.shell(
            "pkill -f '[n]3_menu_supervisor.sh' 2>/dev/null; "
            "rm -f /data/local/tmp/odji/menu_supervisor.pid /data/local/tmp/odji/menu_helper.pid "
            "/data/local/tmp/odji/glasses_stop /data/local/tmp/odji/glasses_start; true"
        )
        self.dev.shell("setprop dji.glasses_service 0")
        for _ in range(25):
            if self.dev.shell("getprop init.svc.dji_glasses").stdout.strip() == "stopped":
                break
            time.sleep(0.2)
        # su cannot see dji_services/start_dji_system processes (hidepid=2).
        # Old helpers and supervisors also retire once their pid file is gone.
        self.dev.run_in_dji_services(
            "pkill -f '[n]3_menu_supervisor.sh' 2>/dev/null; "
            "pkill -x dji_glasses 2>/dev/null; killall dji_glasses 2>/dev/null"
        )
        for _ in range(15):
            if self.dev.shell("grep -c 0x1c00 /proc/net/unix 2>/dev/null").stdout.strip() == "0":
                return
            time.sleep(0.2)
        self.dev.run_in_dji_services("pkill -9 -x dji_glasses 2>/dev/null; killall -9 dji_glasses 2>/dev/null")
        time.sleep(0.5)

    def _vendor_is_ro(self) -> bool:
        out = self.dev.shell("grep ' /vendor ' /proc/mounts 2>/dev/null").stdout
        return any(" ro," in line or "(ro," in line or " ro " in line for line in out.splitlines())

    def _menu_phase(self, phase: str) -> tuple[bool, str]:
        if phase not in ("apply", "finish", "rollback") or not self._vendor_is_ro():
            return False, "Unsafe transaction phase or /vendor not read-only."
        ok, detail = False, ""
        try:
            rw = self.dev.shell("mount -o remount,rw /vendor")
            if rw.returncode:
                detail = f"Failed remounting /vendor: {rw.stderr}"
            else:
                rc, error = self.dev.run_in_dji_services(f"/system/bin/sh /data/dji/.n3_menu_commit.sh {phase}")
                ok = rc == 0
                if not ok:
                    detail = f"Transactional /vendor menu commit failed ({phase}, rc={rc}): {error}"
        except Exception as exc:
            detail = f"Menu {phase} interrupted: {exc}"
        finally:
            for _ in range(3):
                try:
                    self.dev.shell("mount -o remount,ro /vendor")
                    if self._vendor_is_ro():
                        break
                except Exception:
                    continue
            else:
                ok = False
                detail += " Could not verify /vendor read-only."
        return ok, detail

    def _change_menu(self, remove: bool) -> tuple[bool, str]:
        compat = check_device_compatibility(self.dev, allow_unknown_firmware=False)
        if not compat.ok:
            return False, compat.reason
        from .mod_manager import verify_vendor_backups

        # Removal stays available without backups; it is the recovery path.
        backups_ok, backup_detail = (True, "") if remove else verify_vendor_backups(self.cfg.backup_dir)
        if not backups_ok:
            return False, f"Verified vendor backups are required before a /vendor write: {backup_detail}"
        st = self.dev.query_status()
        if st.battery_percent is None or st.battery_percent < 40:
            return False, "Menu changes require a verified charge of at least 40%."
        if not self._vendor_is_ro():
            return False, "/vendor is not mounted read-only."
        idle = self.dev.shell(
            "if pgrep -x n3_analog_disp >/dev/null || pgrep -x n3_avc >/dev/null "
            "|| pgrep -x s2_sdr_daemon >/dev/null || [ -e /data/local/tmp/odji/analog-on ]; "
            "then exit 1; fi; echo IDLE"
        )
        if idle.returncode or idle.stdout.strip() != "IDLE":
            return False, "Stop Analog and recording before changing the menu."
        script = _menu_transaction(remove)
        stage = self.dev.shell(
            "cat > /data/dji/.n3_menu_commit.sh << 'EOF'\n" + script +
            "EOF\nchmod 700 /data/dji/.n3_menu_commit.sh"
        )
        if stage.returncode:
            return False, "Failed staging menu transaction."
        applied = success = False
        error = ""
        try:
            self._stop_glasses_clean()
            map_ok, mapped, err = self.dev.find_mapped_pids(DEVICE_MENU_SO)
            if not map_ok or mapped:
                raise RuntimeError(f"Could not confirm menu is unmapped: {mapped} {err}")
            applied, detail = self._menu_phase("apply")
            if not applied:
                # A lost transport acknowledgement can follow successful renames.
                # Preserve the recovery script if the actual state is unknown.
                pending = self.dev.shell(
                    "for f in /vendor/.odji_prev_* /vendor/.odji_absent_*; do "
                    '[ ! -e "$f" ] || exit 1; done; echo CLEAR'
                )
                if pending.returncode or pending.stdout.strip() != "CLEAR":
                    detail += " Rollback incomplete. Preserved transaction files for recovery."
                raise RuntimeError(detail)
            paths = " ".join(f"/vendor/{n}" for n in MENU_FILES.values())
            if remove:
                check = self.dev.shell(f'for f in {paths}; do [ ! -e "$f" ] || exit 1; done; echo GONE')
                if check.returncode or check.stdout.strip() != "GONE":
                    raise RuntimeError("Menu removal verification failed.")
                ok, msg = self.dev.restore_stock_ui()
                if not ok:
                    raise RuntimeError(msg)
            else:
                check = self.dev.shell(f"sha256sum {paths}")
                expected = [
                    [hashlib.sha256((bundled_analog_dir() / src).read_bytes()).hexdigest(), f"/vendor/{dst}"]
                    for src, dst in MENU_FILES.items()
                ]
                if check.returncode or [line.split() for line in check.stdout.splitlines()] != expected:
                    raise RuntimeError("Menu SHA-256 verification failed.")
                self._start_single_menu_ui()
            success = True
            ok, detail = self._menu_phase("finish")
            if not ok:
                return False, f"Menu change verified but backup cleanup failed. {detail}"
        except Exception as exc:
            error = str(exc) or "Menu change failed."
            if applied and not success:
                self._stop_glasses_clean()
                rolled, detail = self._menu_phase("rollback")
                if not rolled:
                    error += f" Rollback incomplete. {detail}"
        finally:
            if not success:
                self.dev.restore_stock_ui()
            if "Rollback incomplete" not in error:
                self.dev.shell("rm -f /data/dji/.n3_menu_commit.sh /data/dji/.n3_menu_stage")
        if error:
            return False, error
        return True, "Removed Analog menu and restored stock UI." if remove else "Native Settings > Analog menu installed."

    def _menu_ui_counts(self) -> tuple[int, int, int]:
        """Return (0x1c00 sockets, 'N3 guard ready' lines, 'initialized cleanly' lines)."""
        out = self.dev.shell(
            "cd /data/local/tmp/odji && echo $(grep -c 0x1c00 /proc/net/unix) "
            "$(grep -o 'N3 guard ready' n3_menu.log 2>/dev/null | wc -l) "
            "$(grep -o 'initialized cleanly' n3_menu.log 2>/dev/null | wc -l)"
        ).stdout.split()
        try:
            sockets, guards, inits = (int(v) for v in out[:3])
        except ValueError:
            return -1, -1, -1
        return sockets, guards, inits

    def _start_single_menu_ui(self) -> None:
        """Start exactly one dji_glasses with the menu library and prove it.

        A command sent through run_in_dji_services can execute twice: on
        2026-12-13 a direct launch started two dji_glasses within 1 ms, which
        fought over GRAP0. The helper is singleton-locked on the device, and
        dji_glasses is only ever started by it under an O_EXCL launch lock.
        """
        run = "/data/local/tmp/odji"
        self.dev.shell(
            f"cd {run} && rm -f n3_menu.log menu_guard menu_trigger analog-on analog-ack "
            "glasses_start glasses_stop glasses_launch.lock menu_helper.lock"
        )
        rc, err = self.dev.run_in_dji_services(f"/system/bin/sh {DEVICE_MENU_SUPERVISOR} helper >/dev/null 2>&1 &")
        if rc:
            raise RuntimeError(err)
        for _ in range(30):
            if self.dev.shell(f"cat {run}/menu_helper.pid 2>/dev/null").stdout.strip():
                break
            time.sleep(0.2)
        else:
            raise RuntimeError("Menu helper did not come online.")
        if self.dev.shell(f"nohup /system/bin/sh {DEVICE_MENU_SUPERVISOR} >/dev/null 2>&1 </dev/null &").returncode:
            raise RuntimeError("Menu supervisor failed to launch.")
        if self.dev.shell(f"echo 1 > {run}/glasses_start").returncode:
            raise RuntimeError("Could not request the menu UI start.")
        counts = (0, 0, 0)
        for _ in range(40):
            time.sleep(0.5)
            counts = self._menu_ui_counts()
            if counts == (1, 1, 1):
                break
        else:
            raise RuntimeError(f"Menu UI did not start exactly once (sockets, guards, inits = {counts}).")
        # A late duplicate would log a second guard line or bind a second socket.
        time.sleep(2.0)
        counts = self._menu_ui_counts()
        if counts != (1, 1, 1):
            raise RuntimeError(f"More than one menu UI instance detected (sockets, guards, inits = {counts}).")

    def install_native_menu(self) -> tuple[bool, str]:
        from .elf_validate import validate_executable, validate_library

        try:
            for asset in MENU_FILES:
                validator = validate_library if asset.endswith(".so") else validate_executable
                validator(bundled_analog_dir() / asset)
        except Exception as exc:
            return False, f"ELF64 validation failed before /vendor write: {exc}"
        ok, msg = self.install_bundle(enable_boot_sync=True)
        return self._change_menu(False) if ok else (False, msg)

    def remove_native_menu(self) -> tuple[bool, str]:
        ok, msg = self._ensure_adb()
        return self._change_menu(True) if ok else (False, msg)

    def uninstall_bundle(self) -> tuple[bool, str]:
        adb_ok, adb_msg = self._ensure_adb()
        if not adb_ok:
            return False, adb_msg
        self.on_log("Stopping analog & removing /data/dji/analog/...")
        stop_ok, stop_msg = self.stop_analog()
        if not stop_ok:
            return False, f"Failed stopping Analog / restoring stock UI before uninstall: {stop_msg}"
        r = self.dev.shell(
            f"rm -rf {DEVICE_ANALOG_HOME} /data/dji/on_boot.sh "
            "/data/local/tmp/die_probe /data/local/tmp/s2_usb3_ctl "
            "/data/local/tmp/odji/s2_* /data/local/tmp/odji/n3_analog_disp "
            "/data/local/tmp/odji/analog.* /data/local/tmp/odji/sdr-shm.bin"
        )
        if r.returncode != 0:
            return False, f"Failed removing Analog bundle: {(r.stderr or r.stdout).strip()}"
        return True, "Analog bundle removed cleanly. Goggles restored to stock Digital O4."

    def uninstall_everything(self) -> tuple[bool, str]:
        """Auto-detect and cleanly remove ALL OpenN3Display files from the goggles.

        Automatically enables session-only ADB if needed, inspects /vendor, /data/dji,
        /cache/upgrade_test, and /data/local/tmp, removes every installed component in
        safe order, verifies stock UI, and instructs the user to disconnect & reboot.
        """
        if not self._has_adb():
            self.on_log("ADB not active — enabling session-only ADB to inspect and clean goggles...")
            adb_ok, adb_msg = self.dev.enable_adb_session()
            if not adb_ok:
                return False, f"Could not enable session ADB: {adb_msg}"

        self.on_log("Scanning goggles for all installed OpenN3Display components...")
        probe = self.dev.shell(
            "(pgrep -f '[n]3_analog_disp|[s]2_sdr_daemon|[s]2_rf_switch' >/dev/null 2>&1 "
            "|| /data/dji/analog/s2_usb3_ctl ping >/dev/null 2>&1 "
            "|| /data/local/tmp/s2_usb3_ctl ping >/dev/null 2>&1) && echo RUN=1 || echo RUN=0; "
            "pgrep -f '[n]3_video0_rx' >/dev/null 2>&1 && echo V0=1 || echo V0=0; "
            "pgrep -f '[n]3_menu_supervisor.sh' >/dev/null 2>&1 && echo SUP=1 || echo SUP=0; "
            "[ -e /vendor/mod_n3_menu.so ] && echo MENU=1 || echo MENU=0; "
            "for f in /vendor/odji_n3_analog_disp /vendor/odji_s2_sdr_daemon /vendor/odji_die_probe "
            '/vendor/odji_s2_usb3_ctl /vendor/.odji_stage_*; do [ ! -e "$f" ] || echo ODJI_V=1; done; '
            "[ -e /vendor/mod_pc_display_exp.so ] && echo EXP=1 || echo EXP=0; "
            "([ -d /data/dji/analog ] || [ -f /data/dji/on_boot.sh ] || [ -f /data/dji/.n3_menu_commit.sh ] "
            "|| [ -f /data/dji/.n3_menu_stage ] || [ -f /data/dji/glasses_menu.log ]) && echo BUNDLE=1 || echo BUNDLE=0; "
            "([ -d /data/local/tmp/odji ] || [ -e /data/local/tmp/die_probe ] || [ -e /data/local/tmp/s2_usb3_ctl ] "
            "|| [ -e /data/local/tmp/run_pcd_exp.sh ] "
            "|| ls /data/local/tmp/sdr-* /data/local/tmp/s2_* /data/local/tmp/n3_* /data/local/tmp/pc-display* >/dev/null 2>&1) "
            "&& echo SCRATCH=1 || echo SCRATCH=0",
            timeout=12.0,
        )
        if probe.returncode != 0:
            err_scan = (probe.stderr or probe.stdout or f"exit code {probe.returncode}").strip()
            return False, f"Failed scanning goggles for installed components: {err_scan}"

        out = probe.stdout or ""
        has_run = "RUN=1" in out
        has_v0 = "V0=1" in out
        has_sup = "SUP=1" in out
        has_menu = ("MENU=1" in out) or ("ODJI_V=1" in out)
        has_exp = "EXP=1" in out
        has_bundle = "BUNDLE=1" in out
        has_scratch = "SCRATCH=1" in out
        has_persist, _ = self.dev.check_persistent_root()

        removed: list[str] = []
        errors: list[str] = []

        if has_run:
            self.on_log("Active Analog session detected — stopping Analog & restoring Digital O4 before uninstall...")
            ok_s, msg_s = self.stop_analog()
            still_active = self.dev.shell(
                "(pgrep -f '[n]3_analog_disp|[s]2_sdr_daemon' >/dev/null 2>&1 "
                "|| /data/dji/analog/s2_usb3_ctl ping >/dev/null 2>&1 "
                "|| /data/local/tmp/s2_usb3_ctl ping >/dev/null 2>&1) && echo ACTIVE || echo STOPPED",
                timeout=8.0,
            )
            if not ok_s or "ACTIVE" in (still_active.stdout or ""):
                return (
                    False,
                    "Safety abort: could not cleanly stop active Analog session before removing files "
                    f"({msg_s}). Please click 'Stop & Restore O4' first, confirm stock Digital O4 is back, and retry.",
                )
            removed.append("Active Analog session stopped & Digital O4 restored")

        if has_v0:
            self.on_log("Active PC VIDEO0 receiver detected — stopping before uninstall...")
            self.dev.shell("pkill -f '[n]3_video0_rx' 2>/dev/null || true", timeout=8.0)
            ok_v0, msg_v0 = self.dev.restore_stock_ui()
            if not ok_v0:
                return (
                    False,
                    "Safety abort: could not stop active PC VIDEO0 receiver before removing files "
                    f"({msg_v0}). Click 'Restore Stock UI' first, then retry.",
                )
            removed.append("Active PC VIDEO0 receiver stopped")

        if has_menu:
            self.on_log("Removing native Settings > Analog menu (/vendor/mod_n3_menu.so + /vendor/odji_*)...")
            ok_m, msg_m = self.remove_native_menu()
            if ok_m:
                removed.append("Native Settings > Analog menu (/vendor/mod_n3_menu.so & /vendor/odji_*)")
            else:
                return False, f"Remove Menu: {msg_m}"

        if has_exp:
            self.on_log("Removing legacy /vendor/mod_pc_display_exp.so...")
            self._stop_glasses_clean()
            rw_e = self.dev.shell("mount -o remount,rw /vendor")
            if rw_e.returncode != 0:
                errors.append(f"Remove legacy OMX mod: remount rw failed ({(rw_e.stderr or rw_e.stdout).strip()})")
            else:
                try:
                    rc_e, err_e = self.dev.run_in_dji_services("rm -f /vendor/mod_pc_display_exp.so && sync")
                finally:
                    self.dev.shell("mount -o remount,ro /vendor")
                still_exp = self.dev.shell("[ -e /vendor/mod_pc_display_exp.so ] && echo EXISTS || echo GONE").stdout
                if rc_e == 0 and "EXISTS" not in still_exp and self._vendor_is_ro():
                    removed.append("Legacy OMX mod (/vendor/mod_pc_display_exp.so)")
                else:
                    errors.append(f"Remove legacy OMX mod: rc={rc_e} {err_e}".strip())

        # Uninstall Persistent Root BEFORE wiping /data/local/tmp/odji (uninstall_persistent_root uses pchk)
        if has_persist:
            self.on_log("Removing Persistent Root (/cache/upgrade_test/)...")
            ok_p, msg_p = self.dev.uninstall_persistent_root()
            if ok_p:
                removed.append("Persistent Root (/cache/upgrade_test/)")
            else:
                errors.append(f"Remove Persistent Root: {msg_p}")

        if has_bundle or has_scratch or has_persist or has_menu or has_exp or has_sup:
            self.on_log("Removing /data/dji/analog/, /data/dji/on_boot.sh, and scratch files...")
            r_rm = self.dev.shell(
                "pkill -f '[n]3_menu_supervisor.sh' 2>/dev/null || true; "
                "pkill -f '[n]3_video0_rx' 2>/dev/null || true; "
                f"rm -rf {DEVICE_ANALOG_HOME} /data/dji/on_boot.sh /data/dji/glasses_menu.log "
                "/data/dji/.n3_menu_stage /data/dji/.n3_menu_commit.sh "
                "/data/local/tmp/die_probe /data/local/tmp/s2_usb3_ctl "
                "/data/local/tmp/run_pcd_exp.sh /data/local/tmp/pc-display* /data/local/tmp/ui.out "
                "/data/local/tmp/v0.log /data/local/tmp/sdr-* /data/local/tmp/s2_* /data/local/tmp/n3_* || exit 1; "
                "[ ! -L /data/local/tmp/odji ] || exit 1; "
                "[ -d /data/local/tmp/odji ] || exit 0; cd /data/local/tmp/odji || exit 1; "
                'for f in ./* ./.[!.]* ./..?*; do [ "$f" = ./dvr ] || rm -rf "$f" || exit 1; done; '
                "cd .. && { rmdir odji 2>/dev/null || test -d odji/dvr; }",
                timeout=15.0,
            )
            if r_rm.returncode == 0:
                if has_bundle:
                    removed.append("Analog bundle & boot hook (/data/dji/analog, /data/dji/on_boot.sh)")
                if has_scratch:
                    removed.append("Temporary runtime files (/data/local/tmp/odji)")
            else:
                detail = (r_rm.stderr or r_rm.stdout or f"exit code {r_rm.returncode}").strip()
                errors.append(f"Remove /data files: {detail}")

        restored, restore_msg = self.dev.restore_stock_ui()
        if not restored:
            errors.append(f"Restore stock UI: {restore_msg}")

        if errors:
            summary = "Partial uninstall — some items failed:\n• " + "\n• ".join(errors)
            if removed:
                summary += "\n\nRemoved:\n• " + "\n• ".join(removed)
            return False, summary

        if not removed:
            return (
                True,
                "Your goggles are already 100% stock — no OpenN3Display files were found.\n\n"
                "You can safely disconnect USB and reboot your goggles to clear the temporary ADB session.",
            )

        items_txt = "\n".join(f"• {x}" for x in removed)
        self.on_log("Uninstall Everything complete — goggles restored to 100% stock.")
        return (
            True,
            f"Successfully removed all OpenN3Display components:\n\n{items_txt}\n\n"
            "Next step: Disconnect USB and reboot your goggles to complete restoration to 100% stock.",
        )

    def is_installed(self) -> bool:
        if not self._has_adb():
            return False
        r = self.dev.shell(f"[ -x {DEVICE_LAUNCHER} ] && echo YES || echo NO", timeout=5.0)
        return "YES" in r.stdout

    def query_analog_status(self, *, persist_armed: bool | None = None) -> dict[str, object]:
        """Fast single-ADB query of Analog bundle, native menu, persist, Sparrow2 hook, and live renderer state."""
        res: dict[str, object] = {
            "adb_ok": False,
            "bundle_installed": False,
            "menu_installed": False,
            "persist_armed": False,
            "on_boot_menu_ok": False,
            "menu_persistent": False,
            "analog_running": False,
            "sparrow2_hook": False,
            "recording": False,
            "dvr_frames": 0,
            "dvr_file": None,
            "freq_mhz": None,
            "rssi_db": None,
        }
        if not self._has_adb():
            return res
        res["adb_ok"] = True
        r = self.dev.shell(
            f"[ -x {DEVICE_LAUNCHER} ] && echo BUNDLE=1 || echo BUNDLE=0; "
            f"[ -f {DEVICE_MENU_SO} ] && echo MENU=1 || echo MENU=0; "
            "(grep -q n3_menu_supervisor /data/dji/on_boot.sh 2>/dev/null && [ ! -f /data/local/tmp/odji/no_menu ]) "
            "&& echo BOOTMENU=1 || echo BOOTMENU=0; "
            "pgrep -x n3_analog_disp >/dev/null 2>&1 && echo DISP=1 || echo DISP=0; "
            f"({DEVICE_ANALOG_HOME}/s2_usb3_ctl ping >/dev/null 2>&1 || /data/local/tmp/s2_usb3_ctl ping >/dev/null 2>&1) "
            "&& echo HOOK=1 || echo HOOK=0; "
            "cat /data/local/tmp/odji/avc.status /data/local/tmp/odji/analog.status 2>/dev/null",
            timeout=6.0,
        )
        out = r.stdout or ""
        if persist_armed is None:
            persist_armed, _ = self.dev.check_persistent_root()
        res["bundle_installed"] = "BUNDLE=1" in out
        res["menu_installed"] = "MENU=1" in out
        res["persist_armed"] = bool(persist_armed)
        res["on_boot_menu_ok"] = "BOOTMENU=1" in out
        res["menu_persistent"] = bool(res["menu_installed"] and res["persist_armed"] and res["on_boot_menu_ok"])
        res["analog_running"] = "DISP=1" in out
        # The streaming daemon owns the bulk interface, so a separate
        # ping may fail while the live session is healthy.
        res["sparrow2_hook"] = "HOOK=1" in out or (
            res["analog_running"] and "die=Sparrow2-Analog-RX" in out
        )
        m_f = re.search(r"freq[=:]\s*(\d{4})", out)
        if m_f:
            res["freq_mhz"] = int(m_f.group(1))
        elif res["analog_running"]:
            band = re.search(r"tuned_band=([0-4])\b", out)
            channel = re.search(r"tuned_ch=([1-8])\b", out)
            if band and channel:
                res["freq_mhz"] = channel_freq_mhz("ABEFR"[int(band[1])], int(channel[1]))
        m_r = re.search(r"(?:rssi|signal_db)[=:]\s*(-?\d+)", out)
        if m_r:
            res["rssi_db"] = int(m_r.group(1))
        m_rec = re.search(r"^recording=([01])\b", out, re.M)
        if m_rec:
            res["recording"] = bool(res["analog_running"]) and m_rec.group(1) == "1"
        m_df = re.search(r"^dvr_frames=(\d+)\b", out, re.M)
        if m_df:
            res["dvr_frames"] = int(m_df.group(1))
        m_dp = re.search(r"^dvr_file=(/\S+)", out, re.M)
        if m_dp:
            res["dvr_file"] = m_dp.group(1)
        return res

    def start_analog(self, band: str = "R", ch: int = 5) -> tuple[bool, str]:
        band = band.strip().upper()
        freq = channel_freq_mhz(band, ch)
        adb_ok, adb_msg = self._ensure_adb()
        if not adb_ok:
            return False, adb_msg
        compat = check_device_compatibility(self.dev)
        if not compat.ok:
            return False, compat.reason
        if not self.is_installed():
            ok, msg = self.install_bundle()
            if not ok:
                return False, msg
        self.on_log(f"Starting native 5.8 GHz Analog on {band}{ch} ({freq} MHz). Allow up to 60s for Sparrow2.")
        # A USB reset may lose even the launch acknowledgement. Never dispatch
        # twice, and never accept a previous session's log in that case.
        session = uuid.uuid4().hex
        launch = (
            f"mkdir -p /data/local/tmp/odji || exit 1; : >{START_LOG} || exit 1; "
            f"echo {session} >{START_LOG}.id || exit 1; "
            f"nohup /system/bin/sh {DEVICE_LAUNCHER} start {band} {ch} {freq} 0 "
            f">{START_LOG} 2>&1 </dev/null &"
        )
        probe = (
            f'[ "$(cat {START_LOG}.id)" = {session} ] || exit 1; '
            f"cat {START_LOG}; echo; "
            "if pgrep -x n3_analog_disp >/dev/null 2>&1 && [ -s /data/local/tmp/odji/sdr-shm.bin ]; then echo DISP=1; fi"
        )
        deadline = time.monotonic() + 60.0
        try:
            r = self.dev.shell(launch, timeout=5.0)
            last = r.stderr.strip()
        except subprocess.TimeoutExpired:
            last = "ADB launch acknowledgement timed out"
        while (remaining := deadline - time.monotonic()) > 0:
            time.sleep(min(1.5, remaining))
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            try:
                r = self.dev.shell(probe, timeout=min(4.0, remaining))
            except subprocess.TimeoutExpired:
                continue
            if r.returncode:
                last = r.stderr.strip() or last
                continue
            out = r.stdout.strip()
            if re.search(r"\b(?:ERROR|ABORT):", out):
                return False, out
            if "ANALOG_STARTED" in out or ("SETUP OK" in out and "DISP=1" in out.splitlines()):
                msg = f"Live Analog active on {band}{ch} ({freq} MHz)"
                self.on_log(f"{msg}. Press OK for controls or hold Back to exit.")
                return True, msg
            last = out or last
        return False, f"Analog start unconfirmed after 60s. Check {START_LOG}.\n{last[-1000:]}"

    def stop_analog(self) -> tuple[bool, str]:
        adb_ok, adb_msg = self._ensure_adb()
        if not adb_ok:
            return False, adb_msg
        self.on_log("Stopping Analog mode & restoring stock Digital O4 UI...")
        r = self.dev.shell(f"/system/bin/sh {DEVICE_LAUNCHER} stop 2>&1", timeout=90.0)
        state = self.dev.shell(
            "cd /data/local/tmp/odji || exit 1; "
            "for f in analog-on analog-ack gfsk.saved media_server.saved sys_perf_log.saved avc.request; "
            'do [ ! -e "$f" ] || exit 1; done; '
            "grep -c 0x1c00 /proc/net/unix"
        )
        if not r.returncode and not state.returncode and state.stdout.strip() == "1":
            return True, "Analog stopped and Digital O4 UI restored."
        if state.stdout.strip() == "0":
            self.dev.restore_stock_ui()
        return False, f"Analog recovery could not be verified. {(r.stdout or r.stderr).strip()}"

    def tune(self, band: str, ch: int) -> tuple[bool, str]:
        freq = channel_freq_mhz(band, ch)
        if not self._has_adb():
            return False, "ADB not connected"
        r = self.dev.shell(f"/system/bin/sh {DEVICE_LAUNCHER} tune {band.upper()} {ch} {freq}", timeout=8.0)
        if "TUNED" in r.stdout:
            self.on_log(f"Tuned Analog RX -> {band.upper()}{ch} ({freq} MHz)")
            return True, f"Tuned to {band.upper()}{ch} ({freq} MHz)"
        return False, (r.stdout or r.stderr).strip() or "Tune failed"

    def run_synth_test(self, duration_sec: int = 6) -> tuple[bool, str]:
        adb_ok, adb_msg = self._ensure_adb()
        if not adb_ok:
            return False, adb_msg
        compat = check_device_compatibility(self.dev)
        if not compat.ok:
            return False, compat.reason
        if not self.is_installed():
            ok, msg = self.install_bundle()
            if not ok:
                return False, msg
        self.on_log(f"Running {duration_sec}s 1080p60 synthetic color-bars test on goggles...")
        r = self.dev.shell(f"/system/bin/sh {DEVICE_LAUNCHER} synth {int(duration_sec)}", timeout=float(duration_sec) + 15.0)
        out = (r.stdout + "\n" + r.stderr).strip()
        if "SYNTH_DONE" in out:
            return True, out
        return False, out or "Synthetic test failed"

    def scan_raceband(self) -> tuple[bool, list[dict[str, object]], str]:
        adb_ok, adb_msg = self._ensure_adb()
        if not adb_ok:
            return False, [], adb_msg
        if not self.is_installed():
            ok, msg = self.install_bundle()
            if not ok:
                return False, [], msg
        self.on_log("Scanning 5.8 GHz Raceband R1-R8 on Sparrow2 (ANT2 + ANT3)...")
        r = self.dev.shell(f"/system/bin/sh {DEVICE_LAUNCHER} scan", timeout=60.0)
        rows: list[dict[str, object]] = []
        for line in r.stdout.splitlines():
            m = re.search(r"^(R\d)\s+(\d{4})\s+.*rms2=([\d.]+)\s+pk2=(\d+)\s+rms3=([\d.]+)\s+pk3=(\d+)", line.strip())
            if m:
                rows.append(
                    {
                        "channel": m.group(1),
                        "freq_mhz": int(m.group(2)),
                        "rms2": float(m.group(3)),
                        "pk2": int(m.group(4)),
                        "rms3": float(m.group(5)),
                        "pk3": int(m.group(6)),
                    }
                )
        if rows:
            return True, rows, f"Scanned {len(rows)} channels"
        return False, [], (r.stdout + "\n" + r.stderr).strip() or "No scan rows returned"

    def set_dvr(self, action: str = "toggle", preset: str = "auto") -> tuple[bool, str]:
        """Start, stop, or toggle on-goggles AVC or MJPEG DVR recording during Analog."""
        act = action.strip().lower()
        if act not in ("start", "stop", "toggle"):
            return False, f"Invalid DVR action {action!r} (expected start, stop, or toggle)"
        if preset not in ("auto", "avi", "mp4", "mp4-osd"):
            return False, f"Invalid DVR preset {preset!r}"
        if not self._has_adb():
            return False, "ADB not connected"
        r = self.dev.shell(
            "cd /data/local/tmp/odji || exit 1; "
            "pgrep -x s2_sdr_daemon >/dev/null 2>&1 || { echo NO_DAEMON; exit 0; }; "
            f"if grep -q dvr.request {DEVICE_LAUNCHER}; then "
            f"echo '{act} {preset}' > dvr.request.tmp && mv dvr.request.tmp dvr.request || exit 1; "
            "i=0; while [ -e dvr.request ] && [ $i -lt 20 ]; do sleep 0.1; i=$((i+1)); done; "
            "[ ! -e dvr.request ] || { rm -f dvr.request; exit 1; }; "
            f"else echo 'record-{act}' >> analog.cmd || exit 1; fi; "
            "sleep 0.6; i=0; while [ ! -f avc.request ] && grep -q '^recording=1' avc.status 2>/dev/null "
            "&& [ $i -lt 25 ]; do sleep 0.1; i=$((i+1)); done; "
            "if [ -f avc.status ]; then cat avc.status; else cat analog.status; fi",
            timeout=9.0,
        )
        if r.returncode:
            return False, "DVR control failed or the renderer did not acknowledge the request."
        out = r.stdout or ""
        if "NO_DAEMON" in out:
            return False, "Analog mode is not running. Start Analog first before recording."
        rec = re.search(r"^recording=([01])\b", out, re.M)
        fpath = re.search(r"^dvr_file=(/\S+)", out, re.M)
        frames = re.search(r"^dvr_frames=(\d+)\b", out, re.M)
        is_rec = bool(rec and rec.group(1) == "1")
        clip = fpath.group(1) if fpath else ""
        nfr = frames.group(1) if frames else "0"
        if not rec or (act == "start" and not is_rec) or (act == "stop" and is_rec):
            return False, "DVR state not confirmed. Check available storage and the renderer log."
        if is_rec:
            msg = f"DVR recording active ({clip or 'opening clip...'}, frames={nfr})"
        else:
            msg = f"DVR stopped{f' — saved {clip} ({nfr} frames)' if clip else ''}"
        self.on_log(msg)
        return True, msg

    def list_dvr_clips(self) -> tuple[bool, list[dict[str, object]], str]:
        """List finalized clips by modification time across all supported roots."""
        if not self._has_adb():
            return False, [], "ADB not connected"
        result = self.dev.shell(
            "cd /data/local/tmp/odji || exit 1; "
            "active=$(if [ -f avc.status ]; then cat avc.status; else cat analog.status 2>/dev/null; fi); "
            "busy=$(echo \"$active\" | grep -q '^recording=1' && echo \"$active\" | sed -n 's/^dvr_file=//p'); "
            f"for d in {' '.join(DVR_ROOTS)}; do "
            '[ -d "$d" ] || continue; for f in "$d"/*.[aA][vV][iI] "$d"/*.[mM][pP]4 "$d"/*.[mM][oO][vV]; do '
            '[ -f "$f" ] && [ ! -L "$f" ] && [ "$f" != "$busy" ] || continue; '
            'case "$f" in */100MEDIA/DJI_*) '
            '[ "$(dd if="$f" bs=1 skip=44 count=13 2>/dev/null)" = OpenN3Display ] || continue;; esac; '
            "stat -c '%Y %s %n' \"$f\" 2>/dev/null; done; done",
            timeout=15.0,
        )
        if result.returncode:
            return False, [], "Unable to read DVR directories"
        files: dict[str, tuple[int, int]] = {}
        for line in result.stdout.splitlines():
            match = re.fullmatch(r"(?:(\d+) )?(\d+) (/\S+)", line.strip())
            if match and _clip_path(match[3]) and int(match[2]) > 0:
                files[match[3]] = (int(match[1] or 0), int(match[2]))
        clips = [
            {"path": path, "name": Path(path).name, "size_bytes": files[path][1]}
            for path in sorted(files, key=lambda key: files[key][0], reverse=True)
        ]
        return True, clips, f"Found {len(clips)} DVR clip(s)" if clips else "No DVR clips found on goggles"

    def pull_dvr_clip(
        self, remote_path: str | None = None, local_dir: Path | None = None
    ) -> tuple[bool, Path | None, str]:
        """Pull an AVI, MOV or MP4 DVR clip from the goggles to the local PC."""
        if not self._has_adb():
            return False, None, "ADB not connected"
        target = remote_path
        if not target:
            ok, clips, msg = self.list_dvr_clips()
            if not ok:
                return False, None, msg
            if not clips:
                return False, None, "No DVR clips found on goggles to pull."
            target = str(clips[0]["path"])
        if not _clip_path(target):
            return False, None, f"Invalid DVR clip path: {target!r}"
        dest_dir = local_dir or (Path.home() / "Videos" / "OpenN3Display")
        dest_dir.mkdir(parents=True, exist_ok=True)
        dest_file = dest_dir / Path(target).name
        if dest_file.exists():
            dest_file = dest_dir / f"{dest_file.stem}-{uuid.uuid4().hex[:8]}{dest_file.suffix}"
        r = self.dev.adb("pull", target, str(dest_file), timeout=120.0)
        if r.returncode == 0 and dest_file.is_file():
            sz_mb = dest_file.stat().st_size / (1024 * 1024)
            msg = f"Pulled {dest_file.name} ({sz_mb:.2f} MiB) -> {dest_file}"
            self.on_log(msg)
            return True, dest_file, msg
        return False, None, (r.stderr or r.stdout).strip() or f"Failed to pull {target}"
