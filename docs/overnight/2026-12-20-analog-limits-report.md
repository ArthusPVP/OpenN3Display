# Overnight Analog Limits Report (2026-12-20, offline PC-only)

> **Branch:** `overnight/analog-limits-2026-12-20` (branched from `origin/main` `2fa8927`, v0.5.0)
> **Hardware touched:** **NONE** (strictly offline; zero `adb`, `fastboot`, `s2_usb3_ctl`, or `die_probe` commands run).
> **Evidence labels:** Every figure below is tagged **[measured-offline]**, **[modelled]**, **[from-docs]**, or **[unverified]**.

---

## 1. TL;DR

*(Running report — to be finalised after all four goals, overnight builds, and final test suite complete.)*

---

## 2. Ranked Findings Table

*(Populated as each goal completes.)*

**Goal 1 (20 MHz feed):**

| # | Finding | Evidence | Verdict |
|---|---|---|---|
| G1-1 | The second cause inside a request is the 25-tick yield: it lands ~9 µs before the 1.033 ms snap, ~4 losses/s at every request length | [modelled], fitted to §34.7 (rms 0.86/s) | Fixed by the opt-in v2 rules: 0 losses/s pipelined, 0–1.6/s unpipelined |
| G1-2 | The per-request start lag explains the x1 → x8 halving. L2 pipelining (§36) already halved it | [modelled] + [from-docs] | v2 moves the gain sweep into the request |
| G1-3 | A wait for a free TX slot can make the 20 MHz reader lap silently | code reading [measured-offline] | v2 rule 5. The shipped loop keeps the exposure |
| G1-4 | Pair averaging at 20 MHz cuts clicks at 6 dB from 1,694 to 319 for +1.25 cycles per output | [measured-offline] + [modelled] | (B): CP ITCM has 8 B free |
| G1-5 | DC fit at x2 needs no CP change. Blocked by `DCF_LEAN_LAG` and the added lag | [measured-offline] code + [modelled] | (B) after v2 |
| G1-6 | DUAL at 20 MHz: clean format fits the CP budget, duplicated format cannot fit the ring | [modelled] | (B) / (C) |
| G1-7 | No proven-free memory for a bigger 20 MHz ring | [from-docs] | (C) until the read-only scans in §9 |


---

## 3. Per-Goal Investigations

### 3.1 Goal 3 — Glass-to-Glass Latency
*(In progress.)*

### 3.2 Goal 1 — Continuous 20 MHz (30.72 MSPS) Feed

Commits on this branch: `39a2586` linker guard, `cba9ef6` gain sweep in pieces, `f1bb662` opt-in v2 read-loop rules, `bd70bb7` ring model, `81883d4` pair-average CP kernel prototype, `c993686` rate-class note, `0bd5b6c` v2 re-poll after a TX-full wait.

#### 1.1 The second cause inside a request (§34.7)

**Model.** `tools/overnight/sim_bw5_ring.py` is an event model of `run_iq_field_fm` at bw=5: writer 245,760 B/ms, ring `0x8a000` = 565,248 B, snap at 253,952 B (1.033 ms, `ring_snap_short`), chunks of `RING_SHORT_CHUNK` = 65,536 B, CP mode 6 at 22.2 cycles per output plus the fixed cost per job, the 25-tick `VTASK_DELAY(1)`, the 512-word gain sweep, and requests of x1/x2/x4/x8 epochs. Two free parameters were fitted to the §34.7 table: wake latency after the tick edge 12.0 µs and unpipelined start lag 0.25–1.65 ms (rms 0.86 losses/s) **[modelled]**. A least-squares fit of the §34.7 table on its own gives 4.14/s inside requests + 0.399 per request **[from-docs]**.

**Causes, ranked [modelled]:**

1. **The 25-tick yield.** At x2 the reader is always caught up (jobs of ~545 outputs, CP at 62.5–63 %). The yield fires right after a tick edge, so it sleeps nearly a whole tick with ~24 µs of data already waiting. It ends at 1.0 ms + 24 µs + wake latency, against a snap at 1.033 ms: about 9 µs of room. About 37 yields/s × ~11 % ≈ 3.4–4.4 losses/s, the same at every request length. This is the second cause inside a request. It depends steeply on wake latency (x8, pipelined): 3 µs 0.40/s, 8 µs 1.20/s, 12.8 µs 4.55/s, 20 µs 9.25/s, 50 µs 22.8/s.
2. **Start lag above 1.033 ms**, once per request: unpipelined 5.75 / 2.6 / 1.3 / 0.7 per s at x1/2/4/8. The L2 epoch pipelining of §36, which came after the §34.7 data, has already cut this to 2.8 / 1.2 / 0.6 / 0.35.
3. **The 512-word gain sweep** before the header (~214 µs, fitted) adds to the start lag. Moving it into the request on its own removes the pipelined start losses (x1 2.8 → 0/s).

