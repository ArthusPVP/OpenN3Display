/* SPDX-License-Identifier: GPL-3.0-or-later */
/* s2_tick.h - the DC segments of one CP job, aligned to the radio's 1 ms tick. Shared by s2_ap_hook.c and its host
 * test test_s2_tick.c. Freestanding, on top of s2_dcf.h.
 *
 * At every 1 ms tick the receiver's DC sits on a wrong value for 32 samples (2.08 us), then on a new one. The wrong
 * value is the same at every tick until the ring is armed again or the gain changes, up to 2.7 of the carrier's
 * radius away (docs/ANALOG_RESEARCH.md 41). Demodulated around the old DC those samples are one dash per tick.
 *   - The DMA starts next to a tick, so ticks begin near a multiple of TICK_BLK ring samples (seen: 10 before to 19
 *     behind), always at the same place, one multiple in five. Blocks here start TICK_LEAD samples early to hold
 *     all of that. Which one and where is learned from the envelope around the old DC: it grows there. A sync pulse
 *     only makes it shrink, so sync cannot pass for a tick.
 *   - The wrong DC is fitted like any other, with a state of its own, and taken off in the ring before the CP reads.
 *   - Nothing found, or an offset too small to see: the segments are the plain ones. */
#ifndef S2_TICK_H
#define S2_TICK_H
#include "s2_dcf.h"

#define TICK_BLK   3072u     /* samples, 1/5 ms; both 8 B rings are whole numbers of it */
#define TICK_LEAD  32u
#define TICK_WIN   32u
#define TICK_PRE   12u       /* samples looked at: from TICK_PRE in front of the block */
#define TICK_SCAN  84u
#define TICK_N     64u       /* ticks per decision */
#define TICK_THR   3072u     /* 1/8 of the envelope's power, over 16 samples and TICK_N ticks */
#define TICK_FIT   28u       /* samples of the window that are fitted: not its two ends */

typedef struct {
    uint32_t blk, ph;        /* ring block read last; its number after the block taken for the tick's, 0..4 */
    uint32_t s, end;         /* first wrong sample of that block; first segment behind it, 0 = not found */
    uint32_t n;
    int32_t  dc_q10[4];      /* the wrong DC, both antennas */
    uint32_t idle[2];
    uint16_t acc[TICK_SCAN];
} s2_tick_t;

/* z: the tick block's first sample. dc, ma: the DC and the envelope in front of it. */
static __attribute__((noinline)) void tick_learn(s2_tick_t *t, const uint32_t *z, uint32_t n_ant,
                                                 const int32_t *dc_q10, const uint32_t *ma)
{
    for (uint32_t a = 0u; a < n_ant; a++) {
        const uint32_t c = dcf_pack(dc_q10[2u * a] >> 6, dc_q10[2u * a + 1u] >> 6);
        const uint32_t m = ma[a] > 2048u ? 2048u : ma[a], r2 = m * m * 5u / 2u;      /* (pi / 2 * mean)^2 */
        const uint32_t nb = dcf_bits(r2), sh = nb > 5u ? nb - 5u : 0u;
        for (uint32_t k = 0u; k < TICK_SCAN; k++) {
            const uint32_t p = dcf_sq(dcf_clip(dcf_sub((z - 2u * TICK_PRE)[2u * k + a], c)));
            const uint32_t e = p > r2 ? p - r2 : 0u;
            t->acc[k] = (uint16_t)(t->acc[k] + ((e < r2 ? e : r2) >> sh));
        }
        if (t->end) {
            uint32_t v[TICK_FIT], j = 0u, env = ma[a];
            for (uint32_t k = 0u; k < TICK_FIT; k++) {                               /* chords of 5 samples */
                v[k] = z[2u * (t->s + 2u + j) + a];
                j += 5u;
                if (j >= TICK_FIT) j -= TICK_FIT;
            }
            (void)dcf_fit(v, TICK_FIT, &t->dc_q10[2u * a], &t->dc_q10[2u * a + 1u], &env, &t->idle[a]);
        }
    }
    if (++t->n < TICK_N) return;
    uint32_t best = TICK_THR, s = 0u;
    for (uint32_t k = 4u; k <= 56u; k++) {                   /* the steepest rise: 16 samples against the 16 before */
        uint32_t up = 0u, lo = 0u;
        for (uint32_t j = 0u; j < 16u; j++) { up += t->acc[TICK_PRE + k + j]; lo += t->acc[TICK_PRE + k - 16u + j]; }
        if (up > lo && up - lo > best) { best = up - lo; s = k; }
    }
    if (s && !t->end)
        for (uint32_t i = 0u; i < 4u; i++) t->dc_q10[i] = dc_q10[i];
    if (!s) t->ph = t->ph ? t->ph - 1u : 4u;                 /* try the next block */
    t->s   = s;
    t->end = s ? (s & ~3u) + TICK_WIN : 0u;
    t->n   = 0u;
    for (uint32_t k = 0u; k < TICK_SCAN; k++) t->acc[k] = 0u;
}

