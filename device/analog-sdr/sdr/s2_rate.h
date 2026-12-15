/* SPDX-License-Identifier: GPL-3.0-or-later */
/* s2_rate.h - RXDFE ring byte-rate arithmetic shared by s2_ap_hook.c and its host test.
 *
 * Rates are ring bytes per 2^20 DWT cycles of the 624 MHz M7 clock ("q20").
 * One 15.36 MSPS chain writes 8 B per sample -> 206,488. A 30.72 MSPS chain writes
 * twice that -> 412,977. The old meter accepted only meas < 2 * 206,488 = 412,976:
 * a true 30.72 MSPS stream sat exactly on that limit, so it was either dropped or
 * averaged in as a bad 15.36 MSPS rate, and the diagnostic word never showed it.
 *
 * Freestanding, 32-bit integer math only (no libgcc 64-bit division on the M7).
 */
#ifndef S2_RATE_H
#define S2_RATE_H

#include <stdint.h>

#define RATE_NOM_Q20     206488u  /* 15.36 MSPS x 8 B at 624 MHz */
#define RATE_CYC_PER_MS  624000u

/* Measured rate, or 0 when fewer than min_cyc cycles of flow were seen.
 * q = B / (C / 256), then the fraction, so every product stays below 2^32
 * (min_cyc >= 2^20 / 16; cyc up to 2^28 = 430 ms). */
static inline uint32_t rate_meas_q20(uint32_t bytes, uint32_t cyc, uint32_t min_cyc)
{
    const uint32_t c8 = cyc >> 8;
    if (c8 == 0u || cyc < min_cyc) return 0u;
    const uint32_t q = bytes / c8, r = bytes % c8;
    return (q << 12) + ((r << 12) / c8);
}

/* Within +-25 % of nom. 1x and 2x windows cannot overlap. */
static inline int rate_in_band(uint32_t meas, uint32_t nom)
{
    const uint32_t d = (meas > nom) ? (meas - nom) : (nom - meas);
    return d <= (nom >> 2);
}

/* 1 = 8 B per 15.36 MSPS sample, 2 = twice that (30.72 MSPS, or a duplicated
 * two-antenna ring), 0 = neither. */
static inline uint32_t rate_class(uint32_t meas)
{
    if (rate_in_band(meas, RATE_NOM_Q20)) return 1u;
    if (rate_in_band(meas, RATE_NOM_Q20 << 1)) return 2u;
    return 0u;
}

/* 1/8 moving average that ignores a measurement of another rate class and
 * restarts from a stored value that is not of this class. */
static inline uint32_t rate_ema(uint32_t cur, uint32_t meas, uint32_t nom)
{
    if (!rate_in_band(meas, nom)) return cur;
    return rate_in_band(cur, nom) ? (cur - (cur >> 3) + (meas >> 3)) : meas;
}

/* Ring bytes written in cyc cycles (cyc < 2^32, rate < 2^20: no overflow). */
static inline uint32_t rate_bytes(uint32_t cyc, uint32_t rate_q20)
{
    return (uint32_t)(((uint64_t)cyc * rate_q20) >> 20);
}

/* Could the writer have passed the reader since the last poll? One 4096-output
 * chunk of slack covers the pointer granularity and the work until the next poll. */
static inline int rate_ring_lapped(uint32_t end_lag, uint32_t since, uint32_t ring_len)
{
    return since >= ring_len || end_lag + since + 65536u >= ring_len;
}

/* 2:1 decimation of two 30.72 MSPS samples (packed int16 I | Q << 16): the exact
 * per-lane floor((a + b) / 2) of the CP kernel's SHADD16. Reference for the tests. */
static inline uint32_t rate_iq_avg2(uint32_t a, uint32_t b)
{
    const int32_t i = ((int32_t)(int16_t)(a & 0xffffu) + (int16_t)(b & 0xffffu)) >> 1;
    const int32_t q = ((int32_t)(int16_t)(a >> 16) + (int16_t)(b >> 16)) >> 1;
    return ((uint32_t)i & 0xffffu) | ((uint32_t)q << 16);
}

#endif /* S2_RATE_H */
