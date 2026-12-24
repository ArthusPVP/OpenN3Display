/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host test for s2_tick.h: a synthetic two-antenna FM carrier in a ring like the radio's, with 32 samples of a wrong
 * DC at every 1 ms tick and a new DC behind them. Demodulates with the DC per segment as the CP hook does and counts
 * the samples that are off the transmitted level. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "s2_tick.h"

#define TWO_PI 6.283185307179586
#define MS     15360u
#define N_BLK  23u
#define RING   (N_BLK * TICK_BLK)
static uint32_t ring[RING * 2u], shadow[RING * 2u];
static double   fm[RING];                                    /* transmitted level of each ring sample */
static uint32_t rs = 1u;
static double uni(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs / 4294967296.0; }
static double gauss(void) { double s = -6.0; for (int i = 0; i < 12; i++) s += uni(); return s; }
static int fails, guard;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

typedef struct { double r[2], noise, step, wx[2], wy[2]; uint32_t s, line, first; } sig_t;
typedef struct { uint32_t near_bad, far_bad, ticks, lock_ms; s2_tick_t t; } res_t;

static uint32_t pk(double i, double q) { return (uint32_t)(uint16_t)(int16_t)lround(i) | ((uint32_t)(uint16_t)(int16_t)lround(q) << 16); }

/* `ms` milliseconds, ticks at first + s + k ms; on: look for ticks. gain_ms: the wrong DC changes there. */
static res_t run(sig_t g, uint32_t ms, int on, uint32_t gain_ms, uint32_t skip_ms, uint32_t n_ant)
{
    static s2_tick_t t;
    res_t o;
    memset(&t, 0, sizeof(t)); memset(&o, 0, sizeof(o));
    int32_t dc[4] = { 0, 0, 0, 0 };
    uint32_t ma[2] = { 0u, 0u }, idle[2] = { 0u, 0u };
    double ph = 0.3, lvl = 0.0, cx[2] = { 5, -8 }, cy[2] = { 3, 4 }, pi[2] = { 0, 0 }, pq[2] = { 0, 0 }, ri[2] = { 0, 0 }, rq[2] = { 0, 0 };
    uint32_t wr = 0u, rd = 0u;
    const uint32_t total = ms * MS;
    rs = 4242u;
    while (rd < total) {
        const uint32_t want = 256u + 32u * (uint32_t)(uni() * 120.0);
        for (uint32_t e = rd + want; wr < e; wr++) {         /* the radio writes */
            const uint32_t x = wr % g.line, k = (wr + MS - g.first % MS - g.s) % MS;
            if (k == TICK_WIN)
                for (int a = 0; a < 2; a++) { cx[a] = g.step * g.r[a] * (uni() - 0.5); cy[a] = g.step * g.r[a] * (uni() - 0.5); }
            if (wr / MS == gain_ms && k == 0u && gain_ms) for (int a = 0; a < 2; a++) { g.wx[a] *= -0.7; g.wy[a] *= 1.2; }
            double f, sh = 1.0;
            if (x < 72u) { f = -86.0; sh = 0.3; }
            else if (x < 160u) f = -32.0;
            else { if (x % 80u == 0u) lvl = -25.0 + 65.0 * uni(); f = lvl; }
            ph += f / 128.0 * TWO_PI / 2.0;
            ph = fmod(ph, TWO_PI);
            fm[wr % RING] = f;
            for (uint32_t a = 0u; a < 2u; a++) {
                const double dx = k < TICK_WIN ? g.wx[a] : cx[a], dy = k < TICK_WIN ? g.wy[a] : cy[a];
                ring[(wr % RING) * 2u + a] = a < n_ant ? pk(dx + g.r[a] * sh * cos(ph + a) + g.noise * g.r[a] * gauss(),
                                                            dy + g.r[a] * sh * sin(ph + a) + g.noise * g.r[a] * gauss()) : 0u;
            }
        }
        if (skip_ms && rd / MS == skip_ms) { rd += 9984u; skip_ms = 0u; while (wr < rd) wr++; continue; }   /* a ring snap */
        uint32_t r0 = rd % RING, take = wr - rd, seg[40][3], n = 0u;
        if (take > RING - r0) take = RING - r0;
        if (take > total - rd) take = total - rd;
        if (guard) memcpy(shadow, ring, sizeof(ring));
        const uint32_t ns = tick_segments(&t, on ? N_BLK : 0u, ring, r0, take, 2u, n_ant - 1u, DCF_LONG, dc, ma, idle, seg, 40u);
        for (uint32_t k = 0u; guard && k < RING * 2u; k++)   /* nothing outside of this job is touched */
            if (ring[k] != shadow[k] && (k / 2u < r0 || k / 2u >= r0 + take || n_ant <= k % 2u)) { CHECK(0, "wrote sample %u", k / 2u); break; }
        for (uint32_t i = 0u; i < ns; i++) {
            CHECK((seg[i][0] & 3u) == 0u && seg[i][0], "segment of %u samples", seg[i][0]);
            for (uint32_t k = 0u; k < seg[i][0]; k++, n++) {
                double re = 0.0, im = 0.0;
                for (uint32_t a = 0u; a < n_ant; a++) {      /* as the CP: DC off, [1,1]/2, differential MRC */
                    const uint32_t z = ring[(r0 + n) * 2u + a], d = seg[i][1u + a];
                    const double x = (int16_t)(z & 0xffffu) - (int16_t)(d & 0xffffu), y = ((int32_t)z >> 16) - ((int32_t)d >> 16);
                    const double u = x + ri[a], v = y + rq[a];
                    ri[a] = x; rq[a] = y;
                    re += u * pi[a] + v * pq[a]; im += v * pi[a] - u * pq[a];
                    pi[a] = u; pq[a] = v;
                }
                const uint32_t pos = rd + n, q = (pos + MS - g.first % MS - g.s) % MS;
                const double want_f = 0.5 * (fm[(r0 + n) % RING] + fm[(r0 + n + RING - 1u) % RING]);
                const int edge = fabs(fm[(r0 + n) % RING] - fm[(r0 + n + RING - 1u) % RING]) > 1.0 || fm[(r0 + n) % RING] < -80.0;
                if (pos > total / 2u && !edge && fabs(atan2(im, re) * 256.0 / TWO_PI - want_f) > 12.0) {
                    if (q < 40u) o.near_bad++; else o.far_bad++;
                }
            }
        }
        CHECK(n == take, "segments hold %u of %u samples", n, take);
        rd += take;
        if (t.end && !o.lock_ms) o.lock_ms = rd / MS + 1u;
    }
    o.ticks = ms / 2u;
    o.t = t;
    return o;
}

