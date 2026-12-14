#!/system/bin/sh
# n3_analog_launcher.sh — Standalone Zero-/vendor-Write Analog FPV Launcher for DJI Goggles N3 (01.00.0900)
#
# Installed to /data/dji/analog/ (survives reboots, zero /vendor writes).
# Uses volatile RAM-only Sparrow2 AP hook + 2-word N3 L1C2 Mute-Lock + direct /dev/dji_display.
#
# Usage:
#   n3_analog_launcher.sh start [BAND] [CH] [FREQ_MHZ] [DURATION_SEC]
#   n3_analog_launcher.sh stop
#   n3_analog_launcher.sh tune <BAND> <CH> <FREQ_MHZ>
#   n3_analog_launcher.sh synth [DURATION_SEC]
#   n3_analog_launcher.sh scan
#   n3_analog_launcher.sh status

ANALOG_HOME="/data/dji/analog"
RUN_DIR="/data/local/tmp/odji"
mkdir -p "$RUN_DIR" 2>/dev/null

# In u:r:su:s0 (PC App / ADB shell), execute from /data/dji/analog (su is denied execute_no_trans on vendor_file).
# In u:r:start_dji_system:s0 / u:r:dji_services:s0 (cold boot), prefer flat /vendor/odji_* (vendor_file).
CUR_CTX="$(cat /proc/self/attr/current 2>/dev/null || true)"
case "$CUR_CTX" in
    *":su:"*)
        DISP_BIN="$ANALOG_HOME/n3_analog_disp"
        DAEMON_BIN="$ANALOG_HOME/s2_sdr_daemon"
        if [ -x "$ANALOG_HOME/s2_usb3_ctl" ]; then
            USB3_CTL="$ANALOG_HOME/s2_usb3_ctl"
        else
            USB3_CTL="/data/local/tmp/s2_usb3_ctl"
        fi
        ;;
    *)
        if [ -x "/vendor/odji_n3_analog_disp" ]; then
            DISP_BIN="/vendor/odji_n3_analog_disp"
        else
            DISP_BIN="$ANALOG_HOME/n3_analog_disp"
        fi
        if [ -x "/vendor/odji_s2_sdr_daemon" ]; then
            DAEMON_BIN="/vendor/odji_s2_sdr_daemon"
        else
            DAEMON_BIN="$ANALOG_HOME/s2_sdr_daemon"
        fi
        if [ -x "/vendor/odji_s2_usb3_ctl" ]; then
            USB3_CTL="/vendor/odji_s2_usb3_ctl"
        elif [ -x "$ANALOG_HOME/s2_usb3_ctl" ]; then
            USB3_CTL="$ANALOG_HOME/s2_usb3_ctl"
        else
            USB3_CTL="/data/local/tmp/s2_usb3_ctl"
        fi
        ;;
esac

# Always keep runtime copies in sync with /data/dji/analog (overwrites stale upgrades)
sync_runtime() {
    if [ -d "$ANALOG_HOME" ]; then
        for f in s2_ap_hook.bin s2_sdr_daemon n3_analog_disp s2_rf_switch.sh; do
            if [ -f "$ANALOG_HOME/$f" ]; then
                if [ ! -f "$RUN_DIR/$f" ] || ! cmp -s "$ANALOG_HOME/$f" "$RUN_DIR/$f" 2>/dev/null; then
                    cp "$ANALOG_HOME/$f" "$RUN_DIR/$f"
                    chmod 755 "$RUN_DIR/$f" 2>/dev/null
                fi
            fi
        done
        for f in die_probe s2_usb3_ctl; do
            if [ -f "$ANALOG_HOME/$f" ]; then
                if [ ! -f "/data/local/tmp/$f" ] || ! cmp -s "$ANALOG_HOME/$f" "/data/local/tmp/$f" 2>/dev/null; then
                    cp "$ANALOG_HOME/$f" "/data/local/tmp/$f"
                    chmod 755 "/data/local/tmp/$f" 2>/dev/null
                fi
            fi
        done
    fi
}

# Verified SIGTERM -> SIGKILL stop so stale processes (both /data/dji/analog/* and /vendor/odji_*)
# can never hold usb0bulk10 or /dev/dji_display
daemon_running() {
    if [ -f "$RUN_DIR/sdr_daemon.pid" ]; then
        dp="$(cat "$RUN_DIR/sdr_daemon.pid" 2>/dev/null)"
        [ -n "$dp" ] && kill -0 "$dp" 2>/dev/null && return 0
    fi
    pgrep -f '[s]2_sdr_daemon' >/dev/null 2>&1
}

# Menu sessions run /vendor/odji_n3_analog_disp, whose 15-character process
# name never matches n3_analog_disp: track the renderer by pid first.
DISP_PID="$RUN_DIR/disp.pid"
disp_running() {
    if [ -f "$DISP_PID" ]; then
        rp="$(cat "$DISP_PID" 2>/dev/null)"
        [ -n "$rp" ] && kill -0 "$rp" 2>/dev/null && return 0
    fi
    pgrep -x n3_analog_disp >/dev/null 2>&1
}

