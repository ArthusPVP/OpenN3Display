# SPDX-License-Identifier: GPL-3.0-or-later
"""Antenna-to-photon latency budget of the analog path, NTSC and PAL, stage by stage (audit 2026-12-20).

An offline timing model, not a measurement, written independently of tools/overnight/sim_display_latency.py so
the two can check each other. Fields arrive at 59.94 Hz (NTSC) or 50 Hz (PAL); the N3's LCD refreshes at
60.00 Hz with a phase that drifts against the fields. Each field goes through:

  capture      the field's lines leave the VTX; a field can close only after its last line (structural)
  radio        M7 epoch lag (m7lag_us) plus the 16 KiB USB read quantum (1.07 ms at 15.36 MSPS)
  decode       4 strips per field; strip k starts once its last row plus the comb / look-ahead lines are in
  commit       last strip's native rows + overlay + shm3_commit
  render       renderer rows below PRESTAGE_ROWS after the commit, then duss_hal_display_push_frame
  queue        until a refresh latches it (VOP: fifo = one queued frame per refresh, mailbox = newest wins)
  scanout      the refresh draws rows top to bottom (1125-line 1080p60 timing)

Latency of a refresh = mean over 8 display rows of (row scanned out) - (VTX sent that picture line), the same
metric as the overnight simulator. Camera, VTX, LCD response and the photon rise time are not included.

Policies: FIELD (shipped), DISP_LATEST (exp_disp_latest, cap 2, 2 ms), LATE_LATCH (push when the last strip's
rows are scaled, before the commit tail), LL_DL (both), STRIP (push per strip: tears), FLOOR (zero receiver and renderer time:
what is left is physics: field capture, queue phase and scanout).

    python tools/audit/latency_model.py [--seconds 60] [--seeds 6] [--json]
"""

from __future__ import annotations

import argparse
import json
import random
import statistics
from dataclasses import dataclass

VSYNC_US = 1e6 / 60.0
DISP_LINE_US = VSYNC_US / 1125.0
SCAN_START_US = 41 * DISP_LINE_US
SAMPLE_ROWS = [int(67.5 + 135 * j) for j in range(8)]
LATCH_US = 300.0
CB_LAG_US = 200.0
NBUFS = 4


@dataclass(frozen=True)
class Std:
    name: str
    field_us: float
    lines: float          # lines per field
    first: int            # first active line
    rows: int             # active rows per field
    close: int            # line after which the field closes


NTSC = Std("NTSC", 1e6 / 59.94, 262.5, 21, 240, 262)
PAL = Std("PAL", 1e6 / 50.0, 312.5, 23, 288, 312)

# receiver / renderer timing, docs/ANALOG_RESEARCH.md 36.3 (W2/W6: every quality option, L2 pipelining)
M7LAG_US = (250.0, 1000.0)
USB_QUANT_US = 16384 / 15.36          # one 16 KiB read of int8 FM samples
LOOKAHEAD_LINES = 3.0                 # cvbs_need(): comb_d lines + 1.03 line + 16 samples past the strip's last row
DEC_US = {"NTSC": 8400.0, "PAL": 8400.0 * 288 / 240}
DEC_SD_US = 250.0
TAIL_US = 750.0                       # last strip's native rows + overlay + commit
POST_US, POST_SD_US = 1200.0, 150.0   # renderer after the commit (shm3: post-commit 1.1-1.4 ms)
LL_TAIL_US = 350.0
STRIP_REN_US = 400.0
SPIKE_P, SPIKE_US = 0.02, 4000.0
DP_CAP, DP_WAIT_US = 2, 2000.0

POLICIES = ("FIELD", "DISP_LATEST", "LATE_LATCH", "LL_DL", "STRIP", "FLOOR")


@dataclass
class Fld:
    start: float
    arrival: float        # last samples in at the receiver (lat_us origin)
    strips: list
    commit: float

    def captured(self, s: Std, row: int) -> float:
        return self.start + (s.first + row) * (s.field_us / s.lines)


def make_fields(s: Std, rng: random.Random, n: int, floor: bool) -> list:
    line_us = s.field_us / s.lines
    per = s.rows // 4
    out = []
    for i in range(n):
        st = i * s.field_us
        lag = 0.0 if floor else rng.uniform(*M7LAG_US) + rng.uniform(0.0, USB_QUANT_US)
        t, done = 0.0, []
        for k in range(4):
            last = s.first + per * (k + 1) + LOOKAHEAD_LINES if k < 3 else s.close
            ready = st + last * line_us + lag
            t = max(ready, t) + (0.0 if floor else max(500.0, rng.gauss(DEC_US[s.name] / 4, DEC_SD_US)))
            done.append(t)
        out.append(Fld(st, st + s.close * line_us + lag, done, done[-1] + (0.0 if floor else TAIL_US)))
    return out