int main(void)
{
    /* the live case (docs/ANALOG_RESEARCH.md 41): the strong antenna's wrong DC on its circle, the weak one's outside */
    const sig_t live = { { 760, 320 }, 0.02, 0.6, { -668, -735 }, { -436, 446 }, 19u, 976u, 0u };
    res_t a = run(live, 400u, 0, 0u, 0u, 2u), b = run(live, 400u, 1, 0u, 0u, 2u);
    guard = 1; (void)run(live, 90u, 1, 0u, 0u, 2u); (void)run(live, 90u, 1, 0u, 0u, 1u); guard = 0;
    printf("live case: %.1f wrong samples per tick, %.2f with the ticks known, found after %u ms\n",
           (double)a.near_bad / a.ticks, (double)b.near_bad / b.ticks, b.lock_ms);
    CHECK(a.near_bad > 12u * a.ticks, "the fault is not in the test signal: %u", a.near_bad);
    CHECK(b.near_bad * 2u < b.ticks, "%u wrong samples in %u ticks", b.near_bad, b.ticks);
    CHECK(b.far_bad <= a.far_bad + a.far_bad / 10u + 20u, "elsewhere: %u, was %u", b.far_bad, a.far_bad);
    CHECK(b.lock_ms <= 330u && b.t.s >= TICK_LEAD + 18u && b.t.s <= TICK_LEAD + 20u, "found after %u ms at %u", b.lock_ms, b.t.s);

    /* places of the tick, every block, NTSC and PAL lines */
    for (uint32_t s = 5u, f = 0u; s <= 56u; s += 10u, f = (f + 2u) % 5u)
    {
        sig_t g = live;
        g.s = s; g.first = (f + 5u) * TICK_BLK - TICK_LEAD; g.line = (s & 2u) ? 976u : 983u;
        b = run(g, 700u, 1, 0u, 0u, 2u);
        CHECK(b.t.end && b.t.s + 1u >= s && b.t.s <= s + 1u && b.near_bad < b.ticks * 2u, "tick at %u in block %u: found %u, %u wrong in %u",
              s, f, b.t.s, b.near_bad, b.ticks);
    }

    b = run(live, 400u, 1, 300u, 0u, 2u);                    /* a gain step moves the wrong DC: the next tick has it */
    CHECK(b.near_bad < b.ticks, "gain step: %u wrong samples in %u ticks", b.near_bad, b.ticks);
    b = run(live, 900u, 1, 0u, 120u, 2u);                    /* the reader skips 0.65 ms */
    CHECK(b.t.end && b.near_bad < b.ticks, "ring snap: %u wrong samples in %u ticks", b.near_bad, b.ticks);

    sig_t g = live;                                          /* one antenna; the second word stays 0 */
    b = run(g, 400u, 1, 0u, 0u, 1u);
    CHECK(b.t.end && b.near_bad < b.ticks, "one antenna: %u wrong samples in %u ticks", b.near_bad, b.ticks);

    g = live; g.noise = 0.25;                                /* weak: no worse than without */
    a = run(g, 700u, 0, 0u, 0u, 2u); b = run(g, 700u, 1, 0u, 0u, 2u);
    printf("weak signal: %.1f and %.1f wrong samples per tick, elsewhere %u and %u\n",
           (double)a.near_bad / a.ticks, (double)b.near_bad / b.ticks, a.far_bad, b.far_bad);
    CHECK(b.near_bad * 2u < a.near_bad && b.far_bad < a.far_bad * 11u / 10u, "weak: %u of %u, elsewhere %u of %u", b.near_bad, a.near_bad, b.far_bad, a.far_bad);

    for (int pal = 0; pal < 2; pal++) {                      /* no wrong DC: nothing is found, nothing is touched */
        g = live; g.step = 0.0; g.noise = pal ? 0.25 : 0.02; g.line = pal ? 983u : 976u;
        for (int i = 0; i < 2; i++) { g.wx[i] = 0.0; g.wy[i] = 0.0; }
        b = run(g, 900u, 1, 0u, 0u, 2u);
        CHECK(!b.lock_ms, "found a tick after %u ms where there is none", b.lock_ms);
    }

    if (fails) return 1;
    printf("s2_tick: all checks passed\n");
    return 0;
}