**Why x1 → x8 roughly halves the losses (8.8 → 4.2/s):** the per-request term shrinks with fewer requests and the yield term (~4/s) does not.

**Policies, losses per second at x1 / x2 / x4 / x8 (full run in `build/overnight/sim_bw5_ring_out.txt`, 0 laps in every row) [modelled]:**

| Policy | Unpipelined (§34.7 era) | Pipelined (today) |
|---|---|---|
| v1 (shipped) | 10.15 / 7.45 / 5.10 / 4.35 | 7.15 / 5.10 / 4.50 / 4.35 |
| `gate_only`: yield only on a low backlog | 10.15 / 7.90 / 6.45 / 4.00 | 7.45 / 5.65 / 4.90 / 3.95 |
| `snap_only`: snap at 311,296 B | 3.40 / 1.55 / 0.75 / 0.35 | 0 / 0 / 0 / 0 |
| `sweep_only`: sweep in 64-word pieces | 7.60 / 5.90 / 4.45 / 3.85 | 3.00 / 3.30 / 3.70 / 4.00 |
| **v2 (prototype)** | **1.60 / 1.00 / 0.55 / 0.00** | **0 / 0 / 0 / 0** |

The yield gate alone does nothing, because the backlog is already low at most tick edges. What helps is a later snap point. `ring - 2 chunks - ½ tick` = 311,296 B (1.267 ms) turns the 9 µs of room into ~243 µs and still leaves 1.033 ms before the writer reaches the oldest unread byte. v2 stays at 0 losses up to 50 µs of wake latency (100 µs: 3.1/s; 300 µs: 20/s, 0.35 laps/s). Neither `ring_snap_short` tuning nor yield-when-low helps alone. Together with the in-request sweep they make v2.

**Prototype (AP only, off by default)** `f1bb662`, `0bd5b6c`: `device/analog-sdr/s2_bw5_v2.h`, gated by the new `ODJI_CAP_BW5_V2 = 1u << 3` and FM flag `0x10000`. The daemon sends the flag only with `/data/local/tmp/odji/exp_bw5_v2` or `analog.cmd set-bw5-v2 1`, only at bw=5, and only to a hook that reports the bit. Rules:

1. From tick 20, yield only on a backlog of at most 16 KiB. At tick 25 the yield is due anyway, with a guard snap above 188,416 B first, so the 1 ms sleep cannot lap. Yields never come further apart than in the shipped loop.
2. Snap at 311,296 B.
3. Up to 3 rate probes of 3 ms after a cold arm that gave no rate class (1.3).
4. The gain sweep runs in 64-word pieces inside the request (1.4).
5. After a wait for a free TX slot, poll and snap again before reading. One tick on top of a backlog at the snap point is within ~30 µs of a lap, and two ticks lap silently. This was found while writing 1.6, and the shipped loop has the same exposure.

Diagnostics: `g_bw5v2_diag` at `0x61180dec` (`readmem 61180dec 10`): extra probes, probes that then gave a rate, guard snaps, forced yields. Host test `test_bw5_v2.c` (pytest suite `bw5_v2`) and `tests/test_sim_bw5_ring.py`. Default behaviour without the flag: the same code path as before **[measured-offline: tests]**, and the CP hook is byte-identical to the prebuilt one.

#### 1.2 A bigger 20 MHz ring — verdict (C) for now

- SHARERAM beyond `0x73309fff` **[from-docs §11.4]**: `0x7330a000..0x7330bfff` (8 KiB) is the 10 MHz ring's tail and proven clean. `0x7330c000..0x7330cfff` is in no table. `0x7330d000..0x73370fff` collides after 3–4 s, and `0x73371000..0x733bffff` is live. OpenDJI lists `0x73340000..0x733bffff` as unchanged, which contradicts §11.4. The ring has to grow in 12 KiB granules (lcm of 4,096 and 768), so the only clean 8 KiB adds nothing.
- djAI's LK-SRAM `0x61100000` **[from-docs]**: it was never scanned on the N3. LK's boot bytes sit at `0x6110bcc9..d1`. The region is outside CP MPU R12 (`0x61180000`, 512 KiB), and our AP `.bss` starts at `0x61180000`. The most a ring could get there is `0x7e000` = 2.1 ms, less than today's 2.3 ms. Our CP already caches its ring, so memory speed is not the bottleneck.
- No ring change was made. The read-only scans are in §9.

