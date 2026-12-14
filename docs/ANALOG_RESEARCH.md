# 5.8 GHz Native Analog FPV Research — DJI Goggles N3 (`e3t_zv300`, fw `01.00.0900`)

This document consolidates all verified hardware, firmware, RF/SDR, and display-pipeline research across **AnalG3N** (`v9.1`, `d5e3ef1`), **OpenDJI** (`f528130`), **free-visor** (`451448c`), **OpenGoggles** (`42fcb01`), **OpenG3** (`d2660cd`), and **tinkerglass** (`0134fcd`) to serve as the technical foundation for adding **receive-only 5.8 GHz analog FPV reception** to DJI Goggles N3 (`e3t_zv300`, fw `01.00.0900`).

---

## 1. Executive Summary

- **Native 5.8 GHz analog FPV on DJI Goggles N3 is feasible with zero modem flash writes and zero `/system` writes.**
- The N3's internal **Sparrow2 ("C5")** radio die (`2ca3:1020`, USB 3.0 SuperSpeed `5000 Mbps`, bus `2-1`) is hardware-shared with Goggles 3 (`e3t_zv902`), using the same BootROM (`2ca3:0040`), Little Kernel fastboot (`18d1:d00d`), UART console (`/dev/ttyS1`, `921600 8N1`), 12-stage RAM load order, and `0x731d8000` SHARERAM I/Q DMA ring.
- **OpenDJI** has already live-verified on **N3 `01.00.0900`**: volatile AP hook bring-up, Band 4 expansion (`5470.5–5969.5 MHz`), 2x2 MIMO `RXDFE2/3` I/Q capture over `usb0bulk10` (`25.6–27.4 MB/s`), 47-channel spectrum scanner, `<100 ms` digital O4 restore, and `30/30` route/antenna matrix.
- **free-visor** has pushed the same Sparrow2 architecture on G3 (`01.00.1600`) from `6.4` to **`~22 locked fields/s` (`99.3%` lock, `0` stalls over 40 min)** via four key improvements: **L1C2 mute-lock**, **settle-gap stall fix**, **on-M7 fast FM discriminator (`m7pick-fa`)**, and **chase-ring overlapped capture (`m7pick-ov` + `fix33`)**.
- **AnalG3N (`v9.1`, MIT)** pushes the same Sparrow2 architecture even further to **`~44 FPS NTSC` (`QUALITY COLOR`) / `~52–55 FPS NTSC` (`FAST B/W`)** using hand-written Thumb-2 **dual-antenna coherent MRC (`0x0c` = `ANT2+ANT3`)**, a `32 × 8 KiB` async M7 USB3 TX ring, **4-strip quarter-field beam-racing TBC**, double-buffered `/tmp/odji-sdr-shm.bin` + `<30 µs` `SYS_futex`, **O(1) active DMA-BUF surface resolution**, and background MJPEG-in-AVI DVR. Most of `AnalG3N`'s M7 hook (`s2_ap_hook.c`) and ARM64 daemon already compile for **N3 `01.00.0900`** (`s2_ap_hook.bin`, `14,433 B`), leaving only **L1C2 mute-lock** and **RFIC manual gain control** to port from G3 (`#ifdef TARGET_G3_1400`) to N3's `l1c.img` (`547,616 B`).

---

## 2. Hardware & Firmware Comparison: N3 (`e3t_zv300`) vs. G3 (`e3t_zv902`)

### 2.1 Shared Architecture (Identical on N3 and G3)

| Subsystem | Verified Fact |
|---|---|
| Radio Die | Sparrow2 ("C5"), internal USB 3.0 `2ca3:1020` (`5000 Mbps`, bus `2-1`), 11 vendor-specific `ff/43/01` interfaces. Stock `dji_sdrs_agent` claims `{4,7,8,9}`; volatile AP hook binds **`iface 10` (`usb0bulk10`, `EP 0x0b` OUT / `0x8b` IN)** concurrently. |
| Reset & Boot Chain | `gpio0` active-low pulse (11–20 ms) -> BootROM `2ca3:0040` -> `die_probe brload bootarea.img` (`enuflag 0x7c2a5260`, `'D'->'J'->'I'`) -> LK fastboot `18d1:d00d` + UART console `]` on `/dev/ttyS1` (`921600 8N1`). |
| 12-Stage RAM Load | `modem-pub_key`, `scp`, `info`, `amt`, `pwr`, `cpnvram`, `rfnvram`, `ipc`, `dsp`, `l1c`, `cp`, `ap`; LK `tbb` bypass `mb 0x6110bcc9 0x57`; AP boot trigger `0x6110bcca..d1 = 0x06` + `fbflash modem-sparrow-dsp`. |
| AP Memory Map | Hook code in AP ITCM `0x00051000` (MPU `R0` RX); `.bss` at `0x61180000` (256 KiB); MPU `R12` (`RBAR=0x7300001c`, `RASR=0x1308002b`) maps 4 MiB SHARERAM `0x73000000..0x733fffff` RW/XN. |
| Hardware I/Q Ring | `IQ_DUMP_DST = 0x731d8000`, `IQ_DUMP_MAX = 0x001e8000` (~1.95 MiB; 16.00 ms @ `15.36 MSPS` = `0x001e0000` / 245,760 pairs), `shminfo = 0x731b6850`, dump block `0x50020000` (Ch1 `+0x20..+0x5c`, stop latch `+0x38`). |
| Receive-Only Guard | AP hook blocks writes to `TXDFE` (`0x52080000..0x5209ffff` -> `0xe0000001`) and `CP/TX-release` (`0x50013150..0x5001315f`). |
| Bandwidth Codes | `bw=4` (`15.36 MSPS`, 10 MHz — ideal for analog FM CVBS), `bw=5` (`30.72 MSPS`, 20 MHz). **Never use `bw=3` during idle scan** (watchdog reset). |
| Sample Packing | 8 bytes/pair (`word0=[I:s16,Q:s16]` chain A, `word1=[I:s16,Q:s16]` chain B). Single-antenna (`0x04` or `0x08`) writes true un-duplicated 15.36 MSPS; 2-ant `0x0c` duplicates beats (50% ZOH). |

### 2.2 Target-Specific Differences (N3 `01.00.0900` vs. G3 `01.00.1400`/`1600`)

| Dimension | Goggles N3 (`e3t_zv300`, fw `01.00.0900`) | Goggles 3 (`e3t_zv902`, fw `01.00.1400`/`1600`) |
|---|---|---|
| Active RX Chains | `za530_lite` / `wa520`: **2 active chains** (`RXDFE2` `0x04`, `RXDFE3` `0x08` @ 1000 Hz; `RXDFE0/1` idle) | `wa521`: **4 active chains** (`RXDFE0..3` `0x01/0x02/0x04/0x08`; ANT1 has dead Q) |
| Antennas | Integrated **LHCP** (use linear or LHCP VTX antenna; RHCP loses 20–30 dB) | Integrated LHCP |
| Modem Firmware Sizes | `ap` 298,688 B, `l1c` **547,616 B**, `cp` 411,200 B, `dsp` 358,784 B | `ap` 317,344 B, `l1c` **644,736 B**, `cp` 509,312 B, `dsp` 255,648 B |
| `do_system_init` Hook | `0x00000890` (`0x00028781` -> `0x00051001`) | `0x00000898` (`0x0000a625` -> `0x00051001`) |
| AP Thumb-2 Symbols | `AP_LOG=0x587d`, `KAL_TASK_CREATE=0x23391`, `VTASK_DELAY=0x3a7d9`, `XTASK_GET_TICK=0x3f6e9`, `DEV_FIND/OPEN/READ/WRITE=0xe4cd/e529/e555/e5e1` | `AP_LOG=0x6409`, `KAL_TASK_CREATE=0x1e3d1`, `VTASK_DELAY=0x31809`, `XTASK_GET_TICK=0x350ed`, `DEV_FIND/OPEN/READ/WRITE=0xe311/e36d/e399/e425` |
| L1C DTCM Symbols | `DUMP_BASE_PTR=0x71201ddc`, `RXDFE_DUMP_CTL=0x71202e64`, `SCAN_BW=0x7125331c`, `SCAN_SLOT0/1=0x71253324/28`, `RF_CUR_NF=0x71238dac` | `DUMP_BASE_PTR=0x71202780`, `RXDFE_DUMP_CTL=0x71203634`, `SCAN_SLOT0_A..1_B=0x71286ab0..c8`, `RF_CUR_NF=0x71248f7c` |
| L1C Band 4 Patch (`5470.5–5969.5 MHz`) | `0x71047e30..48` & `0x7104b054..68` (**PROVEN live on N3**) | `0x71047078..90` & `0x710493f4..940c` |
| **L1C2 Mute-Lock (`0x73018000` overlay)** | **LIVE-PROVEN ON N3 `01.00.0900` (2 words):** `0x73029d94` (`0x09122217` → `0x22022217`, `movs r2, #2`) & `0x73029db0` (`0x7320d040` → `0x7320e040`, `b 0x73029e34`), plus `L1C_RF_DWELL_MS = 0x71238d78`, `L1C_RF_RX_STATE = 0x71238d7c` | `0x7302a710`, `a798`, `a79c`, `a860`, `a890` (5 words verified on G3 `1400`/`1600`) |
| **Gain Table Record 0 (`GAIN_WORD_ADDR`)** | **NOT YET MAPPED FOR N3 `0900`** | `0x712161a4` (`s2_sdr_daemon_fix33.c:561`) |
| SELinux & `.so` Loading | Enforcing (`dji_services` can only exec-map `vendor_file` on `/vendor`; no N3 `devmem` permissive address) | G3 flips permissive via `busybox devmem 0x17B6648/9`, loading `.so` from `/data/local/tmp/odji/` |
| Boot Persistence | **LIVE-PROVEN:** `/cache/upgrade_test/persist.sh` (self-rearming, zero `/vendor` writes) + `/data/dji/on_boot.sh` | `/cache/upgrade_test/persist.sh` (self-rearming) |
| `/proc` Visibility | `hidepid=2,gid=3009` (`su` cannot `pidof dji_glasses`; use `getprop init.svc.*`) | Standard `pidof` works after permissive flip |

---

## 3. High-FPS Analog Pipeline (`free-visor` Architecture)

Measured progression on Sparrow2 (`bw=4`, `15.36 MSPS`, `AMASK=0x04`):
- `6.4 locked fields/s` — OpenDJI baseline (stock idle-scan has a ~1/3 "dead third" where `gain_b3 == 0xec`, causing `51.8%` empty windows).
- `17.8 locked fields/s` — L1C2 mute-lock + `fix32` + `settlegap`.
- `18.5 locked fields/s` — On-M7 fast FM demodulator (`m7pick-fa`, `cmd 18`).
- **`21.6–21.9 locked fields/s`** (`99.3%` locked, `0` stalls in 40 min, `0.84–0.9%` overrun drops) — **`fix33` + `m7pick-ov`** (chase-ring overlap + despiker).

### Key Techniques to Port to N3

1. **L1C2 Mute-Lock (~3x FPS gain, credit: AnalG3N)**
   - Patches 5 words in the L1C2 overlay (`0x73018000` region) during LK bring-up to force continuous 5.8 GHz RX (`rx_state = 2`).
   - Eliminates the 507 ms idle-scan dead third (`51.8% -> 0.0%` empty windows) with no thermal increase (`42 C`).
   - Trade-off: disables digital O4 search until power-cycle or re-bringup.
2. **Settle-Gap Stall Fix (`03-m7pick-settle-gap-stall-fix.patch`)**
   - Prevents 2–4 min DMA pointer freezes (`+0x5c` stuck at `0`) by recording `g_freeze_tick = XTASK_GET_TICK()` on freeze and calling `VTASK_DELAY(2 - d)` if `tick - g_freeze_tick < 2` before clearing stop latch `+0x38`.
3. **On-M7 Fast FM Discriminator (`m7pick-fa`, `CMD_FM_DEMOD = 16`, fast single-ant `cmd 18`)**
   - Runs integer `atan` FM discriminator directly on Sparrow2's Cortex-M7 using fast LDM reads (`fmd_run_fast2`), shrinking USB3 payload ~12x (`1.97 MiB` raw int16 I/Q -> `162 KiB` int8 baseband).
4. **Chase-Ring Overlapped Capture (`m7pick-ov` + `fix33`)**
   - Re-arms DMA for field `N+1` into the same `0x731d8000` ring while M7 demodulates the tail of field `N` (4096-sample sub-chunks; arms when reader >= 25% through and remaining demod <= 13.125 ms).
   - Flags trailer `bit30` on DMA overrun so `fix33` drops the torn window cleanly without falling back.
5. **CVBS Decoder & Click Despiker (`fm_cvbs_demod_fix32.[ch]`)**
   - Noise-relative colour killer with hysteresis, interlace field-2 relock, VBI blanking, broad-pulse V-sync detector, 2 worker threads on E3T A53/A55, and AnalG3N outlier-gated 3-tap median FM click despiker (`-48.2%` FM clicks).
6. **Why Two-Antenna MRC Is Parked**
   - Although ANT2 (`0x04`) and ANT3 (`0x08`) are phase-coherent (`|rho| 0.93–0.96`), M7 uncached AXI read bandwidth (~3.6M pairs/s) + 2x USB payload cuts live FPS by ~35–40%.

### 3.2 `AnalG3N` v9.1 Pipeline (MIT — 44–55 FPS NTSC + Dual-Antenna MRC + DVR)

