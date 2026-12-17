<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# DJI Goggles N3 pre-log head tracking

## Evidence

| Path | Rate | Evidence |
| --- | --- | --- |
| GFLY flight log to PC via ADB | ~13 Hz (median gap ~78 ms) | **PROVEN** with stock firmware 01.00.0900. Timed runs with the preview off measured 12.79–12.90 fresh poses/s. |
| Upstream head-tracking path | ~200 Hz (~5 ms) | **REPORTED** from the bench. The source capture and timing trace are needed to reproduce the result and establish the fresh sample rate on the PC. |

**PROVEN in disassembly.** [Hardware census, §5](HARDWARE_AND_HEADTRACKING.md#5-9-dof-head-tracking-imu--compass-research-proven)
identifies a six-byte `imu_ctrl_msgq` message consumed by `dji_sys`. The
stock AR angle subscription is a separate interface. The documented standalone
probe for that subscription returned `03`.

## Harness

Use the Python package from the checkout with `PYTHONPATH` pointing to `src`.
Pass an aligned binary capture containing only copies of the six-byte messages.

```powershell
$env:PYTHONPATH = "$PWD/src"
python tools/read_headtracking.py capture.bin
```

For a live producer, connect its binary stdout directly to the harness stdin
using a byte-preserving pipe and pass `-` as the input. Each input frame
produces one flushed JSON line. The format is little-endian.

| Offset | Field |
| --- | --- |
| 0 | Marker `0xFF` |
| 1–2 | Signed 16-bit yaw |
| 3–4 | Signed 16-bit pitch |
| 5 | Unsigned mode byte |

The decoded yaw and pitch preserve native units. The frame carries neither
roll nor a device sample counter or timestamp. The harness timestamps frames
with the host monotonic clock and rejects incorrect markers and truncated
frames. File replay measures parsing and output timing. Live pipe timing
also includes USB and producer buffering.

## Live capture and app integration (OPEN)

1. Identify and document the passive producer used in the reported 200 Hz
   trial. Capture a copy of its frames without draining the queue consumed by
   DJI or changing M7 state. Confirm the framing against stationary, yaw-only
   and pitch-only captures. Verify units, mode values and axis signs.
2. Compare producer time and host receipt time if the producer can supply
   timestamps. Record capture duration, reported frame rate, counts, median,
   p95 and maximum gaps, and the fraction within 16 ms. Include a moving
   trial with concurrent Fast video at 60 fps. Establish freshness separately
   from message rate.
3. Wire the validated producer into the app behind
   `openn3display.headtracking.iter_samples`. Own one reader per session and
   use the newest sample for export. Stop the reader with the session and
   surface source failures. Choose the export protocol after verifying the
   source and its axes.