disp_kill() {
    if [ -f "$DISP_PID" ]; then
        rp="$(cat "$DISP_PID" 2>/dev/null)"
        [ -n "$rp" ] && kill "$@" "$rp" 2>/dev/null
    fi
    pkill "$@" -x n3_analog_disp 2>/dev/null
}

# Lock CPU DVFS floor high during live Analog decode to prevent 15-20ms frequency-dip stutters;
# always restored cleanly in stop_daemons() on exit.
CPUFREQ_DIR="/sys/devices/system/cpu/cpu0/cpufreq"
boost_cpu_dvfs() {
    [ -d "$CPUFREQ_DIR" ] || return 0
    if [ ! -f "$RUN_DIR/cpu_dvfs.saved" ]; then
        ogov="$(cat "$CPUFREQ_DIR/scaling_governor" 2>/dev/null || true)"
        omin="$(cat "$CPUFREQ_DIR/scaling_min_freq" 2>/dev/null || true)"
        printf '%s %s\n' "$ogov" "$omin" > "$RUN_DIR/cpu_dvfs.saved" 2>/dev/null || true
    fi
    omax="$(cat "$CPUFREQ_DIR/scaling_max_freq" 2>/dev/null || true)"
    if [ -n "$omax" ] && [ -w "$CPUFREQ_DIR/scaling_min_freq" ]; then
        (echo "$omax" > "$CPUFREQ_DIR/scaling_min_freq") 2>/dev/null || true
    fi
    if [ -w "$CPUFREQ_DIR/scaling_governor" ]; then
        (echo "performance" > "$CPUFREQ_DIR/scaling_governor") 2>/dev/null || true
    fi
}

restore_cpu_dvfs() {
    [ -d "$CPUFREQ_DIR" ] || return 0
    if [ -f "$RUN_DIR/cpu_dvfs.saved" ]; then
        read ogov omin < "$RUN_DIR/cpu_dvfs.saved" 2>/dev/null || true
        if [ -n "$ogov" ] && [ -w "$CPUFREQ_DIR/scaling_governor" ]; then
            (echo "$ogov" > "$CPUFREQ_DIR/scaling_governor") 2>/dev/null || true
        fi
        if [ -n "$omin" ] && [ -w "$CPUFREQ_DIR/scaling_min_freq" ]; then
            (echo "$omin" > "$CPUFREQ_DIR/scaling_min_freq") 2>/dev/null || true
        fi
        rm -f "$RUN_DIR/cpu_dvfs.saved"
    fi
}

# Pause background telemetry and media services that steal CPU cores while Analog
# is active. Bind markers to boot_id so a crash+reboot never alters stock state.
PERF_MARK="$RUN_DIR/sys_perf_log.saved"
MEDIA_MARK="$RUN_DIR/media_server.saved"
bg_services_restore() {
    boot="$(cat /proc/sys/kernel/random/boot_id 2>/dev/null)"
    if [ -s "$MEDIA_MARK" ]; then
        saved_m="$(cat "$MEDIA_MARK" 2>/dev/null)"
        if [ -n "$boot" ] && [ "${saved_m%:*}" = "$boot" ]; then
            if setprop dji.media_server 1 2>/dev/null; then
                tries=0
                while [ "$tries" -lt 50 ]; do
                    if [ "$(getprop init.svc.dji_media_server)" = running ]; then
                        [ "$(cat "$MEDIA_MARK" 2>/dev/null)" != "$saved_m" ] || rm -f "$MEDIA_MARK"
                        break
                    fi
                    sleep 0.1
                    tries=$((tries + 1))
                done
            fi
        elif [ -n "$boot" ]; then
            rm -f "$MEDIA_MARK"
        fi
    fi
    if [ -s "$PERF_MARK" ]; then
        saved_p="$(cat "$PERF_MARK" 2>/dev/null)"
        if [ -n "$boot" ] && [ "${saved_p%:*}" = "$boot" ]; then
            if setprop ctl.start sys_perf_log 2>/dev/null; then
                tries=0
                while [ "$tries" -lt 50 ]; do
                    if [ "$(getprop init.svc.sys_perf_log)" = running ]; then
                        [ "$(cat "$PERF_MARK" 2>/dev/null)" != "$saved_p" ] || rm -f "$PERF_MARK"
                        break
                    fi
                    sleep 0.1
                    tries=$((tries + 1))
                done
            fi
        elif [ -n "$boot" ]; then
            rm -f "$PERF_MARK"
        fi
    fi
    return 0
}