| Stage | Technique (`AnalG3N` v9.1) | N3 `01.00.0900` Status |
|---|---|---|
| M7 FM Demod | Hand-written Thumb-2 ASM dual-antenna coherent MRC (`0x0c` `ANT2+ANT3`): `m7_fm_dual_coh_decim2_asm` (7.68 MSPS) & `m7_fm_dual_15m_asm` (15.36 MSPS) + zero-wait-state 6×6 ITCM atan2 LUT | **Ready** — compiles into N3 `s2_ap_hook.bin` (`14,433 B`) |
| USB 3.0 Transport | `32 × 8 KiB` (`0.533 ms`/slot) async M7 TX ring with up to 64 KiB DWC3 burst coalescing -> `1 MiB` lock-free circular ring (`2048 B` async URBs) | **Ready** (shared Sparrow2 `usb0bulk10`) |
| CVBS Decoder | 4-strip quarter-field beam-racing TBC (`fm_cvbs_decode_strip_tbc_i8`, 2-line overlap, 6.000 ms DMA pause tracking), 3-tap median click despiker, 2D PAL comb, 3-core AArch64 NEON | **Ready** (target-agnostic ARM64) |
| Display Blit | Double-buffered `/tmp/odji-sdr-shm.bin` + `<30 µs` `SYS_futex` wakeup -> `dh_resolve_active_surface_locked()` O(1) DMA-BUF inode match -> `odji_display_hook_push_sync()` 3-core NEON 3× upscale (`640×360 -> 1920×1080`) | **Ready** (needs live N3 verification) |
| Backlight & DVR | Interposes `DeviceDisplayBackLightControlMode_set_func` (`libew_gls.so`) for clean keep-awake; background MJPEG-in-AVI DVR (`sdr/dvr_mjpeg.h`) | **Ready** (verify symbol on N3 `libew_gls.so`) |
| L1C2 Mute-Lock & RFIC Gain | `g3_set_continuous_rx()` (`0x7302a710..a890`) & `g3_set_rx_gain()` (SHARERAM LUT `0x73002e34`, SPI CH0/CH1 `0x52008800/9000`) | **G3-only (`#ifdef TARGET_G3_1400`)** — must be ported to N3 `l1c.img` (`547,616 B`) |
| Cold-Boot Persistence | 18-byte `DT_NEEDED` patch in `/vendor/lib64/gps.default.so` (`libandroid_net.so\0` -> `/vendor/odji/b.so\0`) + `-nostdlib` `odji_boot.c` (`3,600 B`, zero deps, kill switch, `boot_id` guard) | **PROVEN NOT directly applicable on N3 `01.00.0900`:** live read-only check of N3's `/vendor/lib64/gps.default.so` (`130,936 B`) shows **no `libandroid_net.so` `DT_NEEDED` entry** (only 10 core libs: `libc`, `liblog`, `libcutils`, `libhardware`, `libutils`, `libz`, `libduml_util`, `libc++`, `libm`, `libdl`). Furthermore, N3 Enforcing SELinux blocks `mkdir /vendor/odji` and patching a `dji_sys`-loaded library carries high brick risk (no recovery partition). |

---

## 4. On-Goggles Display & IPC Protocol (`OpenDJI` / `OpenGoggles` / `AnalG3N`)

Unlike `OpenN3Display` (which kills `dji_glasses` and drives `OMX vc8000d -> extra_blending` for H.264), native analog SDR rendering uses **non-OMX canvas blitting inside `dji_glasses`**:

- **Daemon output:** `s2_sdr_daemon` renders decoded CVBS (or spectrum/waterfall) via `fm_cvbs_blit_640x360` and atomically writes `/data/local/tmp/odji/sdr-canvas.bin.tmp -> /data/local/tmp/odji/sdr-canvas.bin`.
- **`sdr-canvas.bin` format (`921,664` B):**
  - 64-byte header: magic `"OSDR"`, width `640` (`0x0280`), height `360`.
  - `640 x 360 x 4` (`921,600` B) 32-bit ARGB pixel buffer.
- **Display injection:** `mod_display_hook.so` interposes `duss_hal_display_push_frame` via `RTLD_NEXT` and exports `odji_display_hook_repush` / `odji_display_hook_set_pre_push`. `mod_sdr_view.so` locates `dji_glasses`'s `1920x1080x4` (`8,294,400` B) `dmabuf` surfaces via `/proc/self/maps`, 2x-upscales `sdr-canvas.bin` (`1280x720` centered), and calls `odji_display_hook_repush()`.
- **File IPC under `/data/local/tmp/odji/`:**
  - `analog.cmd` (append-only commands: `set-mode analog band <B> ch <N> freq <MHz>`, `set-mode digital`, `search <common|all>`, `set-amask 0x04`, `set-overlap 1`, `set-demod radio`, `set-workers 2`, etc.).
  - `analog.status` (atomic `.tmp` rename with link/signal/freq/rssi/stats), `scan-results.txt`, `analog-on`, `overlay-on`.
- **N3 SELinux requirement:** Because N3 stays SELinux-enforcing, any `LD_PRELOAD` `.so` (`mod_display_hook.so`, `mod_sdr_view.so`, `mod_input_guard.so`) must live flat in `/vendor/` (`u:object_r:vendor_file:s0`), validated offline with `elf_validate.py` before pushing. Meanwhile, `s2_sdr_daemon`, `die_probe`, `s2_usb3_ctl`, and `s2_ap_hook.bin` are standalone binaries/data that run purely from `/data/local/tmp/odji/` with **zero `/vendor` writes**.

---

## 5. Live-Verified N3 `01.00.0900` Implementation (Completed!)

All critical milestones for native 5.8 GHz Analog FPV on DJI Goggles N3 (`e3t_zv300`, fw `01.00.0900`) are now **live-verified on real hardware with zero `/vendor` writes**:

1. **Mapped N3 `01.00.0900` 2-Word L1C2 Mute-Lock (Dumped `0x73018000` via LK UART):**
   - Located N3's idle-scan state machine at `0x73029d80..0x73029e40`:
     - `0x73029d94`: `0x09122217` (`lsrs r2, r2, #4`) → **`0x22022217`** (`movs r2, #2`, always live 5.8 GHz RX, 0% mute windows).
     - `0x73029db0`: `0x7320d040` (`beq 0x73029e34`) → **`0x7320e040`** (`b 0x73029e34`, holds locked channel slot — zero 480 ms hop glitches).
     - Mapped N3 DTCM symbols `L1C_RF_DWELL_MS = 0x71238d78`, `L1C_RF_RX_STATE = 0x71238d7c` (`+0x34` = `L1C_RF_CUR_NF = 0x71238dac`).
   - Verified 10/10 consecutive live dual-antenna captures at `5800 MHz` (`lock_ms=0`, `dt=11–14 ms`, `0%` dead third) and clean instant restore back to stock Digital O4 (`0x09122217` / `0x7320d040`).
2. **N3 Enforcing SELinux `/tmp` Discovery:**
   - Under N3's Enforcing SELinux, `u:r:su:s0` is denied `create` inside `/tmp` (`tmpfs`). Moving `s2_sdr_daemon`'s SHM (`/data/local/tmp/odji/sdr-shm.bin`) and `s2_rf_switch.sh`'s lock/logs to `/data/local/tmp/odji/` (`shell_data_file`) allows **100% on-device Sparrow2 volatile bring-up** and lock-free `SYS_futex` SHM with zero `setenforce 0`.
3. **Zero-`/vendor`-Write Direct `/dev/dji_display` Renderer (`device/analog-sdr/n3_analog_disp.c`):**
   - Replaces G3's `/vendor` `LD_PRELOAD` `mod_display_hook.so` / `mod_sdr_view.so` with direct `libduml_hal.so` `disp_open` → `1920×1080` ARGB (`DUSS_FMT_ARGB8888 = 20015`, 256-byte aligned `stride = 7680`).
   - Uses a 7.5 KiB L1-cached row buffer during 3× upscale (`640×360 → 1920×1080`) to eliminate uncached ION readbacks (**`13.0 FPS` → `59.0 FPS`** synthetic, **`44.6 FPS`** live 5.8 GHz Sparrow2 SDR at `42°C`).
   - Polls `/dev/input/event0..3` directly (`OPEN_OK` under N3 Enforcing SELinux) for native **5D Joystick & Back Button** channel/band/search/O4-restore control.
4. **Integrated into OpenN3Display (`Analog` Tab + CLI + `device/prebuilt/analog/`):**
   - Bundled SHA-256-verified prebuilt binaries (`die_probe`, `s2_usb3_ctl`, `s2_ap_hook.bin`, `s2_sdr_daemon`, `n3_analog_disp`, `mod_n3_menu.so`, `s2_rf_switch.sh`, `n3_analog_launcher.sh`, `n3_menu_supervisor.sh`) with 1-click install to `/data/dji/analog/`, live Raceband R1–R8 scanner, band/channel tuner, and 1080p60 synthetic color-bars test.
5. **Clean-Room MIT Native DJI `Settings → Analog` Menu (`device/analog-sdr/mod_n3_menu.c`):**
   - Reverse-engineered directly from N3 `01.00.0900`'s `/system/lib64/libew_gls.so` (Embedded Wizard C runtime) — zero AGPL code copied.
   - **Verified N3 `libew_gls.so` ABI:**
     - `UavMenuTree::DefineMenu` = **VMT slot 11 (`+0x58`)** across all 7 N3 subclasses (`UavInvalid`, `UavWa020/520/521/530`, `UavZa530/5305`).
     - `DuMenuItemsItemCollection::MenuItemDataByEnum` = **VMT slot 11 (`+0x58`)**.
     - `MxMenuDefinitionMenuTree`: root menus array at `tree + 0x20` (count at `+0x48`), wrapper `menu = *(void **)(w + 0x20)`, items array at `menu + 0x38` (count at `+0x60`), `item->enum_id` at `+0x40` (`2 == Settings`), `item->sub_menu` at `+0x30`.
     - `DuThemedControlsMenuItemProvider_NewItem` widget types: `2` = Switch, `3` = `SubMenuSelectorMenuItem` (`Selector5`), `4` = `SubMenuMenuItem` (`SubMenu3`), `7` = `RadioGroupMenuItem` (`RadioGroup5`).
     - **Two critical Embedded Wizard VMT discoveries on N3:**
       1. A `Selector5(..., type=3)` row only renders the label, current value, and `>` arrow; its child submenu (`AddSubMenu(..., __vmt_DuThemedControlsLevel3Menu, ...)`) **must** contain a `RadioGroup5(..., title=NULL, type=7, ds, &ref)` child item to render the selectable options list.
       2. Cloned `MxBindableMenuItemSelectorDataSource` VMTs must set `dst_vmt[2] = g_vmt_selds` (so `EwCastObject` succeeds), **and** restore `*(void **)(obj + 0x00) = dst_vmt` and `*(void **)(obj + 0x18) = dst_vmt` *after* `EwNewObjectIndirect(dst_vmt, NULL)` because `MxBindableMenuItemSelectorDataSource__Init` overwrites both VMT pointers back to the base class!
   - **Hardware Input Discovery (`gpio_keys` vs `omc_keys`):**
     - On N3, `event0` (`gpio_keys`) carries the 2 hardware GPIO buttons (`KEY_ENTER=28` = 5D Center, `KEY_BACK=158` = Back), while `event3` (`omc_keys`, `103/108/105/106`) is bridged by `dji_glasses` from the OMC MCU.
     - Therefore, `n3_analog_disp` implements a zero-overhead **2-Button On-Screen Analog Settings Menu** (`Tap OK` = open/change/select, `Tap Back` = next row, `Hold Back 1.2s` = exit to O4) alongside full 4-way key support whenever `event3` is active.
   - **Cold-Boot Standalone SELinux Architecture (`n3_menu_supervisor.sh` + `/vendor/odji_*`):**
     - `dji_glasses` must run in `u:r:dji_services:s0` (to receive 5D joystick events and bind `@/duss/mb/0x1c00`), and under N3 Enforcing SELinux both `u:r:dji_services:s0` and cold-boot `u:r:start_dji_system:s0` can only execute `vendor_file`-labeled binaries (and cannot `mkdir` subdirectories in `/vendor`).
     - `install_native_menu()` therefore stages `/vendor/mod_n3_menu.so` (16 KB) plus 4 flat helper binaries (`/vendor/odji_die_probe`, `/vendor/odji_s2_usb3_ctl`, `/vendor/odji_s2_sdr_daemon`, `/vendor/odji_n3_analog_disp`, ~395 KB total) in one atomic `/vendor` write window (`remove_native_menu()` removes all 5 cleanly), while `/data/dji/on_boot.sh` uses `[ -f ... ]` (read-only check) and clears stale pre-reboot PIDs before starting `n3_menu_supervisor.sh`.
     - Live-verified on N3 `01.00.0900`: **`Settings → Analog`** attaches automatically on cold boot below `About` with **`Analog Mode`** (`Off (Digital O4)` / `Launch Analog` / `Test Color Bars (6s)`), **`Band`** (`R/F/E/B/A`), and **`Channel`** (`Ch 1–8` with live MHz), launching live 44–46 FPS Analog FPV and returning cleanly to DJI UI on **Hold Back (~1.2s)**.

---

## 6. Hard Safety Rules for Future Analog Work

- **Never write to `/system`** (`dm-verity` mode 2 `restart_on_corruption`) and **never touch modem flash or OTP fuses** (`burn_otp_*`). All Sparrow2 hook/L1C/L1C2 patches must remain **RAM-only** (cleared on power-cycle).
- **Back up `cali` and `cali_raw1`** before any RF/modem experiments.
- **Never read/write `0x710xxxxx` (L1C ITCM) from AP at runtime** — causes hardfault/watchdog reset; patch L1C ITCM and L1C2 only during the LK fastboot window.
- **Keep `bw` in `{4, 5}`** (`15.36` / `30.72 MSPS`); never set `bw=3` during idle scan.
- **Keep transmit guards enabled** (`TXDFE` `0x52080000..0x5209ffff` and `CP/TX-release` `0x50013150..0x5001315f` blocked) — strictly receive-only.