@dataclass
class Frame:
    field: int
    strips: int
    push: float
    recycled: float = -1.0


class Vop:
    def __init__(self, mode: str, phase: float):
        self.mode, self.next_v = mode, phase
        self.queue, self.scan, self.retiring = [], None, []
        self.refreshes, self.repeats, self.tears = 0, 0, 0
        self.recyc, self.samples, self.shown = [], [], []

    def _retire(self, f: Frame, at: float) -> None:
        f.recycled = at + CB_LAG_US
        self.recyc.append(f.recycled - f.push)
        self.retiring.append(f)

    def advance(self, t: float, sample) -> None:
        while self.next_v <= t:
            v = self.next_v
            ready = [f for f in self.queue if f.push <= v - LATCH_US]
            if ready:
                nxt = ready[0] if self.mode == "fifo" else ready[-1]
                for f in (ready[:-1] if self.mode != "fifo" else []):
                    self.queue.remove(f)
                    self._retire(f, v)
                self.queue.remove(nxt)
                if self.scan is not None:
                    self._retire(self.scan, v)
                self.scan = nxt
            elif self.scan is not None:
                self.repeats += 1
            if self.scan is not None:
                sample(v, self.scan)
            self.next_v += VSYNC_US

    def depth(self, t: float) -> int:
        self.retiring = [f for f in self.retiring if f.recycled > t]
        return len(self.queue) + (self.scan is not None) + len(self.retiring)

    def next_event(self, t: float) -> float:
        c = [self.next_v] + [f.recycled for f in self.retiring if f.recycled > t]
        return min(x for x in c if x > t)


def run(s: Std, policy: str, seed: int, seconds: float, vop_mode: str) -> dict:
    rng = random.Random(seed)
    n = int(seconds * 1e6 / s.field_us)
    floor = policy == "FLOOR"
    fields = make_fields(s, rng, n + 2, floor)
    vop = Vop("mailbox" if policy == "STRIP" else vop_mode, rng.uniform(0.0, VSYNC_US))
    t_lo, t_hi = fields[3].start, fields[n - 1].start
    stage = {"capture": [], "radio": [], "decode": [], "render": [], "queue": [], "scanout": []}
    pushes = {}

    def sample(v: float, f: Frame) -> None:
        if not t_lo <= v < t_hi:
            return
        vop.refreshes += 1
        per = s.rows // 4
        if f.strips < 4:
            vop.tears += 1
        lat = []
        fd = fields[f.field]
        for y in SAMPLE_ROWS:
            row = int(y * s.rows / 1080)
            src = fd if row // per < f.strips else fields[max(0, f.field - 1)]
            lat.append(v + SCAN_START_US + y * DISP_LINE_US - src.captured(s, row))
        vop.samples.append(sum(lat) / len(lat))
        if f.strips == 4:
            line_us = s.field_us / s.lines
            mean_cap = statistics.fmean(fd.captured(s, int(y * s.rows / 1080)) for y in SAMPLE_ROWS)
            close = fd.start + s.close * line_us
            stage["capture"].append(close - mean_cap)
            stage["radio"].append(fd.arrival - close)
            stage["decode"].append(fd.commit - fd.arrival)
            stage["render"].append(max(0.0, f.push - fd.commit))
            stage["queue"].append(v - f.push)
            stage["scanout"].append(SCAN_START_US + statistics.fmean(SAMPLE_ROWS) * DISP_LINE_US)

    t_free, consec, drops, inflight, lat_us = 0.0, 0, 0, [], []
    for i in range(n):
        fd = fields[i]
        spike = 0.0 if floor or rng.random() >= SPIKE_P else SPIKE_US
        if policy == "STRIP":
            for k in range(4):
                t = max(fd.strips[k] + STRIP_REN_US + (spike if k == 3 else 0.0), t_free)
                vop.advance(t, sample)
                vop.queue.append(Frame(i, k + 1, t))
                inflight.append(vop.depth(t))
                t_free = t
            lat_us.append(t_free - fd.arrival)
            continue
        if policy == "FLOOR":
            ready = fd.commit
        elif policy in ("LATE_LATCH", "LL_DL"):
            ready = fd.strips[-1] + LL_TAIL_US + spike
        else:
            ready = fd.commit + max(300.0, rng.gauss(POST_US, POST_SD_US)) + spike
        ready = max(ready, t_free)
        vop.advance(ready, sample)
        while vop.depth(ready) >= NBUFS:   # next_surface(): no free surface until a recycle
            ready = max(ready, vop.next_event(ready))
            vop.advance(ready, sample)
        if policy in ("DISP_LATEST", "LL_DL"):
            t = ready
            while True:
                vop.advance(t, sample)
                newer = i + 1 < len(fields) and fields[i + 1].commit + POST_US <= t
                d = vop.depth(t)
                if d < DP_CAP or consec >= 1:
                    act = "push"
                elif newer or t - ready >= DP_WAIT_US:
                    act = "drop"
                else:
                    act = "wait"
                if act != "wait":
                    break
                t = max(t + 1.0, min(ready + DP_WAIT_US, vop.next_event(t)))
            if act == "drop":
                drops, consec, t_free = drops + 1, consec + 1, t
                continue
            consec, ready = 0, t
        vop.queue.append(Frame(i, 4, ready))
        pushes[i] = ready
        inflight.append(vop.depth(ready))
        lat_us.append(ready - fd.arrival)
        t_free = ready
    vop.advance(fields[n - 1].commit + 3 * VSYNC_US, sample)
    return {"samples": vop.samples, "refreshes": vop.refreshes, "tears": vop.tears, "repeats": vop.repeats,
            "drops": drops, "fields": n, "inflight": inflight, "recyc": vop.recyc, "lat_us": lat_us, "stage": stage}


