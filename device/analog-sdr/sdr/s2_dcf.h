/* SPDX-License-Identifier: GPL-3.0-or-later */
/* s2_dcf.h - complex DC tracker by chord fit, shared by the M7 hook (s2_ap_hook.c, CP offload path) and
 * its host test test_s2_dcf.c. Freestanding: integer only, no libgcc calls. The idea of fitting the circle
 * centre from chords and the 64-bit helpers come from SkinyShark/djAI 73dd169; the fit itself is new. */
#ifndef S2_DCF_H
#define S2_DCF_H
#include <stdint.h>

/* The receiver's DC offset jumps twice per 1 ms subframe, by up to 0.8 of the carrier's radius, and part of
 * each jump ramps away in ~0.14 ms (docs/ANALOG_RESEARCH.md 27.6). A mean cannot follow that: the mean of an
 * FM carrier is not the DC unless its phase is spread evenly.
 *
 * An FM carrier runs on a circle around the DC point c. Two samples on the same circle satisfy
 *     (z1 - z2) . c = (|z1|^2 - |z2|^2) / 2,
 * which is linear in c, so chords give 2x2 normal equations. What matters here:
 *   - Chords span only 5 and 8 samples, in turn along one chain of probes. At sync level the carrier sits on
 *     the skirt of the 10 MHz filter and its circle shrinks to 15-40 %. Samples this close share a radius,
 *     whatever it is. No single carrier frequency closes both chords, except the RX centre.
 *   - Chords on a shrunk circle are summed apart and scaled up at the end, so a sync pulse counts as much as
 *     bright picture.
 *   - Chords whose ends differ in radius around the old DC are left out: the filter dips at fast video edges.
 *     Many of those mean the DC has jumped; then an ungated fit finds it first and the gate runs around that.
 *   - The old DC joins the fit as a prior, weighted by the noise the fit measures. Without a usable carrier or
 *     with one standing still the DC just stays.
 * No radius to track and no state besides the DC and the envelope. */
#define DCF_TAKE   512u  /* segment length the caller aims for */
#define DCF_SHORT  5u    /* chord lengths */
#ifndef DCF_LONG
#define DCF_LONG   8u    /* 21 halves the work: about twice the spikes, a little over the weak-signal test limit */
#endif
#define DCF_PROBES 80u   /* 2 per 13 samples: covers 520. The end of a longer segment is not fitted */
#define DCF_BLK    16u   /* chords summed in 32 bits before they go into the 64-bit totals */
#define DCF_MINC   8u    /* chords needed for a fit */