bg_services_pause() {
    [ "$(getprop ro.product.device)" = e3t_zv300 ] || return 0
    [ "$(getprop dji.prop.external_version)" = 01.00.09.00 ] || return 0
    boot="$(cat /proc/sys/kernel/random/boot_id 2>/dev/null)"
    [ -n "$boot" ] || return 0
    if [ "${N3_KEEP_PERF:-0}" != 1 ] && [ ! -f "$PERF_MARK" ] && [ "$(getprop init.svc.sys_perf_log)" = running ]; then
        if echo "$boot:$$" > "$PERF_MARK" 2>/dev/null && setprop ctl.stop sys_perf_log 2>/dev/null; then
            tries=0
            stopped_p=0
            while [ "$tries" -lt 10 ]; do
                if [ "$(getprop init.svc.sys_perf_log)" = stopped ]; then
                    echo "Analog RX: paused sys_perf_log"
                    stopped_p=1
                    break
                fi
                sleep 0.1
                tries=$((tries + 1))
            done
            [ "$stopped_p" -eq 1 ] || rm -f "$PERF_MARK"
        else
            rm -f "$PERF_MARK"
        fi
    fi
    if [ "${N3_KEEP_MEDIA:-0}" != 1 ] && [ ! -f "$MEDIA_MARK" ] && [ "$(getprop init.svc.dji_media_server)" = running ] && [ "$(getprop dji.media_server)" = 1 ]; then
        if echo "$boot:$$" > "$MEDIA_MARK" 2>/dev/null && setprop dji.media_server 0 2>/dev/null; then
            tries=0
            stopped_m=0
            while [ "$tries" -lt 15 ]; do
                if [ "$(getprop init.svc.dji_media_server)" = stopped ]; then
                    echo "Analog RX: paused dji_media_server"
                    stopped_m=1
                    break
                fi
                sleep 0.1
                tries=$((tries + 1))
            done
            if [ "$stopped_m" -eq 0 ]; then
                setprop dji.media_server 1 2>/dev/null || true
                rm -f "$MEDIA_MARK"
            fi
        else
            rm -f "$MEDIA_MARK"
        fi
    fi
}

# Only sessions that actually paused the running remote agent own its
# restoration. Bind the marker to this boot so a reboot cannot revive a
# service that stock firmware intentionally left off.
GFSK_MARK="$RUN_DIR/gfsk.saved"
gfsk_restore() {
    [ -s "$GFSK_MARK" ] || return 0
    saved="$(cat "$GFSK_MARK" 2>/dev/null)"
    boot="$(cat /proc/sys/kernel/random/boot_id 2>/dev/null)"
    [ -n "$boot" ] || return 1
    if [ "${saved%:*}" != "$boot" ]; then
        rm -f "$GFSK_MARK"
        return 0
    fi
    setprop dji.gfsk_agent_service 1 || return 1
    tries=0
    while [ "$tries" -lt 50 ]; do
        if [ "$(getprop init.svc.dji_gfsk_agent)" = running ]; then
            [ "$(cat "$GFSK_MARK" 2>/dev/null)" != "$saved" ] || rm -f "$GFSK_MARK"
            return 0
        fi
        sleep 0.1
        tries=$((tries + 1))
    done
    echo "GFSK restore pending" >&2
    return 1
}

gfsk_pause() {
    [ "${N3_KEEP_GFSK:-0}" != 1 ] || return 0
    [ "$(getprop ro.product.device)" = e3t_zv300 ] || return 0
    [ "$(getprop dji.prop.external_version)" = 01.00.09.00 ] || return 0
    [ "$(getprop init.svc.dji_gfsk_agent)" = running ] || return 0
    [ "$(getprop dji.gfsk_agent_service)" = 1 ] || return 0
    # /proc/uptime is denied on N3. Require a whole elapsed minute
    # from toybox uptime, skipping unknown or seconds-only formats.
    uptime -p 2>/dev/null | grep -Eq '(^|[ ,])[1-9][0-9]* (week|day|hour|minute)s?(,|$)' || return 0
    boot="$(cat /proc/sys/kernel/random/boot_id 2>/dev/null)"
    [ -n "$boot" ] || return 0
    [ ! -f "$GFSK_MARK" ] || return 0
    echo "$boot:$$" > "$GFSK_MARK" || return 0
    if setprop dji.gfsk_agent_service 0; then
        tries=0
        while [ "$tries" -lt 10 ]; do
            if [ "$(getprop init.svc.dji_gfsk_agent)" = stopped ]; then
                echo "Analog RX: paused GFSK agent"
                return 0
            fi
            sleep 0.1
            tries=$((tries + 1))
        done
    fi
    gfsk_restore
}