#### 1.3 Antenna change at 20 MHz

This is rule 3 of v2. §34.7 found no rate in the first 3 ms in 6 of 12 tries after an antenna change **[from-docs]**, so the hook now measures up to 3 × 3 ms before `0xe0000006`. That costs at most 6 ms more, only at a start that would otherwise fail. Tested in `test_bw5_v2.c`. Counters are `g_bw5v2_diag[0..1]`.

#### 1.4 Gain sweep cost at 20 MHz

`n3_gain_tpl_sweep_n()` (`cba9ef6`) runs the 512-word sweep in pieces. A host test shows that 8 pieces of 64 give the same template as one 512-word pass, wrap included. With v2 the pieces run inside the request, after a chunk, on a low backlog. Without v2 the sweep stays in one piece before the header, as before. The effect is in the `sweep_only` row above **[modelled]**.

#### 1.5 Mode 6 weak-signal penalty and CP ITCM — verdict (B)

- Harness `tools/overnight/lag2_variants.c`, using the signal and metrics of `test_n3_lag2.c` **[measured-offline]**:

| Metric | lag-2 (mode 6) | pair average (shadd16, mode 7 candidate) | summed products | lag-2 with 2 KiB LUT |
|---|---|---|---|---|
| Clicks at 9 / 6 / 3 dB CNR | 49 / 1,694 / 10,669 | **0 / 319 / 4,425** | 41 / 1,462 / 9,273 | 53 / 1,731 / 10,755 |
| Noise at 6 dB | 2.32 | 2.12 | 5.68 | 2.36 |
| Burst, clean | 10.09 | 9.35 | 9.79 | 10.30 |

  For reference, 10 MHz has 0 / 8 / 249 clicks and burst 7.68 (§34.1).
- LUT: 64×64 rms 0.642, worst 1.442 codes. A 64×32 fold gives rms 1.310, worst 6.288. Only 370 of 1,984 cells are antisymmetric, so there is no bit-exact 2 KiB fold and no 2 KiB freed.
- Cost **[modelled, llvm-mca Cortex-M7]**: mode 6 is 71.0 cycles per 4 outputs (17.75 per output) and the pair average 76.0 (19.0, +1.25). With the 4.45 cycles of memory per output measured for mode 6, that is ~23.5 cycles per output, ~58 % of 40.6. The interpreted kernel (`tests/test_bw5_avg7_prototype.py`, `tools/overnight/cp_mode7_avg.inc`) is bit-exact against mode 0 on averaged pairs and takes +2 instructions per output.
- Space **[measured-offline, arm-none-eabi-nm]**: the CP hook is 6,904 of 6,912 B, so 8 B are free. A separate mode 7 needs ~360 B. Sharing the mode-6 body still needs ~60–70 B. Nothing can be freed without new risk. `g_lut64` cannot be halved (above), and the cold code (`cp_init_mpu_dwt` 124 B, `cp_reset_state` 32 B, `cp_hook_idle` 312 B) can only leave ITCM with a loader change.
- **Verdict (B):** worth ~5× fewer clicks at 6 dB, but blocked on space. Two ways open: move cold code out of ITCM (a loader change, and the loader `.sh` files were out of scope), or have the AP stage the kernel into CP RAM `0x611fe03c..0x611fefff`, which MPU R12 already marks executable. Neither was done.

#### 1.6 DUAL at 20 MHz and DC fit at x2 — verdict (B)/(C)

**DUAL.** The hook refuses two antennas at x2 (`0xe0000006`) and the daemon uses AUTO at 20 MHz **[from-docs §34.8]**. Nobody has read what L1C writes at bw=5 with two antennas. There are two cases:

- (a) **Clean 8 B per sample** (A, B per 30.72 MSPS sample): the ring rate stays 245,760 B/ms. The B words sit in the 32 B lines that mode 6 already prefetches, so there is no new memory traffic. Per output the CP needs about +1 `ldr`, +1 `shsub16` (DC of B), +`smlad`, +`smlsdx`, and the B state goes through the stack because the registers are full. That is +4–6 instructions, ~26–29 cycles per output, 64–72 % of the budget **[modelled]**. It needs ≥ ~100 B of CP ITCM, the same block as 1.5: **(B)**.
- (b) **Duplicated 16 B per sample** (the format of 6 of 8 DUAL starts at 10 MHz before the retune, §34.10): 491,520 B/ms, so the ring wraps in **1.150 ms**. With 32 B per output a 4,096-output chunk is 131,072 B. The snap at `ring - 2 chunks` = 303,104 B comes after **0.617 ms**, shorter than one 1 ms yield, so every yield would lose data: at least ~37 losses/s **[modelled]**. It would need a ring of ≥ 491,520 × 1.033 + 262,144 ≈ 770 KiB, and 1.2 found none: **(C)**.

**DC fit at x2.** Today `if (x2) dc_fit = 0;` ("segments are per raw sample"). From the code **[measured-offline]**: `take` and the segments are counted in outputs. `dcf_update()` takes a word stride, and `ws = 4` fits exactly the even samples that mode 6 uses. `cp_demod_block()` applies the DC per segment in every mode, mode 6 included. So the **CP needs no change and no ITCM**.

- AP cost per output at x2 equals the per-sample cost at 10 MHz (same probes per output). §33.4 measured the old fit at 20.0 cycles per sample on one antenna and the new fit at 26–37 cycles (wall time) on two **[from-docs]**, so ~13–20 cycles per output, 32–49 % of the AP's 40.6. This runs while the CP demodulates (the `cp_inflight` pipeline), and the CP takes 22.2–25.6 per output, so the fit hides behind it with 2–12 cycles to spare **[modelled]**.
- Blocker 1: `DCF_LEAN_LAG` = 19,200 outputs (1.25 ms) is above the snap at 15,872 outputs (1.033 ms, v1) or 19,456 (1.267 ms, v2). The half-probe catch-up would therefore never start before a snap. x2 would need ~8,000 outputs (0.52 ms).
- Blocker 2: at 10 MHz on one antenna the tracker raised the M7 lag by 0.5–0.75 ms **[from-docs]**. Adding that to the start lag in the model, at x8, losses per s:

| Extra start lag | v1 pipelined | v2 pipelined | v1 unpipelined | v2 unpipelined |
|---|---|---|---|---|
| 0 | 3.34 | 0.00 | 4.34 | 0.00 |
| +250 µs | 3.59 | 0.00 | 4.59 | 0.42 |
| +500 µs | 5.25 | 0.00 | 4.59 | 0.67 |
| +750 µs | 5.34 | 0.50 | 5.67 | 1.25 |

  (6 s × 2 seeds, so these are noisier than the table in 1.1 **[modelled]**.)
- **Verdict (B):** prove v2 on the goggles first. Then the change is about 3 AP lines behind another cap bit (`ws = 4` at x2, `DCF_LEAN_LAG` scaled to the snap, drop the x2 gate), followed by a bench reading of `param0/param1` (`readmem 611ff074 8`) at x2 and a V-sync check at 20 MHz. Not built tonight.

#### 1.7 Housekeeping

- **AP `.bss` linker guard** (`39a2586`): `HOOK_RAM` is now 504 KiB (`0x61180000..0x611fdfff`) with `ASSERT(__bss_end <= 0x611fe000, ...)`. Today `__bss_end = 0x611f9e20`, 16,864 B below the CP `.bss`. A negative test with 20 KiB more `.bss` fails the link with the ASSERT message and "region HOOK_RAM overflowed by 3616 bytes". The binary is unchanged **[measured-offline]**.
- **`rate_class() == 2` ambiguity** (`c993686`): class 2 is 30.72 MSPS or a duplicated two-antenna ring. The hook calls `detect_dual_dup2()` when it has two antennas and refuses any other class 2 with two antennas. One antenna cannot make the duplicated format (`b_nz >= 16` needs B samples), and the warm-stream rate check excludes DUAL. A wrong guess (for example B silent in DUAL) therefore ends as `0xe0000006` and the daemon goes back to 10 MHz, never as a wrong decode. Comment only, both hooks byte-identical.

#### Notes found on the way (not changed)

- The G3 variant (`-DTARGET_G3_1400`) does not build at baseline `2fa8927` either (`RFIC_TPL_START` undeclared). This predates the branch.
- `s2_cp_hook_n3.c` still says "CP .text @ 0x611f0000" in a comment (stale), and the unbuilt `CP_WITH_BENCH` option writes to `0x611e8000`, inside the AP's `g_fm_field`.
- The shipped (v1) loop has the same TX-full-wait exposure that v2 rule 5 closes. A host that stops reading for ≥ 2 ticks at 20 MHz can make it read lapped data without a snap.