---

## 7. Primary Sources & Citations

- **AnalG3N** (`0x796935/AnalG3N`, MIT, v9.1, commit `d5e3ef1`): `sdr/s2_ap_hook.c`, `sdr/s2_sdr_daemon.c`, `sdr/fm_cvbs_demod.c`, `sdr/odji_boot.c`, `sdr/dvr_mjpeg.h`, `mods/mods/display-hook/display_hook.c`, `installer/installer.py`.
- **OpenDJI** (`LAP87/OpenDJI`, MIT, commit `f528130`): `sdr/s2_ap_hook.c`, `sdr/s2_sdr_daemon.c`, `sdr/s2_ap_bringup.py`, `sdr/fm_s8_ap.h`, `findings/sdr/sparrow2-firmware-map.md`, `findings/sdr/analog-matrix-n3.csv`, `mods/mods/sdr-view/sdr_view.c`.
- **free-visor** (`mojavemesa-lgtm/fuck-visor`, GPL-3.0-or-later, commit `451448c`): `sim/hook_m7pick_ov/hook_m7pick_ov.c`, `sim/s2_sdr_daemon_fix33.c`, `sim/fm_cvbs_demod_fix32.c`, `sim/patches/03-m7pick-settle-gap-stall-fix.patch`, `sim/patches/04-ap-bringup-l1c2-mutelock.patch`, `notes/combine-1208.md`.
- **OpenGoggles** (`morrob955/OpenGoggles`, commit `42fcb01`): `analog_bundle/bringup_on.sh`, `app/analog_feature.py`, `THIRD-PARTY.md`.
- **OpenG3** (`LeZed97/OpenG3`, commit `d2660cd`): `docs/ANALOG.md` (PC-side USB analog grabber approach).
- **tinkerglass** (`tinkerglass-org/tinkerglass`, commit `0134fcd`): confirmed no Sparrow2/analog code.

---

## 8. Discovery Methodology & Forensic Workflow (N3 `01.00.0900`)

Every working address, patch, and pipeline optimization in §§5 and 9–19 followed a reproducible, strictly read-only-first workflow documented in full in [AGENT_KT.md](AGENT_KT.md):

1. **Volatile Sparrow2 Dumping via BootROM → LK Fastboot UART (`n3_lk_probe.py`, `s2_usb3_ctl`, `s2_rf_switch.sh`):**
   - `die_probe` loads `bootarea.img` into BootROM (`2ca3:0040`), bringing Sparrow2 into LK fastboot (`18d1:d00d`) with a `/dev/ttyS1` (`921600 8N1`) console (`]`).
   - Before starting `dsp.img` / AP, LK exposes `dw <addr> [words]`, `mw <addr> <val>`, and `readmem <addr> <len>` to dump decrypted SRAM (`CP_ITCM` `0x70000000`, `L1C_BLLK` `0x7103c000`) cleanly to host files without modifying flash. Once hooked AP (`2ca3:1020`) boots, runtime reads (`s2_usb3_ctl read`) capture live `L1C2` (`0x73018000..0x73078000`) and SHARERAM (`0x731d8000..0x733bffff`).
2. **Offline Thumb-2 Signature Matching & Disassembly:**
   - Dumped binaries were disassembled with `llvm-objdump --triple=thumbv7em-none-eabi` and cross-checked with exact Thumb-2 word signatures and `b.w` branch encoding (`n3_lk_probe.py`) — mapping N3's 2-word `L1C2` Mute-Lock (`0x73029d94`/`0x73029db0`), `CP` idle loop (`0x70003bc6`), and all 4 `L1C2 → L1C` Eagle DSP IPC callers (`0x73052804..0x73052e50`).
3. **Live Forensics (`readmem` + `stalllog` + `bbdump` + `[perf]` / `shm3:`):**
   - **Horizontal stripe elimination (§11.4):** Single-antenna (`ANT3`, `word1 == 0`) page-scanning across `0x731d8000..0x733bffff` proved stock RXDFE actively writes `0x73202000..0x7323bfff`, isolating `0x73240000..0x7330bfff` as the clean zero-collision ring.
   - **Zero-seize IPC hook (§11.3):** Capturing live IPC structs (`readmem 712866fc 60`) showed Eagle DSP `0xc44b` messages setting `[r0+0x17]=2` and RXDFE pointers `[r0+0x1c..+0x28]=0x7320f000..`. Because Eagle DSP asserts on skipped `0xc44b` SFNs, a 48-byte tail-call stub (`0x73068000`) guarded by uncached DTCM word `0x7124fff0` rewrites only `[r0+0x17]=0` and `[r0+0x1c..+0x28]=0x73200000`.
   - **Long-run V-sync collapse (§11.5):** `bbdump` raw I/Q captures proved `FM_FLAG_DC_FIT` corrupted `-5.5 MHz` broad V-sync pulses on Sparrow2's 10 MHz skirt; switching default `g_dcfit = 0` restored `23/24` clean V-sync pulses.
4. **Empirical A/B Negative-Result Discipline:**
   - Every candidate patch was tested isolated on live `A1 5865 MHz` and reverted immediately when harmful: `0x73052e1e` NOP (oscillating RX), `0x71042104` unconditional branch (`0%` H-sync), `N3_FAST_GAIN_BENCH` (`holes=8 → 93`), and `-DCP_NO_IF_LPF` under `bw=5` (`0%` H-sync).

---

## 9. v0.3.0 Field Report & AnalG3N v10 CVBS Upgrade

Following the first live analog Betaflight quadcopter field test on DJI Goggles N3 (`R8 5917 MHz`, `RSSI -21 dB`, `~36 FPS`, Betaflight OSD visible but monochrome with diagonal chroma-carrier dot crawl), OpenN3Display `v0.3.0` upgraded the analog SDR stack to **AnalG3N v10 (`a6c8616`, GPL-3.0-or-later)**:

1. **Rebuilt `s2_sdr_daemon` (`335,088 B`, AArch64 NDK 26) with `sdr/cvbs/`:**
   - Least-squares H-sync line-lock (`cvbs_sync.c`) and windowed-sinc 640-px resampling (`cvbs_line.c`).
   - **3-line adaptive comb filter with burst-referenced chroma** (`cvbs_field.c`) to separate luma and color subcarrier cleanly (eliminating B/W diagonal scanlines).
   - Temporal noise reduction, scene-cut-aware concealment, and FP16 NEON acceleration (`HWCAP_ASIMDHP` with float fallback).
   - Expanded NTSC 15.36 MSPS capture window (`FM_FIELD_NTSC_B = 278528 B`) to recover the bottom ~11.7 picture lines.
   - Patched N3 SELinux-writable IPC paths (`/data/local/tmp/odji/sdr-shm.bin`, `/data/local/tmp/odji/sdr-canvas.bin`).
2. **Upgraded `n3_analog_disp` (`24,440 B`) to SHM v3 (`sdr_shm3_t`, magic `"3MHS"`):**
   - Lock-free 3-slot seqlock reader supporting `640×480` NTSC, `640×576` PAL, field-height (`240`/`288`), and `4:3` / `16:9` display scaling into the 1080p `/dev/dji_display` surface.
   - Moved status OSD pill to bottom-left so it never overlaps Betaflight's top-row OSD.
   - Expanded the 2-button on-screen **ANALOG SETTINGS** menu to 9 rows, adding live `STANDARD` (`AUTO / NTSC / PAL`), `VIDEO MODE` (`QUALITY COLOR / FAST B/W`), and `ASPECT` (`4:3 / 16:9`) toggles sent directly to `/data/local/tmp/odji/analog.cmd`.

---

## 10. v0.3.1 / v0.4.0 N3 `01.00.0900` Disassembly & Stability Breakthroughs

Live bench testing with a real 5.8 GHz NTSC analog VTX (`A1 5865 MHz`, `RSSI -22 to -26 dB`) uncovered and resolved six N3-specific hardware and lifecycle bottlenecks:

### 10.1 N3 `01.00.0900` L1C2 Eagle DSP IPC Disassembly Note (Negative Result — Do Not Patch `0x73052e1e`)
Dumping N3's live decrypted `L1C2` (`0x73018000..0x73078000`, `393,216 B` via `s2_usb3_ctl read`) and disassembling with `llvm-objdump --triple=thumbv7em-none-eabi` mapped all 4 callers of N3's Eagle DSP IPC veneer (`0x7305bbf8` → `bx 0x00045201`):

| N3 L1C2 Address | Instruction | Role |
|---|---|---|
| `0x73052804` (`0x7305285c`) | `movw r0, #0xc44d` → `b.w 0x7305bbf8` | `" to DSP PUSCH"` IPC |
| `0x73052860` (`0x730528b6`) | `movw r0, #0xc450` → `b.w 0x7305bbf8` | `"to DSP PRSCH"` IPC |
| `0x73052e1e` | `bl 0x7305bbf8` (`f008 feeb`) | DSP RX config IPC (followed by `add sp, #0x54; pop.w {r4-r11, pc}`) |
| `0x73052e28` (`0x73052e50`) | `movw r0, #0xc492` → `b.w 0x7305bbf8` | DSP control message `0xc492` |

**Live-bench verification result:** NOPping `0x73052e1e` caused periodic RX amplitude dropouts (`scores` oscillating `515 ↔ 3680`, `hsync=0%` on a `-27 dB` VTX), proving `0x73052e1e` is **not** the safe G3 `0x730572e4` preamble-search equivalent and must **not** be patched. Without it, N3 locks cleanly at **`59.5–60.0 FPS` full color (`conc%=7–15%`)**. Mapping N3's true 6 ms seize call site remains a future reverse-engineering target.

### 10.2 Additional N3 Fixes & Upstream Integrations (`v0.3.1` / `v0.4.0`)
1. **Matching v10 Sparrow2 N3 Hook (`s2_ap_hook.bin`, `16,125 B`):** Replaced v9.1 (`16,940 B`) so the M7 hook supports `10.24 MSPS` 3:2 polyphase color (`fm_flags |= 32`) and `7.68 MSPS` fast mode.
2. **Restored N3 `01.00.0900` 2-Word L1C2 Mute-Lock in `s2_rf_switch.sh`:** Ensures `0x73029d94 → 0x22022217` and `0x73029db0 → 0x7320e040` are always applied on `e3t_zv300` (eliminating 320 ms/480 ms mute windows).
3. **`OpenGoggles` (`e9cc748`, `938a80d`, `14e545b`, MIT) Hardening:**
   - Frozen-scan diversity guard (`2s` cooldown on identical `CMD_SCAN_CH` buffers) + RFIC gain write suppression (`if (idx == g_rf_gain_idx) return;`) + **30s locked diversity backoff** (prevents 4 ms blitz stalls during locked `60 FPS` video).
   - Widened hooked-AP enumeration window (`32 → 80` = 20s) and post-bringup ping retries (`10 → 20`).
   - SMPTE-calibrated NTSC chroma V-sign default (`-1`), live-toggleable via `set-ntsc-vflip 0|1`.
4. **Cold-Boot Lifecycle Fixes (`n3_analog_launcher.sh` & `n3_menu_supervisor.sh`):**
   - Tracks `sdr_daemon.pid` and uses `pkill -f` so cold-boot `/vendor/odji_s2_sdr_daemon` and `/vendor/odji_n3_analog_disp` always terminate cleanly on exit (preventing hidden `hidepid=2` zombie daemons from stealing `usb0bulk10`).
   - Clears stale `glasses_stop`/`glasses_start` flags after `n3_analog_launcher.sh` exits so `dji_glasses` restores cleanly without a black screen.
5. **SHM3 Frame-Drop Fix & 11-Row On-Screen Menu (`n3_analog_disp.c`):**
   - Removed strict `gen1 != gen0` rejection that dropped locked 60–89 FPS fields down to 1.5 FPS, switched OSD FPS to a rolling 2-second window, and added **`ANTENNA` (`AUTO / ANT2 / ANT3 / DUAL`)** and **`NTSC V-SIGN` (`-1 (SMPTE) / +1`)** rows.
6. **v0.3.2 Flyability Overhaul (1-Pass NEON, RT Core Pinning, DVFS Floor, Persistent Settings):**
   - **1-Pass AArch64 NEON Scaler (`n3_analog_disp.c`):** `expand_640_to_1920_neon()` (`vld1q_u32` + `vorrq_u32` + `vst3q_u32`) writes `SHM3 → ION` directly with an L1-cached 24-row bottom-left OSD strip, eliminating the intermediate `work_canvas` pass during live flight.
   - **CPU Core Pinning + `SCHED_FIFO` Ladder:** USB3 ingest pinned to **Core 0** (`SCHED_FIFO` 45), CVBS decode + workers pinned to **Cores 1–2** (`SCHED_FIFO` 30), `n3_analog_disp` pinned to **Core 3** (`SCHED_FIFO` 20).
   - **CPU DVFS Floor (`n3_analog_launcher.sh`):** Locks `scaling_min_freq` to `scaling_max_freq` (`performance` governor) during live analog and restores saved stock governors/min-freqs on exit.
   - **Persistent `/data/dji/analog/analog.conf` & Post-Scan Antenna Lock:** Atomically saves/restores `band`, `ch`, `std`, `fast_bw`, `ant`, `vsign`, `aspect169`, `osd`, and triggers one immediate post-scan antenna probe after `SCAN DONE`.