stop_daemons() {
    rm -f "$RUN_DIR/avc.request" "$RUN_DIR/dvr.request"
    j=0
    while pgrep -x n3_avc >/dev/null 2>&1 && [ "$j" -lt 30 ]; do
        sleep 0.1
        j=$((j+1))
    done
    restore_cpu_dvfs
    : > "$RUN_DIR/disp_stop" 2>/dev/null || true
    disp_kill
    if [ -f "$RUN_DIR/analog.cmd" ] && daemon_running; then
        printf 'record-stop\nset-mode digital\n' >> "$RUN_DIR/analog.cmd" 2>/dev/null
        j=0
        while [ "$j" -lt 15 ]; do
            grep -q '^recording=1' "$RUN_DIR/analog.status" 2>/dev/null || break
            sleep 0.1
            j=$((j + 1))
        done
        sleep 0.3
    fi
    if [ -f "$RUN_DIR/sdr_daemon.pid" ]; then
        dp="$(cat "$RUN_DIR/sdr_daemon.pid" 2>/dev/null)"
        [ -n "$dp" ] && kill "$dp" 2>/dev/null
    fi
    pkill -f '[s]2_sdr_daemon' 2>/dev/null
    i=0
    while [ "$i" -lt 10 ]; do
        if ! disp_running && ! daemon_running; then
            rm -f "$RUN_DIR/sdr_daemon.pid" "$RUN_DIR/disp_stop" "$DISP_PID"
            return 0
        fi
        sleep 0.2
        i=$((i + 1))
    done
    if [ -f "$RUN_DIR/sdr_daemon.pid" ]; then
        dp="$(cat "$RUN_DIR/sdr_daemon.pid" 2>/dev/null)"
        [ -n "$dp" ] && kill -9 "$dp" 2>/dev/null
    fi
    disp_kill -9
    pkill -9 -f '[s]2_sdr_daemon' 2>/dev/null
    rm -f "$RUN_DIR/sdr_daemon.pid" "$RUN_DIR/disp_stop" "$DISP_PID"
    sleep 0.2
}

LEASE="$RUN_DIR/analog-on"
ACK="$RUN_DIR/analog-ack"

# Guarded mode keeps dji_glasses running for the 5D keys. Opt out without a
# /vendor write with N3_NO_GUARD=1 or /data/local/tmp/odji/no_guard.
guard_eligible() {
    [ "${N3_NO_GUARD:-0}" != 1 ] || return 1
    [ ! -e "$RUN_DIR/no_guard" ] || return 1
    [ -f /vendor/mod_n3_menu.so ] && [ ! -f "$RUN_DIR/no_menu" ] || return 1
    [ "$(getprop ro.product.device)" = e3t_zv300 ] || return 1
    [ "$(getprop dji.prop.external_version)" = 01.00.09.00 ] || return 1
}

# $1: acknowledgement wait in 0.1 s ticks. A freshly started dji_glasses
# needs several seconds before GRAP0 and both input hooks have been seen.
guard_enter() {
    unset N3_GUARDED
    guard_eligible || return 1
    [ "$(grep -c 0x1c00 /proc/net/unix)" = 1 ] || return 1
    boot="$(cat /proc/sys/kernel/random/boot_id)" || return 1
    [ -n "$boot" ] || return 1
    rm -f "$ACK"
    echo "$boot:$$" > "$LEASE.tmp" && mv "$LEASE.tmp" "$LEASE" || return 1
    tries=0
    while [ "$tries" -lt "${1:-12}" ]; do
        if cmp -s "$LEASE" "$ACK"; then
            export N3_GUARDED=1
            echo "Analog: GRAP0 and input guard acknowledged"
            return 0
        fi
        sleep 0.1
        tries=$((tries+1))
    done
    rm -f "$LEASE"
    return 1
}

guard_leave() {
    unset N3_GUARDED
    [ -f "$LEASE" ] || [ -f "$ACK" ] || return 0
    rm -f "$LEASE"
    tries=0
    while [ -e "$ACK" ] && [ "$tries" -lt 15 ]; do
        sleep 0.1
        tries=$((tries+1))
    done
    if [ -e "$ACK" ]; then
        echo "ERROR: guard did not release, requesting UI restart" >&2
        wait_glasses_stopped || return 1
        rm -f "$ACK"
    fi
}

prepare_live() {
    stop_daemons
    guard_leave || return 1
    gfsk_restore
    bg_services_restore
    rm -f "$RUN_DIR/dvr.request" "$RUN_DIR/avc.status" "$RUN_DIR/avc.request" "$RUN_DIR/disp_stop"
    gfsk_pause
    GUARD_WANTED=0
    if [ "$(getprop init.svc.dji_gfsk_agent)" = stopped ] &&
       [ "$(getprop dji.gfsk_agent_service)" = 0 ] && guard_eligible; then
        GUARD_WANTED=1
    fi
    # Sparrow2 is reset only while dji_glasses is stopped (AGENT_KT rule 6).
    # The UI stays down until the stream is healthy: see guarded_attach.
    wait_glasses_stopped || return 1
    ensure_sparrow2_hook || return 1
    boost_cpu_dvfs
    bg_services_pause
}