### 3.3 Goal 4 — Clarity, Colour Stability & Weak-Signal Quality
*(Pending.)*

### 3.4 Goal 2 — Antenna Diversity & Two-Chain Fusion ("Quadrafusion" Audit)
*(Pending.)*

---

## 4. Flag-Gated Prototypes

*(Populated as prototypes land.)*

**Goal 1:**

| Prototype | Gate | Files | State |
|---|---|---|---|
| 20 MHz read-loop rules v2 | `ODJI_CAP_BW5_V2` (1<<3) + FM flag `0x10000` + `exp_bw5_v2` / `set-bw5-v2 1`, bw=5 only, off by default | `s2_bw5_v2.h`, `s2_ap_hook.c`, `s2_sdr_daemon_n3.c`, `test_bw5_v2.c` | In the AP hook built into `build/overnight/hooks/final/`. Not in `device/prebuilt/` |
| Gain sweep in pieces | used only by v2 | `sdr/n3_gain_map.h`, `sdr/test_n3_gain_map.c` | Same |
| Pair-average CP kernel (mode 7) | none, not in the hook | `tools/overnight/cp_mode7_avg.inc`, `tests/test_bw5_avg7_prototype.py` | Interpreter only. Does not fit CP ITCM |


---

## 5. Dead Ends & Negative Results

*(Populated as dead ends are proven.)*

**Goal 1:**

- The yield-when-low gate on its own (`gate_only`) leaves the losses where they are: 7.45 / 5.65 / 4.90 / 3.95 per s against v1's 7.15 / 5.10 / 4.50 / 4.35 (pipelined) [modelled].
- Summed products (angle of z[2k] z*[2k-1] + z[2k-1] z*[2k-2]): more noise than lag-2 at every CNR (0.52 against 0.33 at 24 dB) [measured-offline].
- A 2 KiB folded atan2 LUT: worst error 6.288 codes, and only 370 of 1,984 cells are antisymmetric [measured-offline].
- A bigger 20 MHz ring in SHARERAM or LK-SRAM: no proven-free 12 KiB granule [from-docs].
- DUAL at 20 MHz in the duplicated 16 B format: the ring wraps in 1.150 ms, less than a yield plus two chunks [modelled].


---

## 6. Test Results (Baseline vs Final)

*(Baseline running on `2fa8927`.)*

**Goal 1 (final)** [measured-offline]:

- `pytest tests/test_analog_native.py tests/test_batch2_rate30.py tests/test_licenses.py tests/test_wave2_hardening.py tests/test_sim_bw5_ring.py tests/test_bw5_avg7_prototype.py tests/test_gain_inband.py tests/test_dcfit_default.py tests/test_analog_startup.py tests/test_antenna_default.py`: **159 passed**.
- Full suite `pytest tests`: **1006 passed** (after `tests/test_phase1b_wiring.py` learned the opt-in `bw5v2` field of the `[perf]` line, `a38d671`).
- Hooks (`build_hooks.ps1`, no `-Install`, copied to `build/overnight/hooks/final/`):

| File | Size | SHA-256 | Note |
|---|---|---|---|
| `s2_ap_hook.bin` | 23,965 B (611 B free of 24,576) | `6ba3ebc0e9df9ea770bb2888297977370f7a6bc5d3203d18dede4d9eef354630` | `.bss` 499,232 B, `__bss_end` `0x611f9e20`, entry `0x51001`, no `__aeabi_` |
| `s2_cp_hook_n3.bin` | 6,904 B | `0ca8f3aef1867a720270cd57bf2a804213a0a8c419e8167133aa7c734aa4e36f` | Byte-identical to `device/prebuilt/analog/` |
| baseline AP (`2fa8927`) | 23,485 B | `94242308813023cc3dbdf2096896399751e7b26a60b0663ba9e8a32bdf61facd` | Rebuilt byte-identical to the prebuilt one |

- `g_path_align` `0x61180420`, `g_gain_tpl` `0x6118096c` and `g_gain_steps` `0x61180d90` did not move. `g_rate_q20` moved `0x61180df4 → 0x61180e04`, and the new `g_bw5v2_diag` is at `0x61180dec`.
- Daemon (NDK, `build/overnight/userspace/s2_sdr_daemon`, not stripped into `device/prebuilt/`): 422,656 B, `412bb8b834e000e4852bcda044f5e25759a6139f04d1921a65acb2b11aa8015a`, no warnings.
- `device/prebuilt/`, `device/analog-sdr/*.sh` and `host/dxgi-nvenc-sender/SHA256SUMS.txt` are untouched.


