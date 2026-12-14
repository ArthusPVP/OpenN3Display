# Third-Party Notices & Binary-to-Source Correspondence

OpenN3Display's original source code (Python host GUI/CLI in `src/openn3display/`, native DXGI→NVENC sender in `host/dxgi-nvenc-sender/`, `VIDEO0` zero-copy receiver in `device/video0-rx/`, `n3_analog_disp.c`, `mod_n3_menu.c`, `n3_lk_probe.py`, and shell launchers) is licensed under the **MIT License** (see `LICENSE`).

**Important Licensing Distinction:** While the OpenN3Display application source is MIT-licensed, the **repository's prebuilt Analog SDR binaries** (`device/prebuilt/analog/s2_*`) and the **Portable Windows ZIP (`OpenN3Display-Portable-Windows-x64.zip`)** include **GPL-3.0**, **LGPL-2.1+**, and **Apache-2.0** components invoked as separate executables/firmware hooks. Those components are **not** relicensed under MIT and remain governed by their respective upstream licenses.

## Binary-to-Source Correspondence

| Shipped Binary / Artifact | License | Source Location / Upstream |
|---|---|---|
| **`OpenN3Display.exe`** | MIT (app) + PSF / PyInstaller GPL-2.0-with-bootloader-exception | `src/openn3display/` |
| **`bin/n3_dxgi_nvenc.exe`** | MIT | `host/dxgi-nvenc-sender/n3_dxgi_nvenc.cpp` (`nvEncodeAPI.h`: MIT) |
| **`device/prebuilt/n3_video0_rx`** | MIT | `device/video0-rx/n3_video0_rx.c` |
| **`device/prebuilt/mod_pc_display_exp.so`** | MIT | `device/pc-display/` (OpenDJI MIT + Khronos OMX headers) |
| **`device/prebuilt/analog/n3_analog_disp`** | MIT | `device/analog-sdr/n3_analog_disp.c`, `n3_dvr.h`, `n3_avc.h`, `n3_mp4.h`, `n3_play.h`, `n3_mjdec.h`, `n3_scale_yuv.h` |
| **`device/prebuilt/analog/mod_n3_menu.so`** | MIT | `device/analog-sdr/mod_n3_menu.c`, `n3_guard.h` |
| **`device/prebuilt/analog/die_probe`, `s2_usb3_ctl`** | MIT | https://github.com/open-dji/OpenDJI (`sdr/`) |
| **`device/prebuilt/analog/s2_sdr_daemon`, `s2_ap_hook.bin`, `s2_cp_hook_n3.bin`** | **GPL-3.0** | `device/analog-sdr/` (`s2_sdr_daemon_n3.c`, `s2_ap_hook.c`, `s2_cp_hook_n3.c`, derived from `AnalG3N` GPL-3.0 + `OpenDJI` MIT) |
| **`bin/ffmpeg.exe`** (Portable ZIP only, unmodified subprocess) | LGPL-2.1+ / GPL-3.0 (Gyan.dev full build) | https://ffmpeg.org · https://www.gyan.dev/ffmpeg/builds/ |
| **`bin/adb.exe`, `AdbWinApi.dll`, `AdbWinUsbApi.dll`** (Portable ZIP only) | Apache-2.0 | https://developer.android.com/tools/releases/platform-tools |
| **`bin/zadig-2.9.exe`** (Portable ZIP only, SHA-256 verified subprocess) | **GPL-3.0** (`pbatard/libwdi v1.5.1`) | https://github.com/pbatard/libwdi/releases/tag/v1.5.1 |
| **PyUSB & `libusb-package` / `libusb-1.0.dll`** | BSD-3-Clause / LGPL-2.1 | https://github.com/pyusb/pyusb · https://libusb.info |

For full research citations and prior-art attributions, see `docs/REFERENCES.md`.

## N3 DVR and playback

The Analog renderer adapts djAI sdr/dvr_mjdec.h (revision 82a186d),
Copyright (c) 2026 LAP87, under the MIT license. The complete permission
notice and IDCT attribution remain in device/analog-sdr/n3_mjdec.h.
Changes restrict the decoder to the project's baseline JPEG format and
add bounds checks. The OpenMAX IL declarations in device/pc-display/include
retain their notices from The Khronos Group Inc. (2008). They are included
with the portable sources. The N3's own OMX, HAL and libavcodec libraries
are resolved at runtime and are not bundled with the renderer.

## N3 SDR sources

The daemon and CVBS decoder in `device/analog-sdr/` use the GPL-3.0-or-later
AnalG3N source baseline (`a6c8616`, upstream `sdr/`) with recovered N3
adaptations and OpenN3Display changes. The accompanying headers retain their
upstream notices. See `device/analog-sdr/sdr/LICENSE` for the GPL text and
`device/analog-sdr/build_userspace.ps1` for the stripped userspace build.
The portable archive includes these sources under `source/device/analog-sdr/`.
The experimental fast-gain code is disabled in the bundled executables.

The HYBRID YUV decoder and temporal grain filter use the GPL-3.0-or-later
CVBS changes from AnalG3N `7122be1`. The MIT N3 renderer uses its own
Catmull-Rom scaler with the same planar YUV row layout. The decoder's
porch-noise check follows the method documented by OpenGoggles `40ad796`.
The line-sync gate implements the timing described in Tinkerglass PR #145.