/* Packed int16 I | Q << 16, two lanes at once */
#if defined(__ARM_FEATURE_DSP)
static inline uint32_t dcf_sub(uint32_t a, uint32_t b)   /* saturating a - b */
{ uint32_t r; __asm__("qsub16 %0, %1, %2" : "=r"(r) : "r"(a), "r"(b)); return r; }
static inline uint32_t dcf_hsub(uint32_t a, uint32_t b)  /* (a - b) / 2 */
{ uint32_t r; __asm__("shsub16 %0, %1, %2" : "=r"(r) : "r"(a), "r"(b)); return r; }
static inline uint32_t dcf_clip(uint32_t a)              /* to -4096..4095 */
{ uint32_t r; __asm__("ssat16 %0, #13, %1" : "=r"(r) : "r"(a)); return r; }
static inline uint32_t dcf_sq(uint32_t a)                /* I^2 + Q^2 */
{ uint32_t r; __asm__("smuad %0, %1, %1" : "=r"(r) : "r"(a)); return r; }
/* s + a.I * b.I, s + a.Q * b.I, s + a.Q * b.Q */
static inline int32_t dcf_ii(int32_t s, uint32_t a, uint32_t b)
{ int32_t r; __asm__("smlabb %0, %1, %2, %3" : "=r"(r) : "r"(a), "r"(b), "r"(s)); return r; }
static inline int32_t dcf_qi(int32_t s, uint32_t a, uint32_t b)
{ int32_t r; __asm__("smlatb %0, %1, %2, %3" : "=r"(r) : "r"(a), "r"(b), "r"(s)); return r; }
static inline int32_t dcf_qq(int32_t s, uint32_t a, uint32_t b)
{ int32_t r; __asm__("smlatt %0, %1, %2, %3" : "=r"(r) : "r"(a), "r"(b), "r"(s)); return r; }
#else
static inline int32_t  dcf_lo(uint32_t a) { return (int16_t)(a & 0xffffu); }
static inline int32_t  dcf_hi(uint32_t a) { return (int16_t)(a >> 16); }
static inline uint32_t dcf_pk(int32_t i, int32_t q) { return ((uint32_t)i & 0xffffu) | ((uint32_t)q << 16); }
static inline int32_t  dcf_sat(int32_t v) { return v > 32767 ? 32767 : (v < -32768 ? -32768 : v); }
static inline uint32_t dcf_sub(uint32_t a, uint32_t b)
{ return dcf_pk(dcf_sat(dcf_lo(a) - dcf_lo(b)), dcf_sat(dcf_hi(a) - dcf_hi(b))); }
static inline uint32_t dcf_hsub(uint32_t a, uint32_t b)
{ return dcf_pk((dcf_lo(a) - dcf_lo(b)) >> 1, (dcf_hi(a) - dcf_hi(b)) >> 1); }
static inline uint32_t dcf_clip(uint32_t a)
{
    const int32_t i = dcf_lo(a), q = dcf_hi(a);
    return dcf_pk(i > 4095 ? 4095 : (i < -4096 ? -4096 : i), q > 4095 ? 4095 : (q < -4096 ? -4096 : q));
}
static inline int32_t dcf_ii(int32_t s, uint32_t a, uint32_t b) { return s + dcf_lo(a) * dcf_lo(b); }
static inline int32_t dcf_qi(int32_t s, uint32_t a, uint32_t b) { return s + dcf_hi(a) * dcf_lo(b); }
static inline int32_t dcf_qq(int32_t s, uint32_t a, uint32_t b) { return s + dcf_hi(a) * dcf_hi(b); }
static inline uint32_t dcf_sq(uint32_t a)
{ return (uint32_t)(dcf_lo(a) * dcf_lo(a)) + (uint32_t)(dcf_hi(a) * dcf_hi(a)); }
#endif

/* 64-bit helpers on 32-bit halves: no libgcc shift calls in the hook */
static uint32_t dcf_bits(int64_t v)
{
    uint32_t hi = (uint32_t)((uint64_t)v >> 32), lo = (uint32_t)v;
    if (hi) return 64u - (uint32_t)__builtin_clz(hi);
    return lo ? 32u - (uint32_t)__builtin_clz(lo) : 0u;
}

static int64_t dcf_asr(int64_t v, uint32_t s)
{
    uint32_t lo = (uint32_t)v;
    int32_t  hi = (int32_t)((uint64_t)v >> 32);
    if (s == 0u) return v;
    if (s >= 32u) {
        s -= 32u;
        lo = (uint32_t)(hi >> (s > 31u ? 31u : s));
        hi >>= 31;
    } else {
        lo = (lo >> s) | ((uint32_t)hi << (32u - s));
        hi >>= s;
    }
    return (int64_t)(((uint64_t)(uint32_t)hi << 32) | lo);
}

/* n * 2^e / d, d > 0, with one 32-bit division; saturates at +-2^18 */
static int32_t dcf_div(int64_t n, int64_t d, int32_t e)
{
    uint32_t nb = dcf_bits(n < 0 ? -n : n), db = dcf_bits(d);
    int32_t rn = (nb > 30u) ? (int32_t)(nb - 30u) : 0;
    if (rn < -e) rn = -e;
    int32_t rd = rn + e;
    if ((int32_t)db - rd > 30) { int32_t x = (int32_t)db - rd - 30; rn += x; rd += x; }
    int32_t num = (int32_t)dcf_asr(n, (uint32_t)rn), den = (int32_t)dcf_asr(d, (uint32_t)rd);
    int32_t q = (den > 0) ? num / den : (num < 0 ? -(1 << 18) : (1 << 18));
    return q > (1 << 18) ? (1 << 18) : (q < -(1 << 18) ? -(1 << 18) : q);
}