---

## 7. Toolchain Inventory

| Tool | Version / Path | Status |
|---|---|---|
| OS / Shell | Windows PowerShell `5.1.26100.10248` | Present |
| Python venv | `C:\Development\OpenN3Display\.venv\Scripts\python.exe` (`3.14.7`) | Present |
| Host C compiler | WinLibs MinGW64 UCRT `gcc.exe` | Present |
| LLVM / Clang | `C:\Program Files\LLVM\bin\` (`clang`, `llvm-mca`, `llvm-objdump`, `llvm-nm`, `llvm-size`) | Present |
| Android NDK | `C:\Users\nitin\AppData\Local\Android\Sdk\ndk\26.1.10909125` (`aarch64-linux-android28-clang`, `clang`, `llvm-strip`) | Present |
| ARM Cortex-M7 GCC | `arm-none-eabi-gcc` `14.2 rel1` (`size`, `objcopy`, `objdump`, `nm`) | Present |
| Local offline N3 libs | `build/n3inspect/libduml_hal.so` (944,976 B), `build/n3inspect/libdisp_eng.so` (25,824 B) | Present |
| Local bench captures | `build/bench/`, `build/bench-041/`, `build/bench-gain-v3/` | Present (untracked) |

---

## 8. Proposed Unapplied Changes

*(Populated if any `.sh` or shipped-default patches are proposed.)*

---

## 9. Morning Goggles Test Plan (Windows PowerShell 5.1)

*(Populated after all prototypes and binaries are built.)*

### Goal 1 (20 MHz) — all read-only except the opt-in flag

Order: memory scans first at 10 MHz, then 20 MHz v1 against v2. End the session in `STOCK_DIGITAL` (CLAUDE.md §2.9). The v2 AP hook must first be loaded RAM-only from a temporary bundle copy, as in §34.10. It is not installed and not in `device/prebuilt/`.

```powershell
$adb = "$env:LOCALAPPDATA\Microsoft\WinGet\Packages\Google.PlatformTools_Microsoft.Winget.Source_8wekyb3d8bbwe\platform-tools\adb.EXE"
function Send-Cmd($c) { "echo '$c' > /data/local/tmp/odji/analog.cmd" | & $adb shell sh; Start-Sleep -Milliseconds 400 }
# 1. Memory past the 20 MHz ring (read-only, during a 20 MHz stream, then again after 60 s and after 5 min).
#    The question for each block: does it change while we stream? Compare the three dumps byte for byte.
Send-Cmd 'readmem 7330a000 2000'     # 8 KiB, proven clean in section 11.4: should stay constant
Send-Cmd 'readmem 7330c000 1000'     # 4 KiB in no table
Send-Cmd 'readmem 7330d000 1000'     # first page of the range that collided after 3-4 s
& $adb exec-out "cat /data/local/tmp/odji/mem_7330a000.bin" > mem_7330a000_t0.bin
# 2. LK-SRAM, 512 KiB in 16 KiB pieces (readmem copies 2 KiB per command, up to 16 MiB)
0..31 | ForEach-Object { Send-Cmd ('readmem {0:x8} 4000' -f (0x61100000 + $_ * 0x4000)) }
# 3. v2 on, at 20 MHz (needs bw5_experimental, an unguarded session, and the v2 AP hook)
"touch /data/local/tmp/odji/exp_bw5_v2" | & $adb shell sh
#    after the start, analog.status must show 'bw5v2=1'. Without it the hook lacks the cap bit and nothing changed
Send-Cmd 'readmem 61180dec 10'       # g_bw5v2_diag: extra probes, probes that gave a rate, guard snaps, forced yields
# 4. A/B: 60 s v1 (set-bw5-v2 0 + restart), 60 s v2, x1 and x8; compare overruns, holes and m7lag_us
# 5. Clean up
"rm -f /data/local/tmp/odji/exp_bw5_v2 /data/local/tmp/odji/mem_*.bin" | & $adb shell sh
```

Pass for v2: at x8 under 0.5 lost blocks/s (v1 about 4/s), 0 new `site=5`, forced yields about 40/s, guard snaps near 0. If forced yields or guard snaps show up often, the wake latency is higher than the model's 12 µs. Pass for the memory scans: a block that is identical in all three dumps of one stream and across two channels is a candidate only. It is never a proof.