def pct(v: list, p: float) -> float:
    v = sorted(v)
    k = max(1, -(-int(round(p * len(v))) // 100))
    return v[min(len(v), k) - 1]


def summarize(runs: list) -> dict:
    smp = [x for r in runs for x in r["samples"]]
    ref = sum(r["refreshes"] for r in runs)
    st = {k: statistics.fmean([x for r in runs for x in r["stage"][k]] or [0.0]) / 1000.0
          for k in runs[0]["stage"]}
    lat = [x for r in runs for x in r["lat_us"]]
    return {
        "mean_ms": statistics.fmean(smp) / 1000.0, "p50_ms": pct(smp, 50) / 1000.0, "p95_ms": pct(smp, 95) / 1000.0,
        "max_ms": max(smp) / 1000.0, "tear_pct": 100.0 * sum(r["tears"] for r in runs) / ref,
        "drop_pct": 100.0 * sum(r["drops"] for r in runs) / sum(r["fields"] for r in runs),
        "repeat_pct": 100.0 * sum(r["repeats"] for r in runs) / ref,
        "inflight": statistics.fmean(x for r in runs for x in r["inflight"]),
        "recyc_us": statistics.fmean(x for r in runs for x in r["recyc"]),
        "recyc_min_us": min(x for r in runs for x in r["recyc"]),
        "lat_us_p50_p95": [pct(lat, 50), pct(lat, 95)],
        "stage_ms": st,
    }


def model(seconds: float = 60.0, seeds: int = 6) -> dict:
    out = {}
    for s in (NTSC, PAL):
        for vop in ("fifo", "mailbox"):
            for p in POLICIES:
                if p == "STRIP" and vop == "fifo":
                    continue
                out[f"{s.name}/{vop}/{p}"] = summarize([run(s, p, 2000 + k, seconds, vop) for k in range(seeds)])
    return out


def main(argv: list | None = None) -> dict:
    ap = argparse.ArgumentParser(description=(__doc__ or "").splitlines()[0])
    ap.add_argument("--seconds", type=float, default=60.0)
    ap.add_argument("--seeds", type=int, default=6)
    ap.add_argument("--json", action="store_true")
    a = ap.parse_args(argv)
    out = model(a.seconds, a.seeds)
    if a.json:
        print(json.dumps(out, indent=1))
        return out
    print(f"model: {a.seconds:g} s x {a.seeds} seeds; ms; capture->scanout per 60 Hz refresh")
    print(f"{'case':26s} {'mean':>6s} {'p50':>6s} {'p95':>6s} {'max':>6s} {'tear%':>6s} {'drop%':>6s} {'rep%':>5s} "
          f"{'infl':>5s} {'recyc':>6s} {'rmin':>6s} | capture radio decode render queue scan")
    for k, r in out.items():
        st = r["stage_ms"]
        print(f"{k:26s} {r['mean_ms']:6.2f} {r['p50_ms']:6.2f} {r['p95_ms']:6.2f} {r['max_ms']:6.2f} "
              f"{r['tear_pct']:6.2f} {r['drop_pct']:6.2f} {r['repeat_pct']:5.1f} {r['inflight']:5.2f} "
              f"{r['recyc_us']:6.0f} {r['recyc_min_us']:6.0f} | {st['capture']:6.2f} {st['radio']:5.2f} "
              f"{st['decode']:6.2f} {st['render']:6.2f} {st['queue']:5.2f} {st['scanout']:4.2f}")
    return out


if __name__ == "__main__":
    main()