/* mm / p, p > 0, to 4 significant bits or better */
static uint64_t dcf_ratio(uint64_t mm, uint32_t p)
{
    const uint32_t nb = dcf_bits((int64_t)mm), s = nb > 32u ? nb - 32u : 0u;
    return (uint64_t)((uint32_t)dcf_asr((int64_t)mm, s) / p) * (1u << s);
}

/* Sums over chords: h = dz / 2, m = (|d1|^2 - |d2|^2) / 4, so h . (DC error) = m */
typedef struct {
    int64_t  xx, xy, yy;         /* h h' */
    int64_t  bx, by, mm;         /* h m, m m */
    uint32_t p, n;               /* |d1|^2 + |d2|^2, >> 6; chords */
} dcf_sum_t;

/* Adds n <= DCF_BLK chords v[] = { h, m }. Samples are clipped to 13 bits and m is scaled to 13 bits here, so
 * the 32-bit sums hold: 16 * 2^12 * 2^12 each. */
static __attribute__((noinline, optimize("O2"))) void dcf_add(dcf_sum_t *t, const uint32_t (*v)[2], uint32_t n)
{
    const uint32_t (*end)[2] = v + n;
    uint32_t top = 0u, sh;
    for (const uint32_t (*q)[2] = v; q < end; q++) top |= (*q)[1] ^ (uint32_t)((int32_t)(*q)[1] >> 31);
    sh = top >> 12 ? 20u - (uint32_t)__builtin_clz(top) : 0u;
    int32_t xx = 0, xy = 0, yy = 0, bx = 0, by = 0, mm = 0;
    for (; v < end; v++) {
        const uint32_t h = (*v)[0], m = (uint32_t)((int32_t)(*v)[1] >> sh);
        xx = dcf_ii(xx, h, h); xy = dcf_qi(xy, h, h); yy = dcf_qq(yy, h, h);
        bx = dcf_ii(bx, h, m); by = dcf_qi(by, h, m); mm = dcf_ii(mm, m, m);
    }
    const int32_t k = (int32_t)(1u << sh);
    t->xx += xx; t->xy += xy; t->yy += yy;
    t->bx += (int64_t)bx * k; t->by += (int64_t)by * k;
    t->mm += (int64_t)((uint64_t)((int64_t)mm * k) * (uint32_t)k);
    t->n  += n;
}

/* One pass over the probe chain around the packed DC c. Chords with |d1|^2 + |d2|^2 below `dim` go to s[1].
 * gate: 3 = leave out chords whose ends differ by more than 1/3 in |d|^2, 0 = take all. */