7. **N3 `01.00.0900` LK Fastboot Dump Findings (`CP_ITCM` & `l1c_bllk`):**
   - Captured full decrypted LK dumps of N3 `CP_ITCM` (`0x70000000..0x70020000`, `128 KiB`) and `L1C_BLLK` (`0x7103c000..0x7104c000`, `64 KiB`) during the volatile LK fastboot window (before `dsp.img` boots).
   - **CP 624 MHz `15.36 MSPS` DSP Offload LIVE ON N3 (`#6` — Verified!):**
     - Located N3's **unique** `wfi; b.n .-2` (`30bf fde7`) at **`0x70003bc6`** (2-byte aligned: `[0x70003bc4]=0xbf30ff2b`, `[0x70003bc8]=0x0000e7fd`) and verified `0x7006c000..0x7006ffff` (`16 KiB` tail of CP ITCM) is 100% unused SRAM.
     - Patched `0x70003bc6 → b.w 0x0006e500` via 2 verified LK `mw` writes (`0x70003bc4 → 0xf06aff2b`, `0x70003bc8 → 0x0000bc9b`), staged `s2_cp_hook_n3.bin` (`6,829 B`) at `0x7006e500`, and compiled N3 `s2_ap_hook.bin` (`22,116 B`) with `-DENABLE_CP_OFFLOAD` (`IQ_DUMP_DST = 0x731d8000` preserved; note `0x73280000` collides with N3 live SHARERAM).
     - **Live-verified on N3 (`A1 5865 MHz`):** `Sparrow2 CP 624MHz DSP offload ACTIVE (15.36 MSPS 360-MRC + IF filter)` — `cp=1`, `L=976207` (full `15.36 MSPS`), `fps=76`, `dec_us=8.9 ms`, `clr=1`, `slips=0`, `ovr=0`.
     - **Next optimization target:** Port `usb_tx_pool_upgrade` (24 KiB USB TX requests) to N3 AP symbols to eliminate `holes` at `15.36 MSPS` and unlock full-rate `DUAL2+3` 360-MRC.
   - **`l1c_bllk` 6 ms Seize-Gate Negative Result (`#7` — Do Not Patch `0x71042104`):** Located N3's exact equivalent of G3's `0x710419e8` (`0x710420fc: ldrb.w r0,[fp,#1]; lsrs r0,r6; lsls r0,r0,#31; 0x71042104: beq.n +0x7d`, word `4946d07d → 4946e07d`). Live bench testing proved that forcing `0x71042104` unconditional breaks H-sync lock (`hsync=0%`, `22 FPS` snow even at `-43 dB`), so `n3_seize_patch.conf` was immediately reverted and must **not** be enabled on N3.
   - `device/analog-sdr/n3_lk_probe.py` and the guarded opt-in loaders in `s2_rf_switch.sh` remain in place for future verified N3 CP hook testing.

---

## 11. v0.3.3 — Full G3-Class Parity on DJI Goggles N3 (`0` Steady-State Seizes, `0%` Concealed, `0` Stripes, Instant Retune, `60 FPS` Full Color)

Following the initial `cp=1` (`15.36 MSPS`) bring-up in `v0.3.2`, deep live-hardware debugging against a 25 mW NTSC VTX (`A1 5865 MHz`) uncovered and eliminated the final five N3 hardware/software bottlenecks — achieving **broadcast-clean, zero-glitch `60.0 FPS` full-color `640×480` analog video** on DJI Goggles N3 (`e3t_zv300`, fw `01.00.0900`).

### 11.1 Dual-Region CP L1 D-Cache (`MPU R10 + R11`) & 24 KiB USB TX Pool Upgrade
- **CP L1 D-Cache (`device/analog-sdr/s2_cp_hook_n3.c`, `6,827 B`, `-Oz`):** Configured Cortex-M7 MPU `R10` (`0x73200000`, 2 MiB, `SRD=0x80` → `0x73200000..0x733bffff`) and `R11` (`0x731c0000`, 256 KiB, `SRD=0x07` → `0x731d8000..0x731fffff`) with explicit `DCIMVAC` invalidation before each CP demod job.
- **24 KiB USB TX Request Pool (`device/analog-sdr/s2_ap_hook.c`):** Mapped N3 `01.00.0900` `f_bulk` write pool symbols (`USB_POOL_GET = 0x000279df`, `USB_POOL_PUT = 0x00027aaf`, verified from `f_bulk` write at `0x0000b138`, `+0xd0` delta, identical `*(dev + 0x98) + 4` layout to G3) to re-point four pooled `2 KiB` USB TX requests to `24 KiB` buffers (`12×` fewer USB interrupts).
- **Result:** Cut USB holes at `-52 dB` from `+300..500 / 10s` down to **`+2 / 10s`** (`late=0`, `ovr=0`, `slips=0`, `60 FPS`).

### 11.2 44 dB N3 Hardware RFIC AGC (`0x73002e34` LUT + 26 DTCM SPI Templates)
- **Live N3 SHARERAM & L1C DTCM Mapping:**
  - `RFIC_LUT = 0x73002e34` (17-word 5.8 GHz RX gain LUT: `0x16, 0x15, ..., 0x06`)
  - `RFIC_LUT_PTR = 0x71273d84` (L1C DTCM pointer to `0x73002e34`)
  - `RFIC_TPL_START..END = 0x71266000..0x71273fc0` (**26 full SPI sequencer templates** verified live across CH0 `0x52008800` & CH1 `0x52009000`, `tpls=4121..4125`, SPI readback `rb=0x1313 → 0x0808 → 0x0606`)
  - **N3-specific guard:** Do **not** write G3's `RFIC_SHADOW0/1` (`0x71273e20/24`) on N3.
- **Anti-Hunting Hysteresis (`s2_sdr_daemon`):** Widened AGC thresholds (`up_thr=70, dn_thr=850`) + `2.5 s` step cooldown (`now_us()`) to eliminate `idx 4 ↔ 5 ↔ 6` oscillation on close-range VTXs.
- **Result:** Eliminated close-range ADC saturation (`CVBS_E_WEAK: 458 → 1`) and FM clicks (`clk: 84 → 0`).

### 11.3 Eagle DSP `0xc44b` Zero-Seize + SHARERAM Ring-Isolation Stub (`0x73052e1e → 0x73068000`)
- **Root Cause (`stalllog` + `0x712866fc` IPC dump):** Disassembling decrypted `n3_l1c2.bin` (`0x73018000..0x73078000`) mapped the central Eagle DSP IPC builder at `0x730528ba` (dispatched from `0x73029e74`/`0x73029ebc`, sending via `0x73052e1e: bl 0x7305bbf8` → L1C ITCM `0x00045201`). Live `readmem 712866fc 60` showed `0x730528ba` building `0x58`-byte `0xc44b` (`to DSP RSCH`) messages with:
  - Byte **`[r0+0x17]`** = `0x02` (Eagle DSP O4 frame-detector RX chain enable — caused `~32–60` 6–7 ms RXDMA seizes/second and `conc%=43–57%` whenever a strong VTX was nearby!).
  - Four stock RXDFE DMA buffer pointers at **`[r0+0x1c..+0x28]`** = **`0x7320f000`, `0x7322d000`, `0x7324b000`, `0x73269000`** (`0x1e000` stride, reaching `0x73287000` — overlapping our `0x73240000` ring!).
- **Negative Results Proven Live (Do Not Repeat):**
  - *Boot-time `0x73029e54 → 0x7800e092` branch* skipped counter increments `[r4+4]/[r4+8]/[r4+0xa]` needed before streaming and failed `CMD_IQ_FIELD_FM`.
  - *Runtime SHARERAM patching of `0x73029e74`/`0x73029ebc`* hit stale Cortex-M7 L1C instruction-cache coherency (`site=5 0xe0000005`) across retunes.
  - *Dropping `0xc44b` completely or throttling `1-in-N` (`N=8`)* eliminated seizes on a single channel, **but** Eagle DSP enforces a strict monotonic SFN sequence on `0xc44b` (`[r0+0x10]/[r0+0x12]`): dropping even 7 consecutive `0xc44b` calls or re-enabling `0xc44b` on `CMD_TUNE_5G` immediately caused Eagle DSP to assert (`rc=-71` / `0xe0000005` / `-19`).
  - *Mutating `0xc44b` fields `[r0+0x1a]=0`, `[r0+0x40]=0`, `[r0+0x44]=0`, or `[r0+0x4c]=0`* had no effect on Eagle DSP seizes; changing opcode `0xc44b → 0xc44a`/`0xc44d` triggered USB error.
- **Final Live-Verified Solution (`s2_rf_switch.sh` + `s2_ap_hook.c` + `s2_ap_hook.ld`):**
  - **48-byte (12-word) Zero-Seize + SHARERAM Ring-Isolation Stub at `0x73068000` (`0x73052e1e → 0x73068000`):** Installed strictly in volatile RAM during LK fastboot with `250 ms` retry-guarded `dw` pre-checks (`dw 0x73068000 == 0x00000000` and `dw 0x73052e1c == 0xf0084620`), controlled via uncached L1C DTCM word **`0x2004fff0`** (AP view `0x7124fff0`).
  - Always tail-calls `b.w 0x7305bbf8` so Eagle DSP's SFN sequence never skips (zero retune deadlocks!). Whenever `0x7124fff0 != 0` (active Analog RX) and `msg_id == 0xc44b`, it:
    1. Zeroes byte **`[r0+0x17]`** (`2 → 0`), cleanly disarming Eagle DSP's 6–7 ms O4 frame-detector seizes while keeping SFN and channel-tuning state 100% intact.
    2. Redirects all four stock RXDFE DMA pointers **`[r0+0x1c..+0x28]`** to **`0x73200000`** — strictly below our `0x73240000..0x7330bfff` capture ring.
  - **Additional N3 Firmware Fixes Verified Live:**
    - Pinned `g_diag` at exact `0x61180000` (`KEEP(*(.bss.odji_diag))` first in `.bss` in `s2_ap_hook.ld`) so `-fdata-sections` never shifts `stalllog` telemetry.
    - Enabled `cp_idle_hint()` inside `stop_warm_dma_if_active()` for `ENABLE_CP_OFFLOAD`, added `VTASK_DELAY(2)` to N3 `set_bw_code()` so `bw=5 → 4` crosses two 1 ms L1C ISR ticks, and updated `s2_sdr_daemon` (`llvm-strip` → `322,248 B`) to run `pipe_drain()` + `set_bw4_clean()` on live channel changes.
- **Live Verification (`task-6678`, N3 `01.00.0900` at `-35 dBm` close-range VTX):**
  - `readmem 712866fc 30`: confirmed `[r0+0x14] = 0x00000005` (`byte[0x17] = 0x00`) and `[r0+0x1c..+0x2c] = 73200000 × 5`.
  - `readmem 7124fff0 10`: confirmed top 16 bytes of L1C DTCM stay `00000001 00000000 00000000 00000000` across 5 retunes and 15 s soak.
  - **`ZERO_USB_ERRORS`** across 5 live channel retunes (`R5 → A1 → A2 → A1 → R5 → A1`), `ANT2 → ANT3` switching, and 47 s total run: **`events=1`**, **`holes=1`** (`0` steady-state stalls!), **`conc%=0%`**, **`late=0`**, **`err=640,0,0,0,0,0,0,0`**, **`fps=60`**, **`clr=1`**, **`di=2`**, **`ovr=0`**, **`dup=0`**, **`clk=0`**, **`cp=1`**.

### 11.4 Zero-Collision N3 SHARERAM DMA Ring Map (`0x73240000..0x7330bfff`)
- **Root Cause of Periodic Horizontal Stripes:** Even at `events=0` and `conc%=0%`, live frames showed periodic 5–12 line black/white horizontal bars repeating at the **exact DMA ring wrap period (`10.300 ms` = `0x00135000 / 8` samples)**.
- **Live SHARERAM Forensics (`readmem 0x731d8000 0x1e8000`):** Scanning every 4 KiB page of `0x731d8000..0x733bffff` during single-antenna `ANT3` RX (`word1 == 0`) mapped N3's exact SHARERAM layout:

| N3 SHARERAM Range | Size | Status / Owner |
|---|---|---|
| `0x731d8000..0x73201fff` | `168 KiB` | Clean (below stock RXDFE buffer) |
| **`0x73202000..0x7323bfff`** | **`232 KiB`** | **Active N3 stock RXDFE buffer (`word1 != 0`) — caused horizontal stripes!** |
| **`0x73240000..0x7330bfff`** | **`835,584 B` (`0x000cc000`)** | **100% CLEAN zero-collision window (inside CP MPU R10!)** |
| `0x7330d000..0x73370fff` | `400 KiB` | Outside active ring; collides after ~3–4 s if overwritten |
| `0x73371000..0x733bffff` | `316 KiB` | Live N3 SHARERAM / Ch0 data (`big(|v|>4096)`) |

- **The Fix:** Set N3 `IQ_DUMP_DST = 0x73240000u` and `IQ_DUMP_MAX = ring_len = 0x000cc000u` (`835,584 B`, exact multiple of `32, 64, 96, 128, 192, 256, 4096`; `6.80 ms` ring depth vs `0.75–1.25 ms` live `m7lag_us`).
- **Live Result (`shm_final2.png`):** **0 horizontal stripes** across all 480 lines, **`60 FPS`**, **`events=0`**, **`holes=0`**, **`ovr=0`**, **`late=0`**, **`conc%=0%`**, **`clk=0`**, **full color (`clr=1`)**, **`640×480` Weave (`di=2`)**.