# Wait for $1 one-second samples in a row in which the daemon's field counter
# advanced, giving up after $2 seconds (0: for as long as the session lives).
# Sparrow2's start-of-stream site=5 and the daemon's reset-and-retry both fall
# inside this wait; on 2026-12-13 a menu session needed five resets (~3 min).
stream_healthy() {
    need="${1:-4}"
    limit="${2:-45}"
    i=0
    good=0
    last=-1
    while [ "$limit" -eq 0 ] || [ "$i" -lt "$limit" ]; do
        daemon_running || return 1
        [ ! -e "$RUN_DIR/disp_stop" ] || return 1
        [ "$i" -lt 3 ] || disp_running || return 1
        f="$(sed -n 's/^frames=//p' "$RUN_DIR/analog.status" 2>/dev/null)" || f=-1
        case "$f" in ''|*[!0-9]*) f=-1 ;; esac
        if [ "$f" -gt "$last" ] && [ "$last" -ge 0 ] && [ ! -d "$RUN_DIR/rf-switch.lock" ]; then
            good=$((good + 1))
            [ "$good" -lt "$need" ] || return 0
        else
            good=0
        fi
        last="$f"
        sleep 1
        i=$((i + 1))
    done
    return 1
}

# Guarded mode: bring dji_glasses back with the input guard only once the
# Analog stream is healthy. A Sparrow2 reset is refused while the UI is bound,
# so the startup reset-and-retry must have finished before this point.
# A live dji_glasses does not disturb an established stream (2026-12-13).
# The session starts exactly like a legacy one (renderer up, UI stopped) and
# any failure leaves it that way. n3_analog_disp turns guarded on its own once
# the lease and the menu guard's acknowledgement match.
session_live() {
    daemon_running && disp_running && [ ! -e "$RUN_DIR/disp_stop" ]
}

# Called with the recovery lock held, once the stream is healthy. If the
# session ended meanwhile, recovery owns the UI: leave it alone.
guarded_attach() {
    [ "${GUARD_WANTED:-0}" = 1 ] || return 0
    session_live || return 0
    if glasses_up_menu && guard_enter 100 && cmp -s "$LEASE" "$ACK" && session_live; then
        echo "Analog: guarded UI attached"
        return 0
    fi
    session_live || return 0
    echo "Analog: guarded attach failed; UI stays stopped"
    guard_leave
    wait_glasses_stopped
}

# Run beside the renderer. The wait for a healthy stream has no time limit
# and holds no lock, so a stop (PC, menu or renderer exit) is never delayed;
# only the UI start and guard entry run under the recovery lock.
attach_guard_async() {
    [ "${GUARD_WANTED:-0}" = 1 ] || return 0
    (
        echo "Analog: waiting for a healthy stream before attaching the UI"
        stream_healthy 4 0 || { echo "Analog: session ended before the stream was healthy"; exit 0; }
        flock -x 9 || exit 1
        guarded_attach
        flock -u 9
    ) 9< "$RUN_DIR" </dev/null >"$RUN_DIR/guard_attach.log" 2>&1 &
}

wait_glasses_stopped() {
    setprop dji.glasses_service 0
    # If custom LD_PRELOAD dji_glasses is running (via helper or cold-boot supervisor), signal stop!
    if [ -f "$RUN_DIR/menu_helper.pid" ] || { [ "$cmd" != start-menu ] && [ "$cmd" != synth-menu ] && [ -f "$RUN_DIR/menu_supervisor.pid" ]; }; then
        echo 1 > "$RUN_DIR/glasses_stop"
    fi
    pkill -x dji_glasses 2>/dev/null || true
    i=0
    while [ "$i" -lt 30 ]; do
        st="$(getprop init.svc.dji_glasses 2>/dev/null)"
        mb="$(grep -c 0x1c00 /proc/net/unix 2>/dev/null)"
        if [ "$st" = "stopped" ] && [ "$mb" = "0" ]; then
            return 0
        fi
        sleep 0.2
        i=$((i + 1))
    done
    return 1
}

hook_live() {
    timeout 3 "$USB3_CTL" ping >/dev/null 2>&1
}

# Start dji_glasses with the menu library at most once, under the same
# O_EXCL lock as n3_menu_supervisor.sh, and wait for its 0x1c00 socket.
LAUNCH_LOCK="$RUN_DIR/glasses_launch.lock"
glasses_up_menu() {
    [ "$(grep -c 0x1c00 /proc/net/unix)" = 1 ] && return 0
    [ -f /vendor/mod_n3_menu.so ] && [ ! -f "$RUN_DIR/no_menu" ] || return 1
    case "$CUR_CTX" in
        *start_dji_system*|*dji_services*)
            boot="$(cat /proc/sys/kernel/random/boot_id 2>/dev/null)"
            now="$(date +%s 2>/dev/null || echo 0)"
            if (set -C; echo "$boot $now" > "$LAUNCH_LOCK") 2>/dev/null; then
                if [ "$(grep -c 0x1c00 /proc/net/unix)" = 0 ]; then
                    setprop dji.glasses_service 0
                    LD_PRELOAD=/vendor/mod_n3_menu.so /system/bin/dji_glasses -g -f \
                        >/data/dji/glasses_menu.log 2>&1 </dev/null &
                fi
                launched=1
            else
                launched=0
            fi
            ;;
        *)
            # A supervisor running start-menu/synth-menu is blocked on us.
            if [ -f "$RUN_DIR/menu_helper.pid" ] ||
               { [ "$cmd" != start-menu ] && [ "$cmd" != synth-menu ] && [ -f "$RUN_DIR/menu_supervisor.pid" ]; }; then
                echo 1 > "$RUN_DIR/glasses_start"
            else
                return 1
            fi
            launched=0
            ;;
    esac
    i=0
    while [ "$i" -lt 60 ]; do
        if [ "$(grep -c 0x1c00 /proc/net/unix)" = 1 ]; then
            [ "$launched" -eq 0 ] || rm -f "$LAUNCH_LOCK"
            return 0
        fi
        sleep 0.2
        i=$((i + 1))
    done
    [ "$launched" -eq 0 ] || rm -f "$LAUNCH_LOCK"
    rm -f "$RUN_DIR/glasses_start"
    return 1
}