static __attribute__((noinline, optimize("O2"))) void dcf_pass(const uint32_t *z, const uint32_t *end, uint32_t c,
                                                               uint32_t gate, uint32_t dim, dcf_sum_t *s)
{
    for (uint32_t k = 0u; k < 2u; k++) {
        s[k].xx = 0; s[k].xy = 0; s[k].yy = 0; s[k].bx = 0; s[k].by = 0; s[k].mm = 0;
        s[k].p = 0u; s[k].n = 0u;
    }
    uint32_t v[DCF_BLK][2];      /* bright chords from the front, dim ones from the back */
    uint32_t d1 = dcf_clip(dcf_sub(*z++, c)), p1 = dcf_sq(d1), sp = 0u, sd = 0u;
    while (z < end) {
        const uint32_t *stop = (uint32_t)(end - z) > DCF_BLK ? z + DCF_BLK : end;
        uint32_t (*f)[2] = v, (*b)[2] = v + DCF_BLK;
        while (z < stop) {
            const uint32_t d2 = dcf_clip(dcf_sub(*z++, c)), p2 = dcf_sq(d2);
            const uint32_t p = p1 + p2, h = dcf_hsub(d1, d2);
            const int32_t  dp = (int32_t)(p1 - p2);
            d1 = d2; p1 = p2;
            if ((uint32_t)(dp < 0 ? -dp : dp) * gate > p) continue;
            if (p >= dim) {
                (*f)[0] = h; (*f)[1] = (uint32_t)(dp >> 2); f++;
                sp += p >> 6;
            } else {
                b--; (*b)[0] = h; (*b)[1] = (uint32_t)(dp >> 2);
                sd += p >> 6;
            }
        }
        if (f > v) dcf_add(&s[0], (const uint32_t (*)[2])v, (uint32_t)(f - v));
        if (b < v + DCF_BLK) dcf_add(&s[1], (const uint32_t (*)[2])b, (uint32_t)(v + DCF_BLK - b));
    }
    s[0].p = sp; s[1].p = sd;
}

/* Moves the packed-LSB centre (cx, cy) by the fit: *o = c + (A + l)^-1 (b + l (pull - c)), in 1/16 LSB.
 * prior: weigh the old DC by the measured noise. Returns 0 if the chords hold nothing to fit. */
static __attribute__((noinline)) uint32_t dcf_solve(const dcf_sum_t *s, int32_t cx, int32_t cy, uint32_t prior,
                                                    int32_t pullx, int32_t pully, int32_t *o_x, int32_t *o_y)
{
    const uint32_t n = s[0].n + s[1].n;
    if (n < DCF_MINC) return 0u;
    int64_t xx = s[0].xx, xy = s[0].xy, yy = s[0].yy, bx = s[0].bx, by = s[0].by, mm = s[0].mm;
    uint32_t p = s[0].n ? s[0].p / s[0].n : 0u;          /* mean |d1|^2 + |d2|^2 of the bright chords, >> 6 */
    if (s[1].n) {
        const uint32_t q = s[1].p / s[1].n;
        int32_t w = 1;                                   /* 1 / |d|^2 weight for the shrunk circle, up to 64 */
        if (!p) p = q;
        while (w < 64 && q * (uint32_t)w * 3u < p * 2u) w <<= 1;
        xx += s[1].xx * w; xy += s[1].xy * w; yy += s[1].yy * w;
        bx += s[1].bx * w; by += s[1].by * w; mm += s[1].mm * w;
    }
    if (p == 0u) return 0u;
    /* chords shorter than 1/3 of the radius on average: the carrier stands still, and its noise would pass
     * for a small circle. p is |d|^2 / 32, xx + yy sums |dz|^2 / 4. */
    const int64_t unit = (int64_t)((uint64_t)n * p);
    if (xx + yy < unit) return 0u;
    int64_t l = unit >> 3;
    /* A DC that may move by 1/22 of the radius per segment before the noise of the fit matters:
     * l = mean m^2 / (|d|^2 / 512), and mm / n * 16 / p with p = |d|^2 / 32 */
    if (prior) l += (int64_t)dcf_ratio((uint64_t)mm * 16u, n * p);
    const int64_t a = xx + l, c = yy + l;
    const uint32_t ab = dcf_bits(a > c ? a : c), sh = ab > 15u ? ab - 15u : 0u;
    const int32_t A = (int32_t)dcf_asr(a, sh), B = (int32_t)dcf_asr(xy, sh), C = (int32_t)dcf_asr(c, sh);
    const int32_t L = (int32_t)dcf_asr(l, sh), det = A * C - B * B;
    if (det <= 0) return 0u;
    const int64_t mu = bx < 0 ? -bx : bx, mv = by < 0 ? -by : by;
    const uint32_t bb = dcf_bits(mu > mv ? mu : mv), shb = bb > 30u ? bb - 30u : 0u;
    const int32_t U = (int32_t)dcf_asr(bx, shb), V = (int32_t)dcf_asr(by, shb), e = (int32_t)shb - (int32_t)sh + 4;
    const int32_t px = L * (pullx - cx), py = L * (pully - cy);
    *o_x = cx * 16 + dcf_div((int64_t)U * C - (int64_t)V * B, det, e) + dcf_div((int64_t)px * C - (int64_t)py * B, det, 4);
    *o_y = cy * 16 + dcf_div((int64_t)V * A - (int64_t)U * B, det, e) + dcf_div((int64_t)py * A - (int64_t)px * B, det, 4);
    return 1u;
}

