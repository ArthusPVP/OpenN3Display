#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# device/analog-sdr/build_userspace.ps1 for Linux: build the ARM64 programs into device/prebuilt/analog and
# renew analog.stamp and SHA256SUMS.txt there. The radio hooks (*.bin) are never touched.
#   tools/build_analog_userspace.sh [name ...]   default: every program
set -euo pipefail
cd "$(dirname "$0")/.."
NDK=${NDK:-$(ls -d "${ANDROID_HOME:-$HOME/Android/Sdk}"/ndk/* | sort -V | tail -1)}
bin=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
[ -x "$bin/clang" ] || { echo "No Android NDK. Set NDK=/path/to/ndk/<version>." >&2; exit 1; }
d=device/analog-sdr c=device/analog-sdr/sdr/cvbs out=device/prebuilt/analog
warn=(-Wall -Wextra -Werror=incompatible-pointer-types)
page=-Wl,-z,max-page-size=4096
mkdir -p build
[ $# -gt 0 ] || set -- s2_sdr_daemon n3_analog_disp mod_n3_menu.so n3_lk_load
for name; do
    case $name in
        s2_sdr_daemon)
            "$bin/clang" --target=aarch64-linux-gnu -mcpu=cortex-a53 -mtune=cortex-a55 -mno-outline-atomics -O3 "${warn[@]}" \
                -fno-stack-protector -ffreestanding -fno-builtin -nostdlib -static -fuse-ld=lld -Wl,--build-id=none \
                -Wl,-z,noseparate-code "$page" -I "$d/sdr" -o "build/$name" \
                "$d/s2_sdr_daemon_n3.c" "$c"/{cvbs,cvbs_sync,cvbs_line,cvbs_field,cvbs_yuv}.c ;;
        n3_analog_disp)
            "$bin/aarch64-linux-android28-clang" -O3 -mcpu=cortex-a55 -mno-outline-atomics "${warn[@]}" "$page" \
                -I device/pc-display/include -Wno-cpp -o "build/$name" "$d/n3_analog_disp.c" -ldl ;;
        mod_n3_menu.so)
            "$bin/aarch64-linux-android28-clang" -shared -fPIC -O2 "${warn[@]}" "$page" -o "build/$name" "$d/mod_n3_menu.c" -ldl ;;
        n3_lk_load)
            "$bin/aarch64-linux-android28-clang" -O2 "${warn[@]}" "$page" -o "build/$name" "$d/n3_lk_load.c" ;;
        *) echo "Unknown program: $name" >&2; exit 1 ;;
    esac
    "$bin/llvm-strip" -o "$out/$name" "build/$name"
    chmod 644 "$out/$name"
done
! grep -l $'\r' "$d"/*.sh || { echo "Expected LF in the scripts above" >&2; exit 1; }
cp "$d"/*.sh "$out/"
cd "$out"
# Must match analog_stamp_text() in src/openn3display/analog.py.
body=$(sha256sum die_probe mod_n3_menu.so n3_analog_disp n3_lk_load s2_sdr_daemon s2_usb3_ctl | awk '{print $2 "=" $1}')
printf 'format=1\nset=%s\n%s\n' "$(printf '%s\n' "$body" | sha256sum | cut -d' ' -f1)" "$body" > analog.stamp
new=$(awk '{print $2}' SHA256SUMS.txt | xargs sha256sum)
if diff <(printf '%s\n' "$new") SHA256SUMS.txt | grep '^>' |
    grep -vE '(\.sh|\.jpg|s2_sdr_daemon|n3_analog_disp|mod_n3_menu\.so|n3_lk_load|analog\.stamp)$'; then
    echo "Unexpected change to the files above" >&2; exit 1
fi
printf '%s\n' "$new" > SHA256SUMS.txt
echo "Built: $*"