wait_rf_switch_lock() {
    # Wait up to 30s if another s2_rf_switch.sh (e.g. an in-flight setup/revert) holds the lock
    w=0
    while [ -d "$RUN_DIR/rf-switch.lock" ] && [ "$w" -lt 60 ]; do
        lpid="$(cat "$RUN_DIR/rf-switch.lock/pid" 2>/dev/null || true)"
        if [ -z "$lpid" ] || ! kill -0 "$lpid" 2>/dev/null; then
            rm -rf "$RUN_DIR/rf-switch.lock" 2>/dev/null
            break
        fi
        sleep 0.5
        w=$((w + 1))
    done
}

ensure_sparrow2_hook() {
    if hook_live; then
        return 0
    fi
    wait_rf_switch_lock
    /system/bin/sh "$ANALOG_HOME/s2_rf_switch.sh" setup
}

restore_glasses_ui() {
    guard_leave || return 1
    [ "$(grep -c 0x1c00 /proc/net/unix)" != 1 ] || return 0
    glasses_up_menu && return 0
    # No menu helper answered: fall back to the stock UI.
    setprop dji.glasses_service 1
}

do_recover() {
    # Canonical single-owner recovery state machine:
    #   TEARDOWN_DAEMONS (DVFS + display + SDR daemon) -> RESTORE_SPARROW2 -> VERIFY_UI (0x1c00)
    no_ui=0
    force_revert=0
    for arg in "$@"; do
        case "$arg" in
            --no-ui) no_ui=1 ;;
            --revert) force_revert=1 ;;
        esac
    done
    # The detached display watcher and a PC Stop can arrive together.
    # Only one of them may reset RF or restart the UI.
    flock -x 9 || return 1
    rc=0
    if daemon_running || [ -f "$GFSK_MARK" ] || [ -d "$RUN_DIR/rf-switch.lock" ]; then
        force_revert=1
    fi
    stop_daemons
    # sys_perf_log and the media server never touch Sparrow2: restore them
    # before anything that can fail or take long, so no exit path leaves
    # them paused.
    bg_services_restore
    wait_rf_switch_lock
    # A successful 'restore' command can leave the RAM image responding to ping.
    if [ "$force_revert" -eq 1 ] || hook_live; then
        # Never reset Sparrow2 under a live dji_glasses (AGENT_KT rule 6).
        guard_leave || rc=1
        if wait_glasses_stopped; then
            /system/bin/sh "$ANALOG_HOME/s2_rf_switch.sh" revert || rc=1
            if hook_live; then
                echo "ERROR: Analog receiver still active after revert" >&2
                rc=1
            fi
            [ "$(getprop init.svc.dji_sdrs_agent)" = running ] || rc=1
        else
            echo "ERROR: dji_glasses did not stop; Sparrow2 left as is. Reboot restores stock RF." >&2
            rc=1
        fi
    fi
    gfsk_restore || rc=1
    bg_services_restore
    [ ! -e "$MEDIA_MARK" ] && [ ! -e "$PERF_MARK" ] && [ ! -e "$GFSK_MARK" ] || rc=1
    if [ "$no_ui" -eq 1 ]; then
        guard_leave || rc=1
    else
        restore_glasses_ui || rc=1
        i=0
        while [ "$i" -lt 25 ]; do
            [ "$(grep -c 0x1c00 /proc/net/unix 2>/dev/null)" != "0" ] && break
            sleep 0.2
            i=$((i + 1))
        done
        [ "$(grep -c 0x1c00 /proc/net/unix)" = 1 ] || rc=1
    fi
    flock -u 9
    return "$rc"
} 9< "$RUN_DIR"

do_stop() {
    do_recover "$@" || { echo "ERROR: Analog recovery incomplete"; return 1; }
    echo "ANALOG_STOPPED"
}