static uint32_t dcf_pack(int32_t x, int32_t y)           /* 1/16 LSB -> rounded, clamped, packed */
{
    x = (x + 8) >> 4; y = (y + 8) >> 4;
    if (x > 4095) x = 4095;
    if (x < -4095) x = -4095;
    if (y > 4095) y = 4095;
    if (y < -4095) y = -4095;
    return ((uint32_t)x & 0xffffu) | ((uint32_t)y << 16);
}

/* Fits the DC of the n_samps samples about to be demodulated (ws words apart) and updates the running DC and
 * the envelope mean_abs. Returns the DC as packed int16 I | Q << 16. */
static __attribute__((noinline)) uint32_t dcf_update(const uint32_t *src, uint32_t ws, uint32_t n_samps,
                                                     int32_t *io_dc_i_q10, int32_t *io_dc_q_q10,
                                                     uint32_t *io_mean_abs)
{
    uint32_t z[DCF_PROBES], n = 0u;
    for (uint32_t k = 0u; k < n_samps && n < DCF_PROBES; k += (n & 1u) ? DCF_SHORT : DCF_LONG) {
        z[n] = src[k * ws];                              /* each probe is read from the ring once */
        n++;
    }
    int32_t x = *io_dc_i_q10 >> 6, y = *io_dc_q_q10 >> 6;                   /* 1/16 LSB */
    uint32_t dc = dcf_pack(x, y);
    if (n <= DCF_MINC) return dc;
    const int32_t x0 = (int16_t)(dc & 0xffffu), y0 = (int32_t)dc >> 16;
    const uint32_t ma0 = *io_mean_abs > 2048u ? 2048u : *io_mean_abs;
    const uint32_t dim = ma0 * ma0;                      /* radius below 0.45 of the carrier's */
    dcf_sum_t s[2];
    dcf_pass(z, z + n, dc, 3u, dim, s);
    if ((s[0].n + s[1].n) * 4u < (n - 1u) * 3u) {        /* the old DC does not fit any more */
        int32_t tx, ty;
        dcf_pass(z, z + n, dc, 0u, dim, s);
        if (dcf_solve(s, x0, y0, 0u, x0, y0, &tx, &ty)) {
            dc = dcf_pack(tx, ty);
            dcf_pass(z, z + n, dc, 3u, dim, s);
        }
    }
    if (dcf_solve(s, (int16_t)(dc & 0xffffu), (int32_t)dc >> 16, 1u, x0, y0, &x, &y)) {
        dc = dcf_pack(x, y);
        *io_dc_i_q10 = x * 64;
        *io_dc_q_q10 = y * 64;
    } else {
        dc = dcf_pack(*io_dc_i_q10 >> 6, *io_dc_q_q10 >> 6);
    }
    uint32_t es = 0u, ne = 0u;
    for (uint32_t i = 0u; i < n; i += 4u, ne += 2u) {
        const uint32_t d = dcf_sub(z[i], dc);
        const int32_t u = (int16_t)(d & 0xffffu), v = (int32_t)d >> 16;
        es += (uint32_t)(u < 0 ? -u : u) + (uint32_t)(v < 0 ? -v : v);
    }
    const uint32_t ma = es / ne;
    *io_mean_abs = *io_mean_abs ? ((*io_mean_abs * 7u + ma) >> 3) : ma;
    return dc;
}

#endif /* S2_DCF_H */