/* Moves the wrong samples among k0 .. k1 - 1 of the tick block z from the wrong DC to the segment's. */
static __attribute__((noinline)) void tick_fix(const s2_tick_t *t, uint32_t *z, uint32_t k0, uint32_t k1,
                                               uint32_t n_ant, const uint32_t *dc)
{
    if (k0 < t->s) k0 = t->s;
    if (k1 > t->s + TICK_WIN) k1 = t->s + TICK_WIN;
    for (uint32_t a = 0u; a < n_ant; a++) {
        const uint32_t d = dcf_sub(dcf_pack(t->dc_q10[2u * a] >> 6, t->dc_q10[2u * a + 1u] >> 6), dc[a]);
        for (uint32_t k = k0; k < k1; k++) z[2u * k + a] = dcf_sub(z[2u * k + a], d);
    }
}

/* Splits the `take` samples from ring sample r0 into segments seg[] = { samples, DC A, DC B } and returns how many.
 * ws words per sample, the second antenna b_off words behind the first (0: one antenna). n_blk: TICK_BLK blocks per
 * ring, 0 = do not look for ticks (only a ring of 8 B samples may). */
static __attribute__((noinline)) uint32_t tick_segments(s2_tick_t *t, uint32_t n_blk, uint32_t *ring, uint32_t r0,
                                                        uint32_t take, uint32_t ws, uint32_t b_off, uint32_t lng,
                                                        int32_t *dc_q10, uint32_t *ma, uint32_t *idle,
                                                        volatile uint32_t (*seg)[3], uint32_t max_seg)
{
    const uint32_t n_ant = b_off ? 2u : 1u;
    uint32_t ns = 0u, off = 0u;
    while (off < take && ns < max_seg) {
        uint32_t len = take - off, m = 0u, hold = 0u, d[2] = { 0u, 0u };
        uint32_t *s = ring + (r0 + off) * ws;
        if (n_blk) {
            uint32_t b = (r0 + off + TICK_LEAD) / TICK_BLK;
            m = r0 + off + TICK_LEAD - b * TICK_BLK;
            if (b == n_blk) b = 0u;                          /* block 0 starts at the end of the ring */
            t->ph  = (t->ph + b + (b < t->blk ? n_blk : 0u) - t->blk) % 5u;
            t->blk = b;
            /* not while the reader is behind: noise without a carrier costs the fit twice as much already */
            if (t->ph == 0u && m == 0u && lng != DCF_LEAN && len >= TICK_SCAN)
                tick_learn(t, s, n_ant, dc_q10, ma);
            hold = t->ph == 0u && m < t->end;
            const uint32_t cut = (hold ? t->end : TICK_BLK) - m;
            if ((hold || t->ph == 4u) && len > cut) len = cut;                       /* a cut in front of the tick */
        }
        /* a short rest joins the last segment: too few samples for a fit of its own */
        if (!hold && len >= DCF_TAKE + DCF_TAKE / 4u && ns < max_seg - 1u) len = DCF_TAKE;
        if (hold) {                                          /* up to the new DC: nothing to fit */
            for (uint32_t a = 0u; a < n_ant; a++) d[a] = dcf_pack(dc_q10[2u * a] >> 6, dc_q10[2u * a + 1u] >> 6);
        } else if (b_off) {
            dcf_update2(s, ws, b_off, len, lng, dc_q10, ma, idle, d);
        } else {
            d[0] = dcf_update(s, ws, len, lng, &dc_q10[0], &dc_q10[1], &ma[0], &idle[0]);
        }
        if (n_blk && t->ph == 0u && t->end && m < t->s + TICK_WIN) tick_fix(t, s - m * ws, m, m + len, n_ant, d);
        seg[ns][0] = len;
        seg[ns][1] = d[0];
        seg[ns][2] = d[1];
        ns++;
        off += len;
    }
    return ns;
}

#endif /* S2_TICK_H */
