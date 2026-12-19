<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# DJI Goggles N3 pre-log head tracking

## Evidence

| Path | Rate | Evidence |
| --- | --- | --- |
| GFLY flight log to PC via ADB | ~13 Hz (median gap ~78 ms) | **PROVEN** with stock firmware 01.00.0900. Timed runs with the preview off measured 12.79–12.90 fresh poses/s. |
| Consecutive pose records inside GFLY | 199.28 records/s | **PROVEN** on this run. Two size snapshots of the same active file spanned 10.101 s on the host monotonic clock. Parsing the appended byte range yielded 2,013 complete quaternion records with distinct device timestamps. |
| Live pre-log source | Unknown | **OPEN**. A passive capture is needed to measure the fresh sample rate on the PC. |

The device timestamps describe the spacing of records inside GFLY. The ADB
measurement describes when fresh poses became visible to the PC as the file grew.
In a separate 10 s live test, 85.17 polls/s yielded 13.43 new latest poses/s.
The median host gap was 77.0 ms, p95 was 140.6 ms and the maximum was 205.6 ms.

**PROVEN with the polling delay removed.** In a separate 10 s run, a
persistent ADB session repeatedly read the last 1,024 bytes without a
deliberate delay. 175.79 reads/s yielded 12.88 new latest poses/s
(median gap 76.5 ms, p95 142.0 ms). Faster GFLY polling did not increase
fresh pose delivery on this run.

**PROVEN during a rotation trial.** A 30.1405 s window contained 6,032 valid
GFLY poses with distinct timestamps. After normalizing each quaternion and
aligning its sign to its predecessor, all 6,031 adjacent pairs had a nonzero
angular difference (200.10 changes/s). Of these, 6,027 exceeded 0.01 degrees
(199.96/s) and 4,659 exceeded 0.1 degrees (154.58/s). These counts describe
the recorded orientation. Live delivery before file buffering remains open.

