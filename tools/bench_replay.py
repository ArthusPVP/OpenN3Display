#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Cut a seamless loop from a "bbdump" recording for a receiver built with -DN3_BENCH_REPLAY.

    tools/bench_replay.py bbdump.bin bbplay.bin

The loop is a whole number of two-frame periods (1,050 NTSC lines), so sync, colour phase and field order go on over
the seam. Push the result to /data/local/tmp/odji/bbplay.bin before Analog starts.
"""
import sys

import numpy as np

SKIP, SEAM = 200_000, 60_000


def loop(x: np.ndarray, line: float = 976.19) -> np.ndarray:
    """The longest cut of x that ends as it begins."""
    k = int((len(x) - SKIP - SEAM - 2000) // (1050 * line))
    head = x[SKIP:SKIP + SEAM].astype(np.float32)
    near = SKIP + round(k * 1050 * line)
    lags = range(near - 600, near + 601)
    best = min(lags, key=lambda a: float(np.abs(x[a:a + SEAM].astype(np.float32) - head).mean()))
    return x[SKIP:best]


def main(src: str, dst: str) -> None:
    head = np.fromfile(src, np.uint32, 10)
    x = np.fromfile(src, np.int8, offset=40 + 24 * int(head[6]))[:16 << 20]
    cut = loop(x)
    np.concatenate([cut, cut[:65536]]).tofile(dst)
    print(f"{len(cut)} samples, {len(cut) / 15.36e6:.3f} s")


if __name__ == "__main__":
    main(*sys.argv[1:3])