### 11.5 Host-Side CVBS, Long-Run V-Sync Lock (`g_dcfit = 0`) & RT Scheduling Fixes
- **Long-Run V-Sync Lockup Fix (`g_dcfit = 0` default on N3, `s2_sdr_daemon`):**
  - **Root Cause (`bbdump` + `capture_5820MHz.iq` forensics):** With circle-fit DC tracking (`FM_FLAG_DC_FIT` / `s2_dcf.h`) enabled by default, `dcf_update()` applies a tight ±6% radius gate (`r2 >> 3`). During 27 us broad V-sync pulses (`-5.5 MHz` on Sparrow2's 10 MHz channel-filter skirt), slight carrier amplitude droop triggered false DC-step cuts and `dcf_fit_raw()` placed the fitted DC center outside the I/Q circle — collapsing the `-82` broad V-sync pulses into `0 ± 20` sine waves (`2 / 24` mutilated fragments on center channel `A1 5865 MHz`, `0 / 24` on `F5 5820 MHz`). That broke `vsync_check()` (dropping `il=1 → 0` into 41 FPS scalar `ela_row()`) and caused permanent `CVBS_E_NOVSYNC` (`err[2]=8,180`) 25 FPS snow lockups on long sessions even at `-35 dBm`.
  - **Fix & Live Proof:** Defaulting `g_dcfit = 0` (using CP's mean DC tracker; `set-dcfit 1` remains available in `analog.cmd`) immediately restored **`23 / 24`** clean 416–418 sample broad V-sync pulses on `A1 5865 MHz` (and **`26 / 24`** on `F5 5820 MHz`), boosted color burst (`38–48% → 56–71%`), halved M7 lag (`1000–1500 us → 500–750 us`), and held `60.0 FPS` / `conc%=0%` / `events=1` across 41+ minutes continuous runtime.
- **Worker Wait Watchdog, ZLP Bound & `conc_seen` Underflow Fix (`s2_sdr_daemon`):** Added a `>250 ms` future-`need` sanity reset and finite `250 ms` deadline in `bb_wait_for_wr()` (preventing indefinite waits when `field_rows == 0`), capped consecutive zero-length USB packets (`>16`) in `bulk_read_stream_to_ring()`, and synced `conc_seen` on `cvbs_reset()` (eliminating `conc%=13981011` after retunes).
- **3-Thread CVBS `SCHED_FIFO` Core Mask Fix (`mask=6u → 7u`):** Pinning 3 `SCHED_FIFO` decode threads onto only 2 cores (`Cores 1–2`) caused thread starvation (`dec_us: 7.5 ms → 45.5 ms`). Expanding the decode mask to `Cores 0–2` (`7u`, prio 30, below Core 0 USB reaper prio 45) restored `dec_us = 7.2–7.7 ms` with `late=0`.
- **640×480 Weave Default (`g_deinterlace = 2`) & Widened Color-Killer Hysteresis (`norm < 0.08f || coh < 0.22f`):** Eliminated 240p vertical bob jitter and Color ↔ B/W flashing.
- **LK UART Check Retry & Clean `cpufreq` Guards (`s2_rf_switch.sh`, `n3_analog_launcher.sh`):** Added automatic retry + `350 ms` timeout on LK `dw $L1C_CHECK_ADDR` / `dw $CP_PATCH_ADDR1` so brief UART hiccups never silently skip Mute-Lock/CP staging, and guarded `scaling_min_freq`/`scaling_governor` writes with `[ -w ... ]` to suppress SELinux stderr noise.

## 12. Analog userspace update

### Scope and reproducibility

Tested on `e3t_zv300`, external version `01.00.09.00`, using the tethered
launcher and a stationary NTSC source on A1 (5865 MHz). All receive levels
below are device estimates. No calibrated attenuator or power meter was
available. The PC streaming sender and receiver and both packaged radio
hooks stayed unchanged. No vendor partition writes were needed.

The checkout lacked the daemon and decoder sources named by the notices.
The restored code uses the local N3 adaptations and the GPL-3.0-or-later
AnalG3N baseline at `a6c8616`. A rebuild of that starting point was
322,200 bytes versus 322,696 bytes for the old stripped daemon. The
offline comparison therefore uses the recovered source as its baseline.
The live measurements below identify which executable was tested.

Run `.\device\analog-sdr\build_userspace.ps1` from the repository with
NDK 26.1.10909125. Run `python -m pytest -q tests/test_analog_native.py`
with GCC or cc and a POSIX shell for the replay, gain controller and
launcher tests. The portable archive includes the build recipe and source.

### Decoder and replay

Adjacent frequency excursions with quiet neighbours and consistent net
phase are replaced with a pair that preserves their sum. This operates
before clipping. A 17-tap symmetric complex FIR at 15.36 MS/s has unit DC
gain, less than 1% amplitude deviation through 3.6 MHz and about −3.17 dB
at 6 MHz. The raw capture path filters I and Q before the scope discriminator.

In live mode the CP already performs FM discrimination and sends signed
phase increments. Userspace cannot recover original amplitude or remove
noise before that first discriminator. For noisy color video it integrates
the increments, filters the resulting unit phasors, then differentiates the
corrected phase. The adaptive switch uses the click rate and gain telemetry.
`set-channel-filter 1`, `0` or `auto` in `analog.cmd` overrides that switch
for the current process. The perf log reports the switch as `pf`.

Locked H edges must fall within 1 µs of prediction. The line grid is limited
to ±250 ppm and coasts for 2,000 missing lines. After two matching field
intervals the V gate is ±1.5 lines and missing VBI pulses leave the predicted
origin in place. Porch medians update the black reference with a 1/64 weight
inside a 30% sync-height gate. Lost rows can reuse same-parity history for
two frames. Weak visible rows are retained.

| Synthetic check | Recovered baseline | Updated decoder |
|---|---:|---:|
| Clean NTSC, fields / bar error / step x | 13 / 0.034 / 480.07 | 13 / 0.034 / 480.07 |
| Clean PAL, fields / bar error / step x | 10 / 0.021 / 480.01 | 10 / 0.021 / 480.01 |
| NTSC false origin or parity corrections, 25 fields | 4 | 0 |
| PAL false origin or parity corrections, 21 fields | 10 | 0 |

The 0.45 s burst case uses 20 dB simulated CNR and moves a broad pulse
train three lines every fourth field after acquisition. Corrections are
a proxy for field rolls. The tests also exercise 6 ms holes, motion, the
hold limit, a sustained H dropout, phase repair and the FIR response.
These results do not establish a 3 dB sensitivity improvement.

### Live measurements

The desktop Start button launched R5 without a warning dialog. The
launcher detached with all three standard streams redirected. It checks a
fresh run marker before accepting the log. A1 → R5 → A1 retuning worked.
Manual ANT2 and ANT3 reported −44 and −45 dB in one check. AUTO chose
ANT3 at −46 dB and ANT2 on a subsequent start. The renderer ignored a
legacy `ant=2` entry. The operator confirmed the picture and menu looked
correct.

| Metric | Before | Updated |
|---|---:|---:|
| Active bytes per 1920×1080 picture | ARGB8888 8,294,400 | NV12 3,110,400 |
| Median of logged blit intervals | 2.462 ms | 1.253 ms |
| Decode time per field | Old packaged daemon, two samples 7.810 and 7.922 ms | First soak, median 6.933 ms |

The instrumented ARGB renderer used the updated decoder for six intervals.
The display driver reported plane 4, `yuv420sp-8`, 1920×1080. The 2.67×
ratio describes active pixel bytes. The 2048-byte stride spans 3,317,760
bytes including padding. Each allocation has 3,346,432 bytes including
guard space. The two rendering threads split at a UV row boundary. Timing
includes scaling and OSD composition and excludes the display queue.
No power, temperature or glass-to-glass latency measurement was made.

The first AUTO soak ran for 300.87 s after warm-up, before GFSK pausing
and the final filter optimization. Signal readings ranged from −52 to
−43 dB. The 150 renderer intervals averaged 59.84 FPS (56.9–60.5),
with mean blit times of 1.224–1.635 ms per interval. The 140 decoder
intervals reported 6.832–7.157 ms per field, `clr=1`, `pf=0`, `late=0`,
`conc%=0`, `slips=0` and no increase in holes. Reacquisitions rose from
2 to 5. The driver drop and repeat totals grew by 310 and 354. These
counters and interval averages cannot certify every frame or rule out
brief freezes. Concealment is reported in whole percent.

With the filter forced on for a separate timing test, the initial SIMD
version took 11.032–11.152 ms per field. Vectorizing phase integration,
unrolling the FIR and tuning scheduling for Cortex-A55 reduced this to
9.419–9.608 ms over the last seven forced intervals at 60 FPS on the final daemon.
This exercises filter cost on the available signal. It does not simulate
the RF level at the receiver sensitivity limit.

The final AUTO soak used the packaged userspace binaries with GFSK paused
for 301.60 s after the forced-filter test. Device readings varied from
−67 to −35 dB. AUTO started on ANT2 and switched to ANT3. Of 151 renderer
intervals the mean was 59.31 FPS and the median was 59.9 FPS. The median
blit was 1.260 ms (1.223–1.646 ms). During the early loss of sync the
renderer reported 44.4, 37.6 and 34.2 FPS in successive intervals.
The decoder logged one slip and the reacquisition counter went from 2
to 9. Of 139 decoder intervals, 138 averaged under 10 ms per field.
The median was 6.602 ms and the interval with the slip reached 10.713 ms.
All intervals showed `late=0`, `conc%=0`, `clr=1`, `pf=0`, `ovr=0` and
`dup=0`. The hole counter stayed at 1. The driver drop and repeat counts
increased by 341 and 548. The renderer recovered to 60 FPS. The test
missed the continuous 60 FPS and decode-time targets during signal loss.

### Service recovery and fast gain

The device reported `dji.gfsk_agent_service=1` and
`init.svc.dji_gfsk_agent=running` before launch. The launcher requires
the tested model and firmware, at least one whole minute of uptime and
a running, enabled agent. It records ownership for the current boot,
pauses the service and verifies the state. The launcher and renderer
supervisor route exits through recovery. A live start produced `0/stopped`.
Stop restored `1/running`, cleared the marker and left `dji_glasses`
running with one `0x1c00` socket. RF emissions were not measured.

The source-only `N3_FAST_GAIN_BENCH` implementation requires both peers
and an explicit ADC full scale on the AP. It samples every 32nd I/Q
pair within each chunk (up to 8,192 samples, about 0.53 ms), requests
three indices down at 75% of full scale, then one index up after 16 ms
quiet and at 2 ms intervals. The controller checks readback and can
return control to userspace. The offline test uses an artificial full
scale of 2,048. The offline M7 build measured 21,976 bytes within the
24 KiB limit. The dB per index and actual attack time remain unmeasured.
The shipping daemon uses userspace AGC. The experimental AP binary is
excluded pending calibrated −20 and −80 dBm tests, recovery timing and
verification of zero USB errors and radio stalls.

---

## 13. DVR Architecture & Implementation Paths for N3 (`e3t_zv300`)

Research conducted across `OpenN3Display` (`v0.3.4`), `djAI`, `AnalG3N` (`7122be1`), `tinkerglass`, and `OpenDJI` identifies three viable DVR paths on DJI Goggles N3, as well as the current dormant state of the built-in daemon DVR engine.

### 13.1 Existing Dormant MJPEG-in-AVI Engine in `OpenN3Display`
`device/analog-sdr/s2_sdr_daemon_n3.c` already compiles and spawns a freestanding `640×360` MJPEG-in-AVI DVR worker (`sdr/dvr_mjpeg.h`), inherited from the `AnalG3N` `a6c8616` baseline, **but it is not wired to any UI trigger or indicator**:
- **Already active inside `s2_sdr_daemon`:**
  - `dvr_worker_main()` is spawned unconditionally at startup and listens on `/data/local/tmp/odji/analog.cmd` for `record-start`, `record-stop`, and `record-toggle` (guarded on `cur_mode == 1`).
  - `dvr_submit_video()` captures the `640×360` canvas after `shm3_commit()` into a 2-slot ring (`g_dvr_ring`), `dvr_open_clip()` probes `/mnt/media_rw/sdcard0/DCIM/AnalG3N`, `/sdcard/DCIM/AnalG3N`, `/mnt/media_rw/emulated/DCIM/AnalG3N`, and `/data/local/tmp/odji/dvr`, and `dvr_flush_clip()` appends an `idx1` seek table (`AVIIF_KEYFRAME`) and updates the AVI header with measured FPS.
  - Recording state is published in `analog.status` (`recording=0|1`) and `sdr_shm3_t.hud_meta` (`bit 10` = recording, `bits 11..23` = duration in seconds).
- **Four gaps preventing production use today:**
  1. **No user triggers or OSD readout:** `n3_analog_disp.c` has no Record row in its 11-row quick menu, no PC UI/CLI trigger, and does not read `shm->hud_meta` recording bits (while `s2_sdr_daemon_n3.c` only draws the `shm->ovl` top `REC MM:SS` pill when `hud_side == 0`, which defaults to `1`).
  2. **Scalar CPU encoder & Core 0 contention:** OpenN3Display's `sdr/dvr_mjpeg.h` uses scalar integer DCT (no `DVR_NEON`) and `dvr_worker_main()` runs at CFS `nice 4` without CPU pinning. On `djAI`, scalar/CFS dropped frames to `40 FPS`, whereas NEON + `SCHED_FIFO 5` pinned off Core 0 reached `51 FPS` (`~9 ms`/frame on G3). Note N3's 1.2 GHz A55 cores have ~33% less clock headroom than G3's 1.6 GHz cores (`analog-cpu-re.md` §6), so 60 FPS MJPEG must be benchmarked live against the 3 CVBS decode threads (`6.6–9.6 ms`, `mask 7u`) + NV12 blit (`1.25 ms`).
  3. **256 KiB JPEG buffer cap & missing `statfs` guard:** `DVR_JPEG_CAP` is `256 KiB` (`AnalG3N` `7122be1` bumped this to `1024 KiB` because high-entropy noisy analog frames overflow 256 KiB and get dropped), and `dvr_open_clip()` has no free-space reserve check before falling back to internal `/data` (`~490 MB` shared with DJI logs).
  4. **Premature `SIGTERM` on exit:** `n3_analog_launcher.sh` (`stop_daemons()`) writes `set-mode digital` and waits only `0.3 s` before `kill`, whereas `s2_sdr_daemon_n3.c` waits up to `600 ms` (`30 × 20 ms`) for `dvr_worker_main()` to flush `idx1` and close the AVI cleanly.

### 13.2 Comparison of DVR Implementation Options

| Path | Codec & Container | CPU / Storage Cost | Implementation Effort & Trade-offs |
|---|---|---|---|
| **A. Upgraded SW MJPEG-in-AVI** *(Recommended first step)* | `640×360` MJPEG `.avi` on `/mnt/media_rw/sdcard0/DCIM/OpenN3Display` | Medium-high A55 load (`~9+ ms`/frame); large `.avi` files; does **not** play in stock DJI Album without custom playback (`dvr_thumb.h` + `dvr_mjdec.h`) | **Low.** Zero `/vendor` writes. Port `djAI` `DVR_NEON` + `SYS_statfs` reserve (`256 MiB` SD / `200 MiB` `/data`) + `AnalG3N` `1 MiB` JPEG cap + `SCHED_FIFO 5` off Core 0 + `n3_analog_disp.c` 2-button menu/OSD + `n3_analog_launcher.sh` flush wait. Consider optional 30 FPS frame-skip if 60 FPS saturates 1.2 GHz cores. Verify SELinux `su` vs `dji_services` write access to `/mnt/media_rw/sdcard0/DCIM` on N3 first. |
| **B. Direct N3 Hardware H.264/HEVC (`vc8000e`)** | `1080p` or `640×480` H.264 `.mp4` / `.mov` | **Near-0% CPU**; **~8× smaller files**; natively playable in stock DJI Album | **High.** Tinkerglass's G3 `record.c` (`RecordManager` inside `dji_glasses` + `dji_media_server` + `movtime.c`) is **not** a drop-in while `dji_glasses` is stopped. OpenDJI confirmed N3 ships `OMX.dji.video_encoder.avc.vc8000e` (`libOmxVC8000Enc.so`), `libOmxFFmuxer.so`, and `libOmxRecorder.so`; `n3_analog_disp.c` already holds `1920×1080` NV12 ION buffers, so feeding `vc8000e` directly (or running inside `dji_glasses`) avoids software encoding. |
| **C. Tethered PC-Side (`live.mjpg` FIFO)** | MJPEG pipe over ADB → PC `.mp4` | Low device encoding I/O (only while USB-tethered) | **Low**, but unsuitable for untethered flight. |

Note on N3 hardware triggers and audio: N3 has **no speaker/audio jack** (only a piezo buzzer) and no dedicated physical `REC` button (`event0` exposes only `KEY_ENTER` + `KEY_BACK` while `dji_glasses` is stopped), so N3 DVR controls must operate via the 2-button on-screen menu, `OK` gestures, or the desktop app.

---

## 14. Cross-Repo Ecosystem Audit vs. OpenN3Display `v0.3.4` (`2026-12-10` to `2026-12-13`)

Comparing recent updates across **`OpenDJI`** (`#57`–`#66`), **`tinkerglass`** (`#133`, `#139`, `#145`, `#146`, `#148`), **`AnalG3N`** (`a6c8616`..`7122be1`, archived), **`djAI`** (`b66d746`..`82a186d`), **`OpenGoggles`** (`51010a7`..`938a80d`), and **`fuck-visor`** (`8ec6c49` v8) against `OpenN3Display` `v0.3.4`:

### 14.1 High-Value Candidates Applicable to N3
- **`AnalG3N` (`7122be1`) `HYBRID` YUV Pipeline (`sdr/cvbs/cvbs_yuv.c` + `sdr_scale_nv12.h`):** Outputs BT.709 YUV rows directly from CVBS, adds a 5-tap NEON temporal grain filter (`cvbs_grain_row`), and scales with a 4-tap Catmull-Rom NEON NV12 filter + OSD-stroke guard (`sn_osd_guard`). Because `n3_analog_disp.c` outputs `NV12` to `PLANE_VIDEO0` (currently via ARGB intermediate + 3× pixel/row duplication in `expand_nv12()`), porting this eliminates redundant color conversion and sharpens fine detail.
- **`djAI` (`b66d746`) 1-Click WinUSB Driver Setup (`wdi-simple.exe`):** Currently `src/openn3display/device.py` downloads and launches interactive `zadig-2.9.exe`, requiring users to navigate Zadig menus for `MI_04`. Bundling `wdi-simple.exe` (via MIT `capablerobot-usbregister`, LGPL-3.0 notice) makes `VID_2CA3&PID_0020&MI_04` setup a single elevated UAC action on Windows.
- **`OpenGoggles` (`40ad796`) Porch-Noise Color Killer:** Measures post-burst porch noise at `fsc` and gates color enable on `burst_amp / porch_noise_amp > 2.6` (off `< 1.7`), preventing false magenta/confetti color lock on weak or B/W cameras.
- **`tinkerglass` (PR #145, `f61ed1e` / `a397179`) On-Time-Lines Signal Gate (`view/video.h`):** Suppresses false "No video signal" drops when `>= 50%` of line syncs arrive on time (`hsync_on_time`) for 2 s (with a 1 s startup guard), even on over-deviating transmitters measuring `8–17%` FM noise.
- **`AnalG3N` (`a6c8616`) Live Telemetry & Saturation Menu Row:** Expose `fps`, `dec_us`, `conc_pct`, `fp16`, and `ant_active` in `write_analog_status_now()` and add a Color Saturation control in `n3_analog_disp.c` (`set-sat` is already accepted in `s2_sdr_daemon_n3.c:3970`).
- **`OpenDJI` (`analog-cpu-re.md` §§2, 5) Service CPU Reclamation & Guardrails:** Stopping `sys_perf_monitor` (`setprop ctl.stop sys_perf_log`, ~10% of 1 core + `/blackbox` writes) and testing `setprop dji.media_server 0` (frees Cores 1–2 while `dji_glasses` is stopped; must verify clean restore on exit). OpenDJI also warns never to issue live `route_control` (`00/89`, drops N3 RNDIS/ADB).

### 14.2 Bench-Gated Items & Items Already Covered / N3-Excluded
- **Bench-gated before shipping:**
  - **`fuck-visor` (`8ec6c49` v8):** Removing the 4 backwards `[1,1]/2` `shadd16` IF pre-filter instructions in `s2_cp_hook_n3.c` fixes `0.92×` color subcarrier attenuation at the cost of `-3.01 dB` pre-detection IF noise filtering (needs range A/B). Also adds a 2-slot `cp_q_t` CP queue, `g_fill_carry`, and `is_lap`.
  - **`OpenDJI` (`935b69d`, `cf924f2` `#62`/`#66`):** Proved `0x73340000..0x733bffff` (`512 KiB`, 4 subframes) has `0` changed bytes from stock L1C DMA on N3 (`za530_lite`), enabling `m7_cache.h` AP D-cache acceleration (`OpenN3Display` currently isolates its `816 KiB` ring at `0x73240000..0x7330bfff` via the `0x73068000` `0xc44b` stub; note `16 ms` `CMD_IQ_CAPTURE` at `0x731d8000` still crosses `HARQRAM0`).
  - **`OpenGoggles` (`2e4def9`):** 32-bin p2/p98 `auto-level` fast auto-exposure (~30–60 ms dark-to-bright recovery).
  - **`djAI` (`652bd76`):** Pre-write `/vendor` foreign-mod detection before `install_native_menu()`.
- **Already present in `OpenN3Display` `v0.3.4`:** AnalG3N v10 CVBS comb pipeline, `278528 B` NTSC field window, `USB_POOL_GET=0x000279df` N3 24 KiB USB TX pool (solving the N3 `POLLHUP` drop documented as open in archived `AnalG3N/findings/sdr/n3-stream-pollhup-diagnosis.md`), `OpenGoggles` frozen-scan guard/gain suppression, GFSK pause/restore, and menu cursor wrapping.
- **Not applicable to current N3 architecture:** `AnalG3N` `sv_race.h` OLED beam-racing (G3 100 Hz OLED only; N3 is 60 Hz LCD), `AnalG3N` `sdr/tg` AGPL radio port (G3 1600 addresses), and `dji_glasses`-resident mods (`mod_clip_poll`, PR #133, PR #148) unless N3 keeps `dji_glasses` running (§15).

---

## 15. Tinkerglass Comparison, Enforcing SELinux, and `dji_glasses` Lifecycle Trade-offs

### 15.1 Why Tinkerglass Achieves Lower Latency & Sharper Video (G3 vs. N3)
Keeping `dji_glasses` running is **not** why Tinkerglass has higher video quality or speed—both Tinkerglass (`screen.c`) and OpenN3Display (`n3_analog_disp.c`) render raw NV12 pixels directly to the exact same hardware display plane (**`PLANE_VIDEO0`**, plane 4, via `libduml_hal.so`), where `n3_analog_disp.c` already hits `~59.8 FPS` at `1.25 ms` median blit. Tinkerglass's advantages come instead from:
1. **G3 hardware advantages not present on N3:** Dual **100 Hz OLED** panels enabling `pace.h` beam-racing (`~27 ms` glass-to-glass latency; N3 uses a 60 Hz LCD), **4 active RX chains** (`mrc4.c` across `RXDFE0..3` vs. N3's **2 chains** `RXDFE2/3`), and **`1600 MHz`** A55 clocks (`eagle2`) vs. **`1200 MHz`** on `e3t` (`analog-cpu-re.md` §6).
2. **Portable software differences we *can* adopt without `dji_glasses`:** 4-tap Catmull-Rom bicubic YUV scaling + temporal grain filtering (`picture.c` / `AnalG3N` `cvbs_yuv.c` + `sdr_scale_nv12.h`) replacing `n3_analog_disp.c`'s 3× pixel/line duplication, 20 MHz (`bw=5`) + `fastgain` (`N3_FAST_GAIN_BENCH` already prototyped), and PR #145 `on_time` signal detection.

### 15.2 Enforcing SELinux vs. Keeping `dji_glasses` Running for 5D Keys
On N3 (`01.00.0900`), SELinux stays **Enforcing** (`setenforce 0` is blocked by `neverallow` in `precompiled_sepolicy`, and G3's `/dev/mem` `0x17b6648` address is specific to G3 kernels and must never be probed/written blindly on N3). However, disabling SELinux is **not required** to run `dji_glasses` during Analog:
- `dji_glasses` (`u:r:dji_services:s0`) cannot `LD_PRELOAD` `.so` files from `/data/`, **but can `LD_PRELOAD` `.so` files placed flat in `/vendor/`** (the same two-domain `dji_services` `/vendor` staging path already used by `mod_n3_menu.so` / `/vendor/odji_*`).
- Because `EVIOCGRAB` is denied on N3, OpenDJI's `mod_input_guard` pattern (`EwBspKeyEventProcess` / `EwBspTouchEventProcess` GOT/PLT interposition via `dlsym(RTLD_NEXT, ...)`, requiring zero executable code patching) allows `dji_glasses` to keep forwarding OMC 5D joystick directions onto `/dev/input/event3` (`UP/DOWN/LEFT/RIGHT`) without driving hidden stock DJI menus while an `overlay-on` marker is present.

### 15.3 Trade-off Summary: Stopping `dji_glasses` vs. Keeping `dji_glasses` Active on N3

| Dimension | Stop `dji_glasses` *(Current OpenN3Display)* | Keep `dji_glasses` Running *(Tinkerglass / OpenDJI Pattern)* |
|---|---|---|
| **Tethered `/vendor` writes** | **Zero `/vendor` writes** (`/data/dji/analog/` only) | Requires `/vendor/` `LD_PRELOAD` `.so` mods (`mod_input_guard`, `GRAP0` hide, `mod_clip_poll`) |
| **5D Joystick Controls** | `event0` GPIO only (**2 buttons: `OK` / `BACK`**); `event3` stops | **Full 5D (`UP/DOWN/LEFT/RIGHT/OK/BACK`)** via `omc_keys` (`event3`) |
| **CPU Contention (`1.2 GHz` A55)** | Core 3 dedicated to `n3_analog_disp`; no UI/media overhead | `dji_glasses` shares Core 3; `bgRecTask` clip polling burns up to **62% of 1 core** on N3 unless `mod_clip_poll` / `dji.media_server=0` is applied |
| **Overlays, Album & HW DVR** | Standalone OSD/menu; requires own SW/OMX DVR | Enables native `GRAP0` overlays, Album pause, and stock `RecordManager` (`vc8000e`) DVR path |
| **Display & Firmware Risk** | Immune to stock O4 "No Signal"/sleep screens covering `VIDEO0`; independent of UI symbols during flight | Must suppress stock UI banners/sleep timers on `GRAP0` and maintain `libew_gls` / `libMediaRecorderClient` hook offsets |

## 16. Step A sign-off

With the VTX powered on, the N3 on `3cdf8bf` locked A1 at −32 dB and
100% H-sync. The 602.1-second soak averaged 59.88 FPS. All 301 renderer
windows reported 100% H-sync. All 281 decoder windows reported 0%
concealment. The daemon logged zero site-5 errors, USB stream errors,
and watchdog resets. Median renderer blit was 2.091 ms and median decode
was 6.598 ms per field.

Three renderer windows measured −61, −62, and −61 dB, below the requested
−60 dB floor. The decoder logged two slips and one interval with a late
field. The automatic O4 stability check also saw a transient socket loss.
Subsequent checks confirmed a running stock UI, exactly one `0x1c00`
socket, and a successful RNDIS ping. The operator accepted these
observations and signed off Step A before Phase 2.

## 17. Phase 2 tethered measurements

The renderer advertises planar YUV support on startup. The daemon uses
the existing ARGB Quality mode by default. `set-preset 1` in
`/data/local/tmp/odji/analog.cmd` enables HYBRID for a compatible renderer,
and `set-preset 0` returns to Quality. The on-goggles saturation row
persists a 30–120% setting in ten-point increments. The decoder reports
accepted line timing as `hsync_on_time`, separate from the renderer's
concealment-based H-sync score.

| Tethered A1 mode | Post-commit blit (`scale_us`) | Total scaler CPU (`work_us`) | Median renderer FPS |
|---|---:|---:|---:|
| Quality (`4:3`, default) | `2.07–2.35 ms` | — | `59.9–60.0` |
| HYBRID, first visual test | `20.906 ms` | — | `47.6` |
| HYBRID, initial signed NEON | `16.700 ms` (`16.63 ms`) | — | `59.4` |
| HYBRID (`4:3`, NEON 4-tap H + 2-tap V + `rows_ready` + 3-core tail) | `2.74–2.89 ms` (`2.68–2.82 ms`) | `~8.94–9.02 ms` | `59.9` |
| HYBRID (`16:9`, 3× NEON H + 2-tap V + `rows_ready` + 3-core tail) | **`2.49–2.54 ms` (`2.43–2.48 ms`)** | `~7.27–7.33 ms` | `59.9–60.0` |

In the initial Phase 2 build (`n3_scale_yuv.h`), signed `veor` NEON math, 4-tap vertical Catmull-Rom across 1,620 output rows, an `8.5 ms` scalar OSD row scan (`Scale_bench` `16.514 ms` bright vs `7.989 ms` dark), and single-shot post-commit rendering pushed HYBRID to `16.700 ms` (`~116` CPU ticks/s).

Replacing `n3_scale_yuv.h` with unsigned NEON arithmetic (exact 3× `vst3q_u8` Catmull-Rom in 16:9, unsigned `vqtbl1q_u8` in 4:3, NEON stroke-detecting OSD guard, 2-tap bilinear vertical Y + bilinear Chroma fitting inside a `7.68 KB` L1 ring, and dual-parity `yuv_geom[2]` setup) cut full-frame single-thread N3 CPU time to `6.84 ms` (16:9) / `7.92 ms` (4:3). Pairing that with `shm->build_slot` `rows_ready` strip pre-staging during decode (`try_prestage_yuv()`) and a balanced 3-core post-commit tail split cut HYBRID latency to **`2.43–2.48 ms` post-commit (`2.49–2.54 ms` total blit, ~`55` CPU ticks/s) in `16:9`** and **`2.68–2.82 ms` post-commit (`2.74–2.89 ms` total blit, ~`68` CPU ticks/s) in `4:3`**, at `59.9–60.0 FPS`, `0` late fields, and `0%` concealment (`dec_us=6.73–6.81 ms`, `-33 to -30 dB` on `A1`, `100%` H-sync).

`Quality` remains the default preset (`22` CPU ticks/s); `set-preset 1` enables `HYBRID` (`set-preset 0` reverts). PAL and NTSC replay tests covered YUV output and monochrome input with subcarrier interference, `test_n3_scale_yuv.c` verified ARM64 NEON + host scalar bit-identical strip-vs-full scaling, `4:3` pillars, `FIELD` parity, and OSD stroke preservation (`104` pytest checks passed, `0` skipped). Live monochrome and untethered `Settings > Analog` visual checks remain to be run.

## 18. Phase 3 bench and live measurements (CPU reclamation, 20 MHz `bw=5`, `auto-level`, and M7 hook audit)

With `Arm.GnuArmEmbeddedToolchain` (`arm-none-eabi-gcc 14.2.1`) and NDK Clang (`aarch64-linux-android28-clang`) on a live 25 mW NTSC VTX (`A1 5865 MHz`, `-34 to -29 dB` RSSI) attached to DJI Goggles N3 (`e3t_zv300`, fw `01.00.0900`):

1. **Service CPU Reclamation (`device/analog-sdr/n3_analog_launcher.sh`):**
   - Added boot-ID-guarded `bg_services_pause()` / `bg_services_restore()` (`PERF_MARK`, `MEDIA_MARK`, opt-out `N3_KEEP_PERF=1` / `N3_KEEP_MEDIA=1`) pausing `sys_perf_log` (`ctl.stop`/`ctl.start`) and `dji.media_server` (`0`/`1`) alongside `dji.gfsk_agent_service`.
   - Verified clean pause (`perf=stopped media=stopped/0 gfsk=stopped`) during Analog and clean restoration back to stock O4 (`perf=running media=running/1 gfsk=running`, `0x1c00 = 1`, markers removed) on `stop`.
   - With `sys_perf_log` and `dji_media_server` paused on `A1 5865 MHz`, **HYBRID post-commit blit latency dropped from `2.43–2.82 ms` (`~7.29–8.94 ms` `work_us` in Phase 2) to `0.86–0.87 ms` (`6.72–6.80 ms` `work_us`)** at **`59.9–60.0 FPS`**, `dec_us = 6.48–6.60 ms`, `0` late fields, `0%` concealment, and `Quality` improved to `2.08–2.11 ms` blit at `60.0 FPS`.
2. **20 MHz Channel Bandwidth Runtime Toggle (`set-bw 4|5` in `device/analog-sdr/s2_sdr_daemon_n3.c`):**
   - Parameterized `set_bw4_clean()` / `n3_tune_and_clock()` (`4 ↔ 5` slot transition) behind `g_rf_bw` (`4u` = 10 MHz default) and `analog.cmd` `set-bw 4|5`.
   - Live switch on `A1 5865 MHz` (`bw=4 → bw=5`, `HYBRID`) held **`59.9–60.5 FPS`, `100%` H-sync, `dec_us = 6.51–6.57 ms`, `0` late, `0%` conc, `0` slips, `0` holes, `m7lag_us = 500–1250 µs`**, and `burst% = 35–40%`.
3. **OpenGoggles (`2e4def9`) 32-Bin p2/p98 `auto-level` (`device/analog-sdr/sdr/cvbs/*`, `s2_sdr_daemon_n3.c`):**
   - Added slice-private `ae_hist[32]` active-luma binning in `cvbs_render.inc` and `ae_finalize()` asymmetric IIR stretch (`p2`/`p98`, `[0.75, 2.50]` gain clamp, `< 24/255` flat-frame hold, `>= 240/255` passthrough) controlled via `set-auto-level 0|1` / `auto_level=` (`0` default).
   - Synthetic `test_cvbs.c` replay verified low-contrast lift (`0.25..0.55` stretched cleanly under `-O3` after replacing `m_zero` strict-aliasing stack zeroing with typed `uint32_t` loops) and full-contrast passthrough (`g=1.00`). Live A1 cost was `~50–100 µs` (`dec_us = 6.55–6.66 ms` at `59.9–60.0 FPS`, `0%` conc).
4. **M7 Firmware Bench A/B Results (`s2_cp_hook_n3.c`, `s2_ap_hook.c`, `m7_cache.h`):**
   - **`s2_cp_hook_n3.c` `shadd16` (`[1,1]/2` IF pre-filter) bypass (`-DCP_NO_IF_LPF`, `6,745 B` vs `6,825 B`):** At `bw=4`, `burst%` rose from `36–40%` to `41–42%` (`60.0 FPS`, `100%` H-sync, `0%` conc, `clk=0`). However, switching to `bw=5` (20 MHz) caused complete sync loss (`hsync=0%`, `27.2 FPS`) at `-30 dB` due to unattenuated wideband IF noise/aliasing — proving `[1,1]/2` `shadd16` **must remain enabled by default** (`#ifndef CP_NO_IF_LPF`).
   - **`N3_FAST_GAIN_BENCH` (`N3_ADC_FULL_SCALE=2047`):** Compiled and bench-tested on live `A1 5865 MHz` (`s2_ap_hook_fast.bin` `21,487 B` + `s2_sdr_daemon_fast` `351,216 B`). In-frame SPI gain updates inside `run_iq_stream_raw()` increased `m7lag_us` from `500–1250 µs` to **`2,750–6,750 µs`**, generating **`7–8` RXDMA holes/sec (`holes=8 → 93`), `5–8%` concealment, `ovr=3`, and `11` sync slips in `bw=5`**, compared to `0` holes / `0%` concealment / `0` slips with slow closed-loop RFIC AGC. `N3_FAST_GAIN_BENCH` therefore remains **disabled** in shipped builds.
   - **`OpenDJI` `m7_cache.h` (`0x73340000` 512 KiB AP D-cache window):** Superseded on N3 by CP 624 MHz DSP offload (`cp=1`), where CP already caches SHARERAM via `MPU R10/R11` and burst-writes WT into `0x61180000` (`R12`) over the full `1,310,720 B` DMA ring (`m7lag_us = 0.5–1.25 ms`); shrinking the ring to `491 KiB` would hurt overrun margin with zero speedup.

## 19. Phase 4 bench and live measurements (Analog MJPEG-in-AVI DVR & live monochrome)

With Phase 4 deployed to `/data/dji/analog/*` and `/vendor/odji_*` on DJI Goggles N3 (`e3t_zv300`, fw `01.00.0900`) and live `25 mW` NTSC VTX (`A1 5865 MHz`, `-41 to -31 dB` RSSI):

1. **ARM64 `DVR_NEON` Bit-Identity (`device/analog-sdr/sdr/dvr_mjpeg.h`, `test_dvr_mjpeg.c`):**
   - Cross-compiled `test_dvr_mjpeg.c` for AArch64 (`-O3 -mcpu=cortex-a55`) with NEON enabled vs `-DDVR_NO_NEON` scalar and ran both binaries on N3 Cortex-A55 silicon: both exited `0` producing exact `7,817`-byte `640×360` JPEGs.
   - Live `.avi` header inspection caught and fixed `LIST hdrl` (`204 → 192`) and `LIST strl` (`128 → 116`) RIFF payload sizes overlapping `JUNK` at byte `212` (`test_dvr_mjpeg.c` now asserts strict chunk boundaries `hdrl→212`, `strl→212`, `JUNK→228`).
2. **Live Monochrome Mode (`set-vmode fast`, `7.68 MSPS` B/W on `A1 5865 MHz`):**
   - Switching `QUALITY` → `set-vmode fast` → `set-vmode quality` held **`59.9–60.6 FPS`** OLED output (`blit_us = 2,064–2,078 µs`), **`hsync_on_time = 100%`**, `0%` concealment, `0` sync slips, and halved `dec_us` from **`6,396 µs` (`burst%=48%`, `L=976206`) to `3,292–3,306 µs` (`burst%=25–33%`, `L=488102`)**.
3. **Zero-Stall Async DVR Benchmark (`QUALITY` vs `HYBRID` on `/data/local/tmp/odji/dvr`):**
   - Initial synchronous `cvbs_blit_640x360()` (`double` scaling inside `demod_worker`) + `SCHED_FIFO 5` on `dvr_worker_main()` dropped live OLED FPS to **`29.8–30.8 FPS`** (`ren_us = 16.25 ms`) in `QUALITY` and **`40.2–40.4 FPS`** (`scale_us = 18.39 ms`) in `HYBRID`.
   - Offloading raw SHM3 row copy (`dvr_submit_shm_video()`) + integer fixed-point LUT scaling (`dvr_compose_canvas()`) to `dvr_worker_main()` (`Core 1–3`, CFS `nice +10`) restored full zero-stall live performance during recording:
     - **`QUALITY` (`4:3`) while recording (`N3_0001.avi`, `469` frames, `11,348,138 B`):** OLED **`59.9 FPS`**, `hsync = 100%` (`hsync_on_time = 98%`), `dec_us = 6.37–6.45 ms`, `ren_us = 1.01–1.10 ms`, `blit_us = 2.06–2.12 ms`, `0` late, `0%` conc, `0` slips.
     - **`HYBRID` (`4:3`) while recording (`N3_0002.avi`, `380` frames, `7,208,906 B`):** OLED **`59.4–60.0 FPS`**, `hsync = 100%` (`hsync_on_time = 100%`), `dec_us = 6.46–6.62 ms`, `ren_us = 0.40–0.44 ms`, `scale_us = 2.89–2.99 ms` (`work_us = 8.78–8.82 ms`), `0` late, `0%` conc, `0` slips, followed by clean graceful flush on `n3_analog_launcher.sh stop`.
   - **End-to-End CLI + Strict RIFF/AVI Verification (`openn3display.cli analog-dvr`):** `analog-start --band A --ch 1` → `analog-dvr start` → `stop` → `list` → `pull` pulled a `10,267,902`-byte `.avi` (`LIST hdrl` @ `12` (`192`), `JUNK` @ `212` (`8`), `LIST movi` @ `228` (`10,262,874`), `idx1` @ `10,263,110` (`4,784`), `299` verified `FFD8..FFD9` `640×360` MJPEG frames at `44.00 FPS`); test clips removed leaving `/data` at `466M` free (`5%` used).



## 20. N3 01.00.09.00 inspection and design (2026-12-13)

Read-only inspection of 987654321ABCDEF reported e3t_zv300, one
`@/duss/mb/0x1c00`, a read-only vendor mount and a preinstalled menu.
The shell reported `u:r:su:s0`. getenforce and the menu process's fd
directory returned permission denied. /proc/bus/input/devices lists
gpio_keys on event0 and omc_keys on event3. Only emulated was mounted
under /mnt/media_rw at inspection. /data had 456 MiB available. Local
cali and cali_raw1 backup SHA-256 prefixes matched e274ce10a49f and
0a0f834062fd. No modem or system changes are needed for this work.

NDK llvm-readelf, llvm-nm and llvm-objdump on the pulled /system/bin
and /system/lib64 files showed the following.

* libew_gls.so has AArch64 JUMP_SLOT entries at 0x63284a8 and
  0x63284b8. EwBspKeyEventProcess (0x6168b70) takes four arguments,
  EwBspTouchEventProcess (0x6168c90) takes **five** including x4.
  libewplatform_unity.so exports EwBspGetKeyCommand and EwBspGetTouchEvent.
  Zero means a dequeued event. Drain during suppression and forward
  untouched outside the session. No text patch or evdev grab is needed.
* /system/etc/gui/zv90x_gui_disp.json selects LCDC, DSI, ARGB8_I32,
  GRAP0, blend order 2, global alpha disabled, value 255. The N3
  fb_disp_get_plane_name probe returned VIDEO0=4, GRAP0=5, GRAP1=6.
  libdisp_eng.so calls duss_hal_display_plane_blending_set through
  its PLT at 0x55bc with a 24-byte blend record. Preserve the actual
  stock record, override global alpha only for GRAP0 and restore on
  release. ds_set_lcd_power and ds_set_lcd_brightness call the HAL with
  port 0x1b and value at +8. Physical dimming still needs a screen test.
* libapp_util.so RecordManager::bgRecTask at 0x19c2f0 loads words
  0x10,1 from 0x1241d0 and calls media_recorder_get_param at 0x19c558
  via PLT (libMediaRecorderClient.so export 0xb170). At 0x19c6f8
  ordinary nonzero results skip path consumption and the loop sleeps
  one second. Only this query should be suppressed. No usb0bulk string
  was found in dji_glasses or libapp_util.so. That cannot rule out
  indirect IPC. Require GFSK stopped before guarded RF setup. The
  existing RF script stops the SDR agent and restarts it after enumeration.
* B2 has RecordManager::startRecord/stopRecord at 0x19d860/0x19daa0
  and mInstance. No exact Record_Control or DJI_Recording export was
  identified. recorder_cfg.json references the LCDC MDC channel and
  container_muxer.mp4. Stock logs showed Graph11 LCDC writeback and
  Graph1 OMXVC8000Enc 1920x1080 activity. Keeping that graph would
  conflict with the current media-server pause and gives no verified
  clean Analog source. libOmxRecorder.so and libOmxFFmuxer.so were
  inspected alongside dji_media_server. The latter mux component
  advertises OMX.dji.container_muxer.ffmuxer.
* B1 worked in a standalone su probe with the media server paused.
  duss_hal_initialize before OMX_Init was required for ION allocation.
  libOmxVC8000Enc.so accepted OMX.dji.video_encoder.avc.vc8000e,
  version 1.0, port size 112. Input 0 was NV12 (0x15), 1920x1080,
  stride 2048, 3317760 bytes. Output 1 was AVC (7). At 60 << 16,
  four synthetic inputs produced 404, 67, 67 and 66 bytes. The first
  output started 00 00 00 01 65, flags 0x70, timestamp 16667. SPS/PPS
  were in **extra data** type 0x7f000001 (39 payload bytes), outside
  nFilledLen. The server returned to running and socket count to one.
  /dev/hx280 and /dev/vc8000ej_pm exist. No /dev/vc8000e was found.

Choose B1 with bounded buffers and an independent encoder process to
isolate blocking driver calls, storage latency and encoder failure from
VIDEO0 recycling. Use a small AVC MP4 writer and measured timestamps.
Retain AVI for fallback and provide in-Analog AVI replay independently
of Album indexing. No physical Album support is inferred from MP4 syntax.

### 20.1 Uncommitted Guarded-Mode Live Test Findings (2026-12-13)
- Initial uncommitted live testing of guarded mode (`n3_guard.h` + `analog.py` `_change_menu()`) revealed three bugs that must be resolved before guarded mode is enabled by default:
  1. `_change_menu()` launched `n3_menu_supervisor.sh`, its `helper`, and `LD_PRELOAD=/vendor/mod_n3_menu.so /system/bin/dji_glasses -g -f` concurrently, leaving two `dji_glasses` processes (`n3_menu.log`: `N3 guard readyN3 guard ready`) fighting over plane 5 and `/data/local/tmp/odji/analog-ack`.
  2. When `s2_sdr_daemon` hit `site=5` (`0xe0000005`, `ANT2 scores=4052,2476`) while `dji_glasses` remained alive, `s2_sdr_daemon` triggered a mid-session `s2_rf_switch.sh` Sparrow2 USB reset — dropping `2ca3:1020` while DJI's system stack was active, spawning `cp/l1c/dsp_crash_store` collectors and triggering a `ddr_trace_0` (`SW AP Panic`) kernel reboot alongside `UI guard lost; returning to O4`.
  3. On abnormal exit, `sys_perf_log.saved` stayed behind in `/data/local/tmp/odji/` (`stop_daemons()` no longer called `gfsk_restore; bg_services_restore`). See [AGENT_KT.md](AGENT_KT.md) §4 for the required guard/reset isolation rules.

### 20.2 Guarded-mode site=5 root cause and fix (2026-12-13)
- **`site=5` at stream start is not caused by `dji_glasses`.** Legacy sessions (UI stopped) hit it too; there the daemon's in-session Sparrow2 reset-and-retry hides it ("Analog RF auto-recovered!"). In guarded mode that reset is now refused while `0x1c00` is bound (AGENT_KT rule 6), so the session ended instead.
- **A live `dji_glasses` does not disturb an established stream.** Starting it 60 s into a legacy session (with `dji_sdrs_agent` running) left the stream at 60 fps, `hsync=100%`, with no `site=5` for the next 25 s.
- **`0x09a4` is stock traffic.** DJI's own Sparrow2 UART capture (`/blackbox/flight*/sdrs/SDRUART-*.log`, written by `dji_sdrs_agent`; much more useful than `lk-uart.log`, which only covers RF setup) shows the guarded failure as sender `0x1C` (dji_glasses) issuing cmdset `0x09` cmd `0xa4`, routed to the CP (`local_cmd_get_cb_from_list find fail, cmdid: 0x45`), then `L1C assert errcode0=0x232 errcode1=0x2123` about 3 s later. The stock image logs the same `0x09a4` every session without harm, and a failed legacy attempt showed `site=5` with neither line. Treat the assert as a consequence of the failing stream, not the cause (§20.3 identifies it as the L1C message-backlog check and finds the real trigger).
- **Fix:** a guarded session now starts exactly like a legacy one: UI stopped → RF setup → daemon + renderer. `attach_guard_async` (holding the recovery lock) waits until `analog.status` `frames=` has advanced for 4 consecutive seconds, then restarts `dji_glasses` with the menu once and enters the guard. `n3_analog_disp` becomes guarded only once `analog-on` and `analog-ack` match (no `N3_GUARDED` environment variable). If the stream never becomes healthy within 45 s, the session simply stays legacy.
- **Verified 2026-12-13 20:18–20:21, A1:** 3 startup `site=5` lines while the UI was down, recovered; UI and guard attached about 12 s after start; then 1.5+ min at 59.9 fps, `hsync=100%`, lease/ack 0–1 s old, no further `site=5`. Stop restored stock RF, all services and the UI.
- **Menu sessions need the renderer tracked by pid.** They run `/vendor/odji_n3_analog_disp`, whose 15-character process name never matches `pgrep -x n3_analog_disp`, so the attach concluded the session had ended. The launcher now records `disp.pid` and checks it with `kill -0`. The health wait also has no time limit now, and it holds no lock, so a stop is never delayed (one menu session needed five Sparrow2 resets, about 3 min).
- **The 5D joystick is a uinput device owned by `dji_glasses`.** `event1` (`ext_touch`), `event2` (`ext_key`) and `event3` (`omc_keys`, the 5D joystick) are recreated on every UI start; only `event0` (`gpio_keys`: OK/Back) is physical. The renderer now retries missing input nodes every second, drops nodes that read `ENODEV`, and reopens `event1..3` when the guard attaches. **Verified 2026-12-13 21:4x from Settings > Analog:** 39 joystick presses received on `event3` (up/down/left/right), no `site=5`, and a clean exit to O4.
- **Still open (resolved in §20.3):** a `site=5` later in a guarded session ends it (the reset stays refused). Some sessions also loop on `site=5` → reset → `site=5` with the UI down (seen once, 20:12); that radio instability predates guarded mode.
- **Never `cp` the `/blackbox` sdrs logs into `/data`:** each `S2Whole-*.log` is about 100 MB and `/data` is 488 MB. Stream single files with `adb exec-out cat`.

### 20.3 Startup `site=5` root cause: slot-hold re-applied mid slot switch (2026-12-14)
- **Symptom.** About half of all starts (worse after many Sparrow2 resets since a power cycle) hit `site=5` (`rxdfe_arm_dma_wait`, `0xe0000005`) right after the first `[div] 4ms blitz` (stale `scores=4052`), then 1–4 Sparrow2 resets (up to ~3 min). In guarded mode the same failure later in a session ended it.
- **What fails.** The L1C assert `errcode0=0x232 errcode1=0x2123` (L1C `0x37884`) is a producer/consumer backlog check on the L1C `0xc001` message queue: counters at L1C `0x200070a0` (AP `0x712070a0`; `+2` produced, `+4` consumed, u16) and `assert` when `produced - consumed > 100`. The producer (`0xbc8e`, `msg_alloc(1, 22, 0xc001)` → queue 10) runs at ~2 msgs/ms from boot. In a bad boot the consumer task (`0x446ac` loop) stops for good: the backlog jumps to 197, the message pool at `0x71248000` fills (108 records `0xffff001f,0x0000c001`), and RXDFE DMA never arms again. The blitz probe only exposes it.
- **When.** Logging produced−consumed after every daemon command showed the lag at 0 through `CMD_SET_BW`/`CMD_TUNE_5G`, still 0 right after the daemon re-wrote the slot-hold word `0x73029db0` (`0x7320e040`), and 40 → 197 within 20 ms of it, in every bad boot. Releasing and re-holding again does not revive the consumer.
- **Why.** With the hold released L1C2 switches slots on its own 480 ms schedule (`0x73029dae`: `ldrb r1,[r4,#13]` vs a time-derived slot index, `beq` = no switch). `n3_tune_and_clock` released the hold, tuned, toggled bw 5→4 and finally re-tuned to the **same** channel, which returns at once (`ms=0`, no switch); the re-hold then landed at a random point of the schedule, sometimes in the middle of a switch. The AP hook's `tune_5g_sync` re-holds safely only because it does so 35 ms after `CUR_NF` reaches a *new* channel, and it skips its own re-hold when it finds the hold already released.
- **Fix (`s2_sdr_daemon_n3.c` `n3_tune_and_clock`).** Release the hold, write `g_rf_bw`, hop to a neighbour channel (`nf±1`) and back, and re-apply the hold only straight after a tune that reported a real switch (`status=0`, `cur==nf`, lock `ms>0`; up to 3 hops). The fine-tune and `set-nf` paths use the same helper. The bw 5→4 toggle is gone: while released, L1C can latch the transient bw. Leaving all hold handling to the hook (no outer release) also stopped the stalls (6/6, 8/8 boots), but then live retunes after a bw change never lock (`st=0003`, `ms=800`), so the daemon keeps the release.
- **Verified 2026-12-14, A1, VTX at 5865 MHz:** before the fix 9 of 16 starts needed 1–4 resets (runs 115–118, 124–135); without the stray re-hold 0 resets in 22 instrumented starts across three variants of the fix (`produced == consumed` after every tune), then 8 of 8 clean starts on the final build: no `site=5`, video at `hsync=100%` 30–42 s after `analog-start` (BootROM/LK staging included), and live retunes to R1/A2 and back still move the LO (-88 dB off-channel).
- **Menu path verified 2026-12-14 after `analog-install-menu`:** `/vendor/odji_s2_sdr_daemon` and the other four `/vendor` files match the commit hashes, and `/vendor` is back to `ro`. A session started from Settings > Analog showed a picture with no `site=5` and no resets (daemon perf 60 fps, `hsync=100%`). Exit to O4 from the quick menu was clean: the daemon refused the RF revert while `dji_glasses` was bound, the supervisor stopped the UI, the revert succeeded, and the UI came back on stock `STOCK_DIGITAL`. `hidepid` hides the process, so that the `/vendor` daemon (not the `/data` copy) ran is inferred from the launcher's `CUR_CTX` dispatch, not observed.
- **A first false alarm.** Early runs of one fix variant looked video-less although the radio was clean (`produced == consumed`). After the VTX was checked, all variants showed video again. Confirm the VTX before blaming a variant that has no resets.
- **Still open: start time.** Clean starts take 30–42 s to video, not the ~15 s hoped for. Most of that is BootROM/LK staging and the first tune, which this fix does not change. Where the time goes has not been profiled.
- **Still open: renderer fps in a guarded menu session.** In the menu session above, the renderer's `shm3` line reported ~48 fps with `scale_us` ~14 ms, while the daemon decoded at 60 fps. Those lines may have been logged with the quick menu open; this was not investigated.
- **Not yet re-tested on the final build:** a long guarded session and a long DVR recording.
- **Still open: live 20 MHz (`set-bw 5`) switches.** A bw change still stalls the consumer about 1 switch in 3–5, with either sequence; the old one stayed stuck (backlog 197, no `site=5`, no video), the new one ends in `site=5` and a daemon reset. A 120 ms settle before the re-hold did not help. Startup at the default 10 MHz is unaffected (`set-bw 4` from the renderer is a no-op).
- **Tools that made this tractable:** `readmem 712070a0 8` on `analog.cmd` reads the queue counters live; DJI's own `/blackbox/flight*/sdrs/SDRUART-*.log` shows the L1C assert; the L1C TCM can only be read from LK (`dw 0x71000000 0x80000` over the 921600-baud UART, ~35 s), never from the AP hook (bus fault).