**PROVEN in disassembly.** [Hardware census, §5](HARDWARE_AND_HEADTRACKING.md#5-9-dof-head-tracking-imu--compass-research-proven)
identifies a six-byte `imu_ctrl_msgq` message consumed by `dji_sys`. The
stock AR angle subscription is a separate interface. The documented standalone
probe for that subscription returned `03`.

## Upstream research

**PROVEN on the stock N3.** In `/system/etc/dji_bb_dls.json`, input
`gls_fly_rtos` is an RTOS RPC endpoint (host type 25, index 2). Channel
`gls_flyctrl_rpc` routes it to file output `gls_fly_ctrl`, with directory
`gls_flyctrl`, prefix `GFLY` and extension `DAT`. The stock system log
records `dji_blackbox` opening this channel and creating the matching file.
The channel lists only the file output. Its numeric `latency` setting has
unverified units. The cadence of RPC deliveries and the availability of a
passive PC-facing copy remain **OPEN**. The six-byte harness below targets
a separate interface whose relationship to these quaternion records is unknown.

**Passive RPC timing probe (OPEN).** No matching receive events appeared in
the latest 4 MiB of the system log. Neither standard ftrace path exposed a
current tracer to the ADB shell, and access to the collector's proc status was
denied. A 1 MiB tail of the active diagnostic log contained 22,776 candidate
record starts (`ae ae 55`), mostly spaced 46 bytes apart, and zero literal
copies of the six-byte GFLY record header. The diagnostic record format and
its mapping to individual RPC deliveries remain unverified. These results
do not distinguish 5 ms RPC arrivals from batched RPC arrivals.

**Candidate diagnostic traffic (OPEN).** In flight 0252, filter records with
prefix `ae ae 55 1e 00 eb 06 00`. Relative to the `55`, offsets 16 and 24
both contained `02 1d` (collector address in little-endian form), offset 20
contained `02 19` (RTOS address), and offset 30 contained `03 00 3d 01`.
The little-endian 64-bit field at offset 6 increased across all 107,305
matching records. Assuming nanoseconds, the span was 588.30 s, median gap
6.15 ms and p95 10.22 ms. Of 107,304 gaps, 18,188 were below 1 ms and
1,138 fell between 4 and 6 ms. A separate 12.125 s host interval saw the
latest file-visible counter advance by 16.044 nominal seconds, so that short
comparison does not calibrate the clock. Endpoint matches alone cannot
identify the RPC operation or timestamp stage. No quaternion payload or
one-to-one mapping to GFLY records was established.

**Shared memory census (PROVEN for this session).** The ADB shell could read
`/proc/sysvipc/shm`. It listed keys `0xda000000` (4,208,640 bytes, 15
attachments) and `0xda000101` (288 bytes, four attachments), both created by
PID 306. These metadata do not identify their contents or all attached
processes. The collector PID's maps and fd directory were inaccessible.
The DLS channel configuration lists only the file output. Neither segment
has been linked to GFLY or tested for pose cadence.

**Recorder timing controls (static evidence).** The stock framework
`libduml_frwk.so` contains a channel flush monitor, a channel configuration
summary with `flush_interval`, and validation diagnostics reporting fallback
intervals in milliseconds. It also reports a 4 KB default output burst and
4K alignment in a sub-flight mode. The GFLY profile specifies `latency: 200`
and an output burst of 128. Whether that latency field populates the flush
timer, which bounds apply, and whether the timer controls this RPC path
are **OPEN**. No write trial was performed.

**PROVEN in the stock binary (follow-up).** In libduml_frwk.so (SHA-256
`9196f88c36aadaa71cfd94afe58d70a3efb4fd8cea0b4cf44d36c1445da56db5`),
the static channel parser looks up `latency` at ELF VA 0x2401c8 and stores
the integer at channel offset 0xa0 (0x240248). The unsigned range check
accepts 50 through 60000 inclusive and special-cases zero. Other values
trigger the channel flush interval diagnostic and store 5000 ms (0x2402b0).
The flush monitor reads the same offset at 0x232280, skips that timed path
for zero and compares elapsed time against interval times 1000 at 0x2322a8.
The configured 200 is therefore a timed flush threshold. Other flush triggers
and RPC batching can determine actual file visibility. No device changes.

**Alternate profile selection (static evidence).** The recorder's getopt
string is `hfl:v:`; it has no config-path switch. In the framework's
`bb_json_initialize` path (0x23e644–0x23e760), a missing per-name system
profile permits the `DJI_JSON` environment fallback. A matching
`/data/dji/cfg/en_dls_json_<name>` marker can select the stock debug DLS
profile instead. On this unit no matching marker was listed, and the regular
`/system/etc/dji.json` also sets the goggles RPC latency to 200. Selection of
a temporary profile by the running init-managed recorder remains untested.

**RPC payload forwarding (static evidence).** The MCU RPC forwarding routine
at 0x253920 passes a pointer and byte count to an internal callback when
present. Otherwise it iterates active channel outputs. The running callback
and the number of poses per delivery remain **OPEN**. The diagnostic writer
`mb_diag_record_message` passes a fixed 30-byte metadata body to the
serializer at 0x12a500. It does not pass the RPC payload. The firmware
includes `duss_mb_find_sniffer_route` and defines a generic UDP output on
port 2000. We found no active mirror for this channel. The two SysV keys
are consistent with the range used by `mb_diag_shm_create`. Their contents
and producers remain unverified.

**Stock profile and 50 ms trial.** The normal `/system/etc/dji.json` sets
`burst_size: 4` for GFLY. The debug profile sets 128. Whether the normal
value accounts for the observed 4,096-byte growth steps remains **OPEN**.
The temporary bind mount was denied. On a separate attempt, the official
recorder was stopped and a single manual instance was launched with a copy
of the normal JSON whose only edit was the channel latency (200 to 50).
The instance exited during initialization with missing-symbol diagnostics.
Profile selection was not confirmed. The original JSON was verified byte
for byte, the temporary copy removed, and the restored service wrote
`GFLY-0252-04.DAT`. The stock runs before and after measured 12.70 and
13.99 updates/s respectively. Neither is a 50 ms measurement. The stock init
service declares no profile environment override.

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

The stock topic list marks `cam_imu_motion` and `cam_imu_calib_info`
disabled. The `imu_data` block of `dji.json` is a camera-index-6 routing
table for flight, gimbal and vision endpoints. We found no connection
between that table and the goggles' standalone orientation source.
No subscription or transport settings were changed.

1. Identify a passive producer. Capture a copy of its frames without draining the queue consumed by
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