cmd="$1"
shift 2>/dev/null || true
case "$cmd" in
    start|start-menu|synth|synth-menu|scan)
        if disp_running || daemon_running || pgrep -x n3_avc >/dev/null 2>&1; then
            echo "ERROR: Analog session already active"
            exit 1
        fi
        if [ -e "$GFSK_MARK" ] || [ -e "$PERF_MARK" ] || [ -e "$MEDIA_MARK" ] || [ -e "$LEASE" ] || [ -e "$ACK" ]; then
            do_recover || exit 1
        fi
        ;;
esac

case "$cmd" in
    start)
        BAND="${1:-R}"
        CH="${2:-5}"
        FREQ="${3:-5806}"
        DUR="${4:-0}"
        sync_runtime
        trap 'trap "" INT TERM HUP; do_stop --revert; exit 130' INT TERM HUP
        if ! prepare_live; then
            echo "ERROR: Analog preparation failed"
            do_stop --revert
            exit 1
        fi
        rm -f "$RUN_DIR/sdr-shm.bin" "$RUN_DIR/analog.cmd" "$RUN_DIR/analog.status" "$RUN_DIR/disp_stop"
        nohup "$DAEMON_BIN" </dev/null >"$RUN_DIR/sdr_daemon.log" 2>&1 &
        echo "$!" > "$RUN_DIR/sdr_daemon.pid"
        sleep 0.8
        echo "set-mode analog band $BAND ch $CH freq $FREQ" >> "$RUN_DIR/analog.cmd"
        if [ "$DUR" -gt 0 ] 2>/dev/null; then
            trap 'trap "" INT TERM HUP; do_stop; exit 130' INT TERM HUP
            attach_guard_async
            "$DISP_BIN" --shm "$RUN_DIR/sdr-shm.bin" --band "$BAND" --ch "$CH" --duration "$DUR" >"$RUN_DIR/analog_disp.log" 2>&1 &
            echo "$!" > "$DISP_PID"
            wait "$!"
            trap - INT TERM HUP
            do_stop
        else
            # Supervised background session with all stdio detached so `adb shell` returns immediately!
            nohup /system/bin/sh -c '"$1" --shm "$2" --band "$3" --ch "$4" >"$5" 2>&1 & echo "$!" > "$7"; wait "$!"; /system/bin/sh "$6" stop >/dev/null 2>&1' _ \
                "$DISP_BIN" "$RUN_DIR/sdr-shm.bin" "$BAND" "$CH" "$RUN_DIR/analog_disp.log" "$ANALOG_HOME/n3_analog_launcher.sh" "$DISP_PID" \
                </dev/null >/dev/null 2>&1 &
            attach_guard_async
            # Verify both display process and SHM came online before reporting success.
            # Allow up to 45s while s2_sdr_daemon or rf-switch recovery is still active.
            ok=0
            i=0
            while [ "$i" -lt 225 ]; do
                if disp_running && [ -s "$RUN_DIR/sdr-shm.bin" ]; then
                    ok=1
                    break
                fi
                if ! disp_running && [ "$i" -gt 4 ]; then
                    break
                fi
                if [ "$i" -ge 25 ] && ! daemon_running && [ ! -d "$RUN_DIR/rf-switch.lock" ]; then
                    break
                fi
                sleep 0.2
                i=$((i + 1))
            done
            if [ "$ok" -eq 1 ]; then
                # The detached renderer supervisor invokes stop even after
                # a crash. Cover a renderer that exited during startup checks.
                if ! disp_running; then
                    trap - INT TERM HUP
                    do_recover
                    echo "ERROR: Analog renderer exited during startup"
                    exit 1
                fi
                trap - INT TERM HUP
                echo "ANALOG_STARTED band=$BAND ch=$CH freq=$FREQ"
            else
                echo "ERROR: Analog renderer failed to start:"
                tail -n 10 "$RUN_DIR/analog_disp.log" 2>/dev/null
                tail -n 10 "$RUN_DIR/sdr_daemon.log" 2>/dev/null
                trap - INT TERM HUP
                # The detached watcher may have finished recovery already.
                # Recheck the daemon, markers and ping under the same lock.
                do_stop >/dev/null 2>&1
                exit 1
            fi
        fi
        ;;
    start-menu)
        # Foreground mode called by n3_menu_supervisor.sh: stops daemons + restores Sparrow2 on exit,
        # but leaves dji_glasses restoration to the supervisor (eliminates double-restart race).
        BAND="${1:-R}"
        CH="${2:-5}"
        FREQ="${3:-5806}"
        sync_runtime
        trap 'trap "" INT TERM HUP; do_recover --no-ui; exit 130' INT TERM HUP
        if ! prepare_live; then
            echo "ERROR: Analog preparation failed"
            do_recover --no-ui
            exit 1
        fi
        rm -f "$RUN_DIR/sdr-shm.bin" "$RUN_DIR/analog.cmd" "$RUN_DIR/analog.status" "$RUN_DIR/disp_stop"
        "$DAEMON_BIN" >"$RUN_DIR/sdr_daemon.log" 2>&1 &
        echo "$!" > "$RUN_DIR/sdr_daemon.pid"
        sleep 0.8
        echo "set-mode analog band $BAND ch $CH freq $FREQ" >> "$RUN_DIR/analog.cmd"
        attach_guard_async
        "$DISP_BIN" --shm "$RUN_DIR/sdr-shm.bin" --band "$BAND" --ch "$CH" >"$RUN_DIR/analog_disp.log" 2>&1 &
        echo "$!" > "$DISP_PID"
        wait "$!"
        trap - INT TERM HUP
        do_recover --no-ui || exit 1
        echo "ANALOG_MENU_SESSION_ENDED"
        ;;
    stop)
        do_stop
        ;;
    recover)
        do_recover "$@" || exit 1
        echo "ANALOG_RECOVERED"
        ;;
    cleanup-stale)
        # Markers carry "<boot_id>:<pid>"; these restores only drop markers of
        # other boots, because a reboot already restarted those services.
        boot="$(cat /proc/sys/kernel/random/boot_id 2>/dev/null)"
        [ -n "$boot" ] || exit 1
        for m in "$GFSK_MARK" "$PERF_MARK" "$MEDIA_MARK" "$LEASE" "$ACK"; do
            [ -e "$m" ] || continue
            owner="$(cat "$m" 2>/dev/null)"
            [ "${owner%%:*}" = "$boot" ] || { rm -f "$m"; echo "Removed stale ${m##*/}"; }
        done
        for lock in "$LAUNCH_LOCK" "$RUN_DIR/menu_helper.lock"; do
            [ -e "$lock" ] || continue
            read lb _rest < "$lock" 2>/dev/null
            [ "$lb" = "$boot" ] || { rm -f "$lock"; echo "Removed stale ${lock##*/}"; }
        done
        echo "STALE_CLEANUP_DONE"
        ;;
    tune)
        BAND="${1:-R}"
        CH="${2:-5}"
        FREQ="${3:-5806}"
        if ! daemon_running; then
            echo "ERROR: Analog mode is not running. Click Start 5.8 GHz Analog first."
            exit 1
        fi
        echo "set-mode analog band $BAND ch $CH freq $FREQ" >> "$RUN_DIR/analog.cmd"
        echo "TUNED band=$BAND ch=$CH freq=$FREQ"
        ;;
    synth)
        DUR="${1:-6}"
        sync_runtime
        stop_daemons
        trap 'trap "" EXIT INT TERM; restore_glasses_ui' EXIT INT TERM
        guard_enter || wait_glasses_stopped || { echo "ERROR: dji_glasses did not stop in time"; exit 1; }
        "$DISP_BIN" --synth-test --duration "$DUR" 2>&1
        echo "SYNTH_DONE"
        ;;
    synth-menu)
        # Foreground synthetic color bars called by n3_menu_supervisor.sh (supervisor owns UI restore)
        DUR="${1:-6}"
        sync_runtime
        stop_daemons
        guard_enter || wait_glasses_stopped || { echo "ERROR: dji_glasses did not stop in time"; exit 1; }
        "$DISP_BIN" --synth-test --duration "$DUR" 2>&1
        guard_leave
        echo "SYNTH_MENU_DONE"
        ;;
    scan)
        sync_runtime
        stop_daemons
        trap 'trap "" INT TERM HUP; do_recover --revert; exit 130' INT TERM HUP
        gfsk_pause
        if ! hook_live; then
            wait_glasses_stopped || { echo "ERROR: dji_glasses did not stop in time"; do_recover --revert; exit 1; }
        fi
        ensure_sparrow2_hook || { echo "ERROR: Sparrow2 volatile bring-up failed"; do_recover --revert; exit 1; }
        /data/local/tmp/s2_usb3_ctl bw 4 >/dev/null 2>&1
        for pair in "R1:5658:0x09a8" "R2:5695:0x09cd" "R3:5732:0x09f2" "R4:5769:0x0a17" "R5:5806:0x0a3c" "R6:5843:0x0a61" "R7:5880:0x0a86" "R8:5917:0x0aab"; do
            ch="${pair%%:*}"
            rest="${pair#*:}"
            mhz="${rest%%:*}"
            nf="${rest#*:}"
            line="$(/data/local/tmp/s2_usb3_ctl scan "$nf" 2>&1 | head -n 1)"
            echo "$ch $mhz $line"
        done
        trap - INT TERM HUP
        do_recover --revert || exit 1
        ;;
    status)
        sp_ok="NO"
        /data/local/tmp/s2_usb3_ctl ping >/dev/null 2>&1 && sp_ok="YES"
        disp_ok="NO"
        disp_running && disp_ok="YES"
        echo "sparrow2_hook=$sp_ok"
        echo "analog_disp=$disp_ok"
        [ ! -f "$RUN_DIR/avc.status" ] || cat "$RUN_DIR/avc.status"
        [ -f "$RUN_DIR/analog.status" ] && cat "$RUN_DIR/analog.status"
        ;;
    *)
        echo "Usage: $0 <start|stop|tune|synth|scan|status>"
        exit 1
        ;;
esac
