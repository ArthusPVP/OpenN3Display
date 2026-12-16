/* SPDX-License-Identifier: GPL-3.0-or-later */
/* test_cvbs.c - host tests with exact ground truth: a standard composite generator (525i / 625i half-line VBI)
 * at the levels measured on a real FPV link (sync 22 codes, burst + chroma at 0.6 x standard), optional FM noise
 * and 6 ms gap-fill holes, fed through a ring exactly as the daemon does.
 *   cc -O2 test_cvbs.c cvbs.c cvbs_sync.c cvbs_line.c cvbs_field.c -lm -o test_cvbs && ./test_cvbs */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cvbs_int.h"
#include "channel.h"
#include "../video_lock.h"

#define RING (1u << 20)
static uint8_t ring[RING];
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("  FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

typedef struct {
    const cvbs_std_t *S;
    double fs, cnr_db, chroma_att;
    double hole_every_ms;          /* 0 = no holes */
    int    picture;                /* 0 bars/gradient/step, 1 moving bar */
} gen_t;

static const float BARS[8][3] = { {.75f,.75f,.75f}, {.75f,.75f,0}, {0,.75f,.75f}, {0,.75f,0},
                                  {.75f,0,.75f}, {.75f,0,0}, {0,0,.75f}, {0,0,0} };
/* noise tests: bars clear of 0 and 1, so RGB clipping of the noise does not bias the measured colour */
static const float BARS_LOW[8][3] = { {.6f,.6f,.6f}, {.6f,.6f,.3f}, {.3f,.6f,.6f}, {.3f,.6f,.3f},
                                      {.6f,.3f,.6f}, {.6f,.3f,.3f}, {.3f,.3f,.6f}, {.3f,.3f,.3f} };
static const float (*bars)[3] = BARS;

/* reference picture at frame row fr (0 .. 2*rows-1), pixel x, field index f */
static void picture(const gen_t *g, int fr, int x, int f, float *y, float *u, float *v)
{
    int rows2 = 2 * g->S->active_rows;
    *u = *v = 0.0f;
    if (g->picture >= 100) { *y = (float)(g->picture - 100) / 100.0f; return; }    /* even, 0 .. 100 % white */
    if (g->picture == 1) { *y = (x / 40 == f % 14 + 1) ? 0.9f : 0.1f; return; }   /* bar sweeping right, 40 px/field */
    if (g->picture == 5) { *y = (x < 320) ? 0.25f : 0.55f; return; }
    if (g->picture == 6) { *y = (x < 320) ? 0.00f : 0.96f; return; }
    if (g->picture == 7) { *y = 0.65f; return; }
    if (fr < rows2 / 3) {
        const float *c = bars[x * 8 / 640];
        *y = 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2];
        *u = 0.492f * (c[2] - *y);
        *v = 0.877f * (c[0] - *y);
    } else if (x < 320) {
        *y = (fr & 1) ? 0.8f : 0.2f;                        /* odd frame rows bright: parity check */
    } else {
        *y = x < 480 ? 0.2f : 0.8f;                         /* step at x = 480: horizontal position */
    }
}

/* VBI pulse width (us) of half line h of the frame (0 = none); *vbi: no picture on this half line */
static double pulse(const gen_t *g, int h, int *vbi, int *field2)
{
    const int pal = g->S->id == CVBS_PAL;
    if (!pal) {
        *field2 = h >= 525 && h < 1049 - 0 ? (h >= 525) : 0;
        *field2 = h >= 525;
        if (h < 6 || (h >= 12 && h < 18) || (h >= 525 && h < 531) || (h >= 537 && h < 543)) { *vbi = 1; return 2.3; }
        if ((h >= 6 && h < 12) || (h >= 531 && h < 537)) { *vbi = 1; return 31.778 - 4.7; }
        *vbi = (h < 40) || (h >= 525 && h < 566);
    } else {
        *field2 = h >= 625 && h < 1245;
        if ((h >= 5 && h < 10) || (h >= 620 && h < 625) || (h >= 630 && h < 635) || h >= 1245) { *vbi = 1; return 2.35; }
        if (h < 5 || (h >= 625 && h < 630)) { *vbi = 1; return 32.0 - 4.7; }
        *vbi = (h < 44) || (h >= 620 && h < 670);
    }
    return (h & 1) ? 0.0 : 4.7;
}

/* composite at time t (s): blank 0, white 1 */
static float level(const gen_t *g, double t)
{
    const cvbs_std_t *S = g->S;
    const int pal = S->id == CVBS_PAL, nl = pal ? 625 : 525;
    const double TH = 1.0 / S->fh, hus = TH * 0.5e6;
    double hp = t / TH * 2.0;
    long hall = (long)floor(hp), frame = hall / (2 * nl);
    int h = (int)(hall - frame * 2 * nl);
    double u = (hp - hall) * hus;
    int vbi, f2;
    double w = pulse(g, h, &vbi, &f2);
    const double tip = -1.0 / S->span_ratio, e = 0.15;
    /* Every fourth field after lock, replace the VBI with a burst
     * resembling a valid broad-pulse train displaced by three lines. */
    if (g->picture == 2 && frame >= 2 && frame % 2 == 0 && h < 20) {
        int start = pal ? 6 : 12;
        w = h >= start && h < start + S->broad_n ? hus - 4.7 : 2.3;
    }
    double low = 0.0;
    if (w > 0.0) {
        low = fmin((u + e / 2) / e, (w + e / 2 - u) / e);
        low = low < 0.0 ? 0.0 : (low > 1.0 ? 1.0 : low);
    }
    int vbn, f2n;
    if (pulse(g, (h + 1) % (2 * nl), &vbn, &f2n) > 0.0 && u > hus - e / 2) low = fmax(low, (u - (hus - e / 2)) / e);
    if (vbi) return (float)(low * tip);
    int line = h / 2 + 1;                                   /* frame line, 1-based */
    double ul = u + ((h & 1) ? hus : 0.0);
    double ph = 2.0 * M_PI * S->fsc * t;
    double sw = pal ? ((line & 1) ? 1.0 : -1.0) : 1.0;
    double a = g->chroma_att, lvl = 0.0;
    if (ul >= (pal ? 5.6 : 5.3) && ul < (pal ? 7.85 : 7.81)) {                 /* standard burst position */
        if (pal) lvl += a * S->burst_amp * (-sin(ph) + sw * cos(ph)) * M_SQRT1_2;
        else     lvl += a * -S->burst_amp * sin(ph);
    }
    /* A coherent interferer across the burst and porch must not turn
     * a camera without chroma into a false color source. */
    if (g->picture == 4 && ul >= 5.4 && ul < 9.3)
        lvl += 0.13 * -sin(ph);
    int row = f2 ? line - (pal ? 336 : 284) : line - (pal ? 23 : 21);
    int par = f2;
    if (row >= 0 && row < S->active_rows && ul >= S->act_us0 && ul < S->act_us0 + S->act_us) {
        int x = (int)((ul - S->act_us0) / S->act_us * 640.0);
        float yy, uu, vv;
        picture(g, 2 * row + par, x, (int)(frame * 2 + f2), &yy, &uu, &vv);
        lvl += yy + a * (uu * sin(ph) + sw * vv * cos(ph));
    }
    return (float)(lvl * (1.0 - low) + low * tip);
}

typedef struct { int fields, il, par_ok, par_seen, corrections; double conc; } run_t;

/* generate n samples, feed through ring + decoder; cb gets each closed field */
static unsigned g_seed = 12345;
static double (*g_cnr_at)(double);
static double g_tilt;                    /* drift of all levels along a field (AC-coupled transmitter), +- codes */
static double g_detune;                  /* raw steps of 60 kHz that the transmitter is above the tuning */
static double g_gap;                     /* lines missing from the stream after 0.15 s, without a mark */
static run_t run(const gen_t *g, long n, void (*cb)(const cvbs_t *, int, void *), void *ctx)
{
    static int8_t sig[16 << 20];
    const double blank = -29.0 + g_detune, sync = 22.0, gain = sync * g->S->span_ratio;
    double sig_n = g->cnr_db != 0 ? pow(10.0, -g->cnr_db / 20.0) / sqrt(2.0) : 0.0, phase = 0, pi_ = 1, pq_ = 0;
    unsigned seed = g_seed;
    for (long k = 0; k < n; k++) {
        double code = blank + gain * level(g, 3e-3 + k / g->fs + (k >= (long)(0.15 * g->fs) ? g_gap / g->S->fh : 0.0));
        code += g_tilt * sin(2 * M_PI * g->S->fh * 2.0 / (g->S->id == CVBS_PAL ? 625 : 525) * k / g->fs);
        if (g_cnr_at && k % 1024 == 0) sig_n = pow(10.0, -g_cnr_at(k / g->fs) / 20.0) / sqrt(2.0);
        if (sig_n > 0.0) {
            phase += M_PI * code / 127.0;
            double gn1, gn2;
            seed = seed * 1103515245u + 12345u; double r1 = ((seed >> 8) & 0xffffff) / 16777216.0 + 1e-9;
            seed = seed * 1103515245u + 12345u; double r2 = ((seed >> 8) & 0xffffff) / 16777216.0;
            gn1 = sqrt(-2 * log(r1)) * cos(2 * M_PI * r2); gn2 = sqrt(-2 * log(r1)) * sin(2 * M_PI * r2);
            double i = cos(phase) + sig_n * gn1, q = sin(phase) + sig_n * gn2;
            code = atan2(q * pi_ - i * pq_, i * pi_ + q * pq_) * 127.0 / M_PI;
            pi_ = i; pq_ = q;
        }
        long c = lround(code);
        sig[k] = (int8_t)(c < -127 ? -127 : (c > 127 ? 127 : c));
    }
    cvbs_t *d = calloc(1, cvbs_sizeof());
    cvbs_cfg_t cfg = { (uint32_t)g->fs, CVBS_AUTO, CVBS_MODE_COLOR, CVBS_DEINT_BOB, 0, 1, 0 };
    cfg.channel_filter = g->picture == 2;
    cfg.sat_pct = 100;                   /* measure against the standard level */
    if (g->picture == 3 || g->picture == 4 || g->picture == 5 || g->picture == 6 || g->picture == 7) {
        cfg.preset = CVBS_PRESET_HYBRID;
        cfg.deint = CVBS_DEINT_WEAVE;
    }
    if (g->picture == 5 || g->picture == 6) cfg.auto_level = 1;
    cvbs_init(d, &cfg);
    cvbs_span_t holes[64];
    int nh = 0;
    if (g->hole_every_ms > 0) {
        for (double t = 7.3e-3; t * g->fs + 0.006 * g->fs < n && nh < 64; t += g->hole_every_ms * 1e-3 * (0.8 + 0.4 * (nh % 3) / 2.0)) {
            holes[nh].s = (uint64_t)(t * g->fs); holes[nh].e = holes[nh].s + (uint64_t)(0.006 * g->fs); nh++;
        }
    }
    cvbs_view_t v = { ring, RING - 1, 0, 0, holes, 0 };
    run_t r = {0};
    int last_par = -1;
    for (long off = 0; off < n; off += 16384) {
        long m = n - off < 16384 ? n - off : 16384;
        uint8_t fill = (uint8_t)cvbs_fill_byte(d);
        for (long i = 0; i < m; i++) {
            uint64_t p = (uint64_t)(off + i);
            uint8_t b = (uint8_t)sig[off + i];
            for (int k = 0; k < nh; k++) if (p >= holes[k].s && p < holes[k].e) { b = fill; break; }
            ring[p & (RING - 1)] = b;
        }
        v.wr = (uint64_t)(off + m);
        v.n_holes = 0;
        for (int k = 0; k < nh; k++) if (holes[k].s < v.wr) v.n_holes = k + 1;
        for (int it = 0; it < 64 && cvbs_need(d) <= v.wr; it++) {
            cvbs_out_t o;
            cvbs_step(d, &v, &o);
            if (o.field_done) {
                int rows, par;
                cvbs_field(d, &rows, &par);
                r.fields++;
                if (last_par >= 0) { r.par_seen++; r.par_ok += par != last_par; }
                last_par = par;
                if (cb) cb(d, r.fields, ctx);
            }
            if (o.rows_to == o.rows_from && !o.field_done) break;
        }
    }
    r.corrections = cvbs_stats(d)->vsync_fix;
    r.il = cvbs_stats(d)->interlaced;
    r.conc = r.fields ? (double)cvbs_stats(d)->rows_concealed / (r.fields * g->S->active_rows) : 0.0;
    free(d);
    return r;
}

/* ---------------------------------------------------------------- checks on each field */

typedef struct { const gen_t *g; int checked; double bar_err, grad_err, step_x; int nstep; double cgain, chue; int nc; } chk_t;

static void px(uint32_t p, float *r, float *gg, float *b) { *r = (p >> 16 & 255) / 255.0f; *gg = (p >> 8 & 255) / 255.0f; *b = (p & 255) / 255.0f; }

static int g_verbose;
static void check_field(const cvbs_t *d, int idx, void *ctx)
{
    chk_t *c = (chk_t *)ctx;
    if (idx < (c->g->hole_every_ms > 0 ? 8 : 4)) return;     /* settle (ACC, levels; 4-field concealment history) */
    int rows, par;
    const uint32_t *fb = cvbs_field(d, &rows, &par);
    c->checked++;
    if (g_verbose && idx == 6) {
        for (int b = 0; b < 8; b++) {
            float r, gg, bb; px(fb[20 * 640 + b * 80 + 40], &r, &gg, &bb);
            printf("    bar %d got %.2f %.2f %.2f want %.2f %.2f %.2f\n", b, r, gg, bb, bars[b][0], bars[b][1], bars[b][2]);
        }
        for (int y = rows / 3 + 6; y < rows; y += 30) {
            float r, gg, bb; px(fb[y * 640 + 160], &r, &gg, &bb);
            printf("    row %3d par %d Y %.3f want %.3f\n", y, par, 0.299f * r + 0.587f * gg + 0.114f * bb, 0.1f + 0.8f * (float)(2 * y + par) / (float)(2 * rows));
        }
        const cvbs_stats_t *st = cvbs_stats(d);
        printf("    sync %.2f blank %.2f burst %.2f L %.3f\n", st->sync_h, st->blank, st->burst, st->line_len);
    }
    for (int b = 0; b < 8; b++) {                           /* bar centres, rows 10..30 */
        float er = 0;
        for (int y = 10; y < 30; y++) {
            float r, gg, bb;
            px(fb[y * 640 + b * 80 + 40], &r, &gg, &bb);
            er += fabsf(r - bars[b][0]) + fabsf(gg - bars[b][1]) + fabsf(bb - bars[b][2]);
        }
        er /= 20 * 3;
        if (er > c->bar_err) c->bar_err = er;
    }
    for (int y = rows / 3 + 6; y < rows - 4; y += 7) {      /* frame row 2y + par: dark if even, bright if odd */
        float acc = 0;
        for (int x = 120; x < 200; x++) { float r, gg, bb; px(fb[y * 640 + x], &r, &gg, &bb); acc += 0.299f * r + 0.587f * gg + 0.114f * bb; }
        float want = par ? 0.8f : 0.2f, e = fabsf(acc / 80 - want);
        if (e > c->grad_err) c->grad_err = e;
        if (g_verbose > 1 && e > 0.3f) printf("    field %d par %d row %d pattern %.2f (want %.2f) cuts %u\n", idx, par, y, acc / 80, want, cvbs_stats(d)->cuts);
    }
    {   /* chroma: decoded U/V of the 6 coloured bars vs truth -> gain and hue error (least squares, complex) */
        double nr = 0, ni = 0, dd = 0;
        for (int b = 1; b < 7; b++) {
            float y0 = 0.299f * bars[b][0] + 0.587f * bars[b][1] + 0.114f * bars[b][2];
            double tu = 0.492 * (bars[b][2] - y0), tv = 0.877 * (bars[b][0] - y0), du = 0, dv = 0;
            for (int x = b * 80 + 30; x < b * 80 + 50; x++) {
                float r, gg, bb; px(fb[20 * 640 + x], &r, &gg, &bb);
                float yy = 0.299f * r + 0.587f * gg + 0.114f * bb;
                du += 0.492 * (bb - yy) / 20; dv += 0.877 * (r - yy) / 20;
            }
            nr += du * tu + dv * tv; ni += dv * tu - du * tv; dd += tu * tu + tv * tv;
        }
        c->cgain += sqrt(nr * nr + ni * ni) / dd; c->chue += atan2(ni, nr) * 180 / M_PI; c->nc++;
    }
    int y = rows - 10;                                      /* 50 % crossing of the step */
    for (int x = 440; x < 520; x++) {
        float r0, g0, b0, r1, g1, b1;
        px(fb[y * 640 + x], &r0, &g0, &b0);
        px(fb[y * 640 + x + 1], &r1, &g1, &b1);
        if (g0 < 0.5f && g1 >= 0.5f) { c->step_x += x + (0.5f - g0) / (g1 - g0) + 0.5f; c->nstep++; break; }
    }
}

static void test_standard(const char *name, const cvbs_std_t *S, double cnr, double holes)
{
    bars = cnr > 0 ? BARS_LOW : BARS;
    gen_t g = { S, 15.36e6, cnr, 0.6, holes, 0 };
    chk_t c = { &g, 0, 0, 0, 0, 0, 0, 0, 0 };
    run_t r = run(&g, (long)(0.25 * 15.36e6), check_field, &c);
    double sx = c.nstep ? c.step_x / c.nstep : -1;
    printf("%-22s fields %2d il %d par %d/%d conc %4.1f%%  bars %.3f  chroma gain %.3f hue %+5.1f deg  parity-rows %.3f  step x %.2f\n",
           name, r.fields, r.il, r.par_ok, r.par_seen, 100 * r.conc, c.bar_err, c.nc ? c.cgain / c.nc : 0, c.nc ? c.chue / c.nc : 0, c.grad_err, sx);
    double want_fields = 0.25 * (S->id == CVBS_PAL ? 50.0 : 59.94);
    CHECK(r.fields >= want_fields - 4, "%s: %d fields (want ~%.0f)", name, r.fields, want_fields);
    CHECK(r.il == 1 && r.par_ok == r.par_seen, "%s: interlace/parity", name);
    CHECK(c.bar_err < (cnr > 0 ? 0.15 : 0.04), "%s: colour bars off by %.3f", name, c.bar_err);   /* noise: RGB clipping bias */
    CHECK(c.grad_err < 0.12, "%s: frame-row parity pattern off by %.3f", name, c.grad_err);
    CHECK(c.nc && fabs(c.cgain / c.nc - 1.0) < (cnr > 0 ? 0.12 : 0.04) && fabs(c.chue / c.nc) < 3.0, "%s: chroma gain %.3f hue %.1f", name, c.cgain / c.nc, c.chue / c.nc);
    CHECK(fabs(sx - 480.0) < 1.0, "%s: horizontal step at %.2f (want 480)", name, sx);
}

/* moving bar + holes: concealed rows must follow the motion (newest field), never a black band */
typedef struct { int checked; double worst; } mv_t;
static void check_motion(const cvbs_t *d, int idx, void *ctx)
{
    mv_t *m = (mv_t *)ctx;
    if (idx < 6) return;
    int rows, par;
    const uint32_t *fb = cvbs_field(d, &rows, &par);
    int f = idx - 1;                                         /* not exact: compare row profiles instead */
    (void)f;
    double worst = 0;
    for (int y = 0; y < rows; y += 3) {                      /* every row has the bar somewhere: one bright run */
        int bright = 0;
        for (int x = 0; x < 640; x++) bright += ((fb[y * 640 + x] >> 8) & 255) > 128;
        double e = fabs(bright - 40.0) / 40.0;
        if (e > worst) worst = e;
    }
    if (worst > m->worst) {
        m->worst = worst;
        if (g_verbose) printf("    motion worst %.2f at field %d\n", worst, idx);
    }
    m->checked++;
}

static void check_yuv(const cvbs_t *d, int field, void *ctx)
{
    if (field < 4) return;
    int color = *(const int *)ctx;
    CHECK(cvbs_is_yuv(d) && cvbs_stats(d)->color == color, "HYBRID color gate");
    int rows, frame_h, full;
    unsigned native[640];
    cvbs_native_geometry(d, &rows, &frame_h, &full);
    CHECK(full && rows == frame_h && (rows == 480 || rows == 576), "HYBRID weave geometry");
    cvbs_render_native_rows(d, native, 640, 0, 1);
    const uint8_t *line = (const uint8_t *)native;
    for (int x = 0; x < 640; ++x) CHECK(line[x] >= 16 && line[x] <= 235, "studio-range luma");
    if (!color) {
        for (int x = 640; x < 1280; ++x) CHECK(line[x] == 128, "monochrome chroma");
    }
}

typedef struct { int full_scale; float gain, black; int lo_y, hi_y; } ae_chk_t;
static void check_ae(const cvbs_t *d, int idx, void *ctx)
{
    ae_chk_t *c = (ae_chk_t *)ctx;
    if (idx < 10) return;
    int rows, frame_h, full;
    unsigned native[640];
    cvbs_native_geometry(d, &rows, &frame_h, &full);
    cvbs_render_native_rows(d, native, 640, 0, 1);
    const uint8_t *line = (const uint8_t *)native;
    c->gain = d->ae_gain;
    c->black = d->ae_black;
    c->lo_y = line[160];
    c->hi_y = line[480];
}

/* A transmitter's levels drift along each field. An even picture must stay even: no brightness edge where one
 * strip ends and the next begins, and the same contrast in the whole field. */
typedef struct { double sum[CVBS_H_MAX]; int n, rows; } even_t;
static void add_rows(const cvbs_t *d, int idx, void *ctx)
{
    even_t *e = (even_t *)ctx;
    int rows, par;
    if (idx < 10) return;
    const uint8_t *f = (const uint8_t *)cvbs_field(d, &rows, &par);
    e->rows = rows;
    e->n++;
    for (int y = 0; y < rows; y++)
        for (int x = 100; x < 540; x++) e->sum[y] += f[y * CVBS_YUV_ROW + x] / 440.0;
}

static void test_level_drift(void)
{
    const cvbs_std_t *const std[2] = { &CVBS_STD_NTSC_M, &CVBS_STD_PAL_BG };
    for (int s = 0; s < 2; s++)
        for (int sign = -1; sign <= 1; sign++) {
            gen_t g = { std[s], 15.36e6, 25, 0.0, 0, 7 };
            even_t e = {{0}, 0, 0};
            g_tilt = 0.7 * sign;
            run(&g, (long)(0.6 * g.fs), add_rows, &e);
            double edge = 0.0, lo = 1e9, hi = -1e9;
            for (int y = 4; y < e.rows - 4; y++) { double m = e.sum[y] / e.n; lo = fmin(lo, m); hi = fmax(hi, m); }
            for (int k = 1; k < CVBS_STRIPS; k++) {
                const int b = k * e.rows / CVBS_STRIPS;
                double up = 0.0, dn = 0.0;
                for (int i = 0; i < 4; i++) { up += e.sum[b - 1 - i] / (4.0 * e.n); dn += e.sum[b + i] / (4.0 * e.n); }
                edge = fmax(edge, fabs(dn - up));
            }
            printf("%s level drift %+.1f: strip edge %.2f, whole field %.2f of 219\n", s ? "PAL" : "NTSC", g_tilt, edge, hi - lo);
            CHECK(e.n > 10 && edge < 0.6, "brightness edge between strips: %.2f", edge);
            CHECK(hi - lo < 3.0, "even picture rendered uneven: %.2f", hi - lo);
        }
    g_tilt = 0.0;
}

/* The levels move with the tuning: that tells how far off the channel is. */
static void saw_carrier(const cvbs_t *d, int idx, void *ctx) { if (idx > 10) *(int *)ctx = cvbs_carrier_khz(d); }
static void test_carrier(void)
{
    const cvbs_std_t *const std[2] = { &CVBS_STD_NTSC_M, &CVBS_STD_PAL_BG };
    for (int s = 0; s < 2; s++)
        for (int mhz = -1; mhz <= 5; mhz++) {
            gen_t g = { std[s], 15.36e6, 0, 0.6, 0, 0 };
            int khz = 99999;
            bars = BARS;
            g_detune = mhz * 256.0 / 15.36;
            run(&g, (long)(0.6 * g.fs), saw_carrier, &khz);
            CHECK(abs(khz - 1000 * mhz) < 350, "%s, transmitter %+d MHz: %d kHz", s ? "PAL" : "NTSC", mhz, khz);
        }
    g_detune = 0;
    cvbs_t *d = calloc(1, cvbs_sizeof());
    cvbs_cfg_t cfg = { 15360000u, CVBS_AUTO, CVBS_MODE_COLOR, CVBS_DEINT_BOB, 1, 1, 0 };
    cvbs_init(d, &cfg);
    d->blank = -42.4f; d->sync_h = 34.8f;    /* a drone on A1, bench recording, with the polarity turned over */
    CHECK(d->cfg.invert && abs(cvbs_carrier_khz(d)) < 100, "%d", cvbs_carrier_khz(d));
    d->blank += 16.67f;
    CHECK(abs(cvbs_carrier_khz(d) + 1000) < 100, "%d", cvbs_carrier_khz(d));
    free(d);
}

/* The stream can miss a piece without a mark (a short radio dropout, a capture). The old line grid then fits by
 * chance: half a line off it still meets the equalizing pulses, a whole number of lines off it meets every line,
 * but the picture is shifted. Both have to end. */
typedef struct { const gen_t *g; double off; int on, fields, back; } gap_t;
static void see_gap(const cvbs_t *d, int idx, void *ctx)
{
    gap_t *c = (gap_t *)ctx;
    const int nl = c->g->S->id == CVBS_PAL ? 625 : 525;
    const double t = cvbs_gt(d, d->lam0);
    if (t < 0.15 * c->g->fs) return;
    /* half lines from where line 0 of this field belongs */
    const double h = ((t / c->g->fs + 3e-3) * c->g->S->fh + g_gap) * 2.0 - (d->par ? nl + 1 : 0);
    (void)idx;
    c->fields++;
    c->off = remainder(h, 2.0 * nl);
    c->on = 100 * d->active_h_edges / d->rows;
    if (fabs(c->off) > 0.3 || c->on < 90) c->back = c->fields;      /* the last field that was wrong */
}

static void test_gaps(void)
{
    const cvbs_std_t *const std[2] = { &CVBS_STD_NTSC_M, &CVBS_STD_PAL_BG };
    static const double gaps[] = { 0.0, 80.25, 37.5, 120.5, 12.0, 100.0, 262.0, 263.0, 312.0, 313.0 };
    for (int s = 0; s < 2; s++)
        for (unsigned i = 0; i < sizeof gaps / sizeof *gaps; i++) {
            gen_t g = { std[s], 15.36e6, 0, 0.6, 0, 0 };
            gap_t c = { &g, 0.0, 0, 0, 0 };
            g_gap = gaps[i];
            run(&g, (long)(0.5 * g.fs), see_gap, &c);
            printf("%s gap of %.2f lines: right after %d fields\n", s ? "PAL" : "NTSC", gaps[i], c.back);
            CHECK(c.fields > 8 && c.on >= 90, "%s, gap of %.2f lines: %d%% of the lines in sync", s ? "PAL" : "NTSC", gaps[i], c.on);
            CHECK(fabs(c.off) < 0.3, "%s, gap of %.2f lines: picture off by %.1f half lines", s ? "PAL" : "NTSC", gaps[i], c.off);
        }
    g_gap = 0.0;
}

int main(int argc, char **argv)
{
    n3_video_lock video = {0};
    for (uint64_t t = 20000; t < 3000000; t += 20000)
        n3_video_lock_field(&video, t, 0, 50);
    CHECK(!n3_video_lock_recent(&video, 2999999), "startup guard / 2-second qualification");
    n3_video_lock_field(&video, 3000000, 0, 50);
    CHECK(n3_video_lock_recent(&video, 3000000), "half the lines qualify");
    n3_video_lock_field(&video, 3020000, 0, 49);
    CHECK(n3_video_lock_recent(&video, 3250000) && !n3_video_lock_recent(&video, 3250001),
          "hold only through a short fade");
    uint8_t before[CVBS_YUV_ROW], scalar[CVBS_YUV_ROW], simd[CVBS_YUV_ROW];
    unsigned seed = 7;
    for (int i = 0; i < 48; ++i) {
        for (int x = 0; x < CVBS_YUV_ROW; ++x) {
            seed = 1664525u * seed + 1013904223u;
            before[x] = (uint8_t)(seed >> 24);
            scalar[x] = simd[x] = (uint8_t)clampi(before[x] + (int)((seed >> 16) % (1 + i)) - i/2, 0, 255);
        }
        cvbs_grain_row_ref(scalar, before);
        cvbs_grain_row(simd, before);
        CHECK(!memcmp(scalar, simd, sizeof scalar), "grain parity %d", i);
    }
    /* Feed an erased raster until the H flywheel expires. */
    cvbs_t *d = calloc(1, cvbs_sizeof());
    cvbs_cfg_t cfg = {.fs = 15360000, .std = CVBS_NTSC};
    cvbs_init(d, &cfg);
    d->gb = d->L_nom;
    d->ga = 1000;
    d->tip = -51;
    d->blank = -29;
    d->sync_h = 22;
    d->have_grid = d->locked = d->vs_done = 1;
    d->step[0] = 262;
    cvbs_view_t view = {ring, RING-1, 0, 0, NULL, 0};
    for (int i = 0; i < 80 && d->have_grid; ++i) {
        cvbs_out_t o;
        if (cvbs_need(d)) view.wr = cvbs_need(d);
        cvbs_step(d, &view, &o);
        if (view.wr < 2000 * d->L_nom) CHECK(d->locked, "premature unlock");
    }
    CHECK(!d->have_grid && view.wr < 2100 * d->L_nom, "missing H timeout");
    cvbs_reset(d);
    d->hist_n = 1;
    d->hist_par[d->hh] = 0;
    d->hist[d->hh][CVBS_W] = 0xff00ff00u;
    d->row_ok[0] = d->row_ok[2] = 1;
    for (int i = 0; i < 3; ++i) {
        d->row_ok[1] = 0;
        hold_lost_lines(d, 1, 2);
        CHECK((d->fb[CVBS_W] == 0xff00ff00u) == (i < 2), "hold limit frame %d", i);
    }
    free(d);
    int8_t spike[] = {-25, 55, -105, -25, -25, 50, 50};
    CHECK(repair_phase(spike, 7, 55) == 1 && spike[1] == -25 && spike[2] == -25 && spike[5] == 50,
          "one phase impulse repaired, step preserved");
    for (int k = 0; k <= 768; ++k) {
        int16_t wave[17];
        for (int j = -8; j <= 8; ++j) wave[j + 8] = (int16_t)lround(16000 * cos(M_PI*k*j/768));
        double gain = fabs(channel_fir(wave + 8, 1) / 16000.0);
        if (k <= 360) CHECK(fabs(gain - 1) < 0.01, "passband %.3f", gain);
        if (k == 600) CHECK(gain > 0.68 && gain < 0.72, "corner %.3f", gain);
        if (k >= 700) CHECK(gain < 0.18, "stopband %.3f", gain);
    }
    g_verbose = argc > 1 ? atoi(argv[1]) : 0;
    if (g_verbose) setvbuf(stdout, 0, _IONBF, 0);
    test_standard("NTSC clean", &CVBS_STD_NTSC_M, 0, 0);
    test_standard("NTSC holes 6ms/35ms", &CVBS_STD_NTSC_M, 0, 35);
    test_standard("NTSC CNR 20 dB", &CVBS_STD_NTSC_M, 20, 0);
    test_standard("PAL clean", &CVBS_STD_PAL_BG, 0, 0);
    test_standard("PAL holes 6ms/35ms", &CVBS_STD_PAL_BG, 0, 35);
    test_standard("PAL CNR 20 dB", &CVBS_STD_PAL_BG, 20, 0);
    for (int pal = 0; pal < 2; ++pal) {
        for (int color = 0; color <= 1; ++color) {
            gen_t yuv = {pal ? &CVBS_STD_PAL_BG : &CVBS_STD_NTSC_M, 15.36e6, 0,
                         color ? 0.6 : 0, 0, color ? 3 : 4};
            run_t r = run(&yuv, (long)(0.25 * yuv.fs), check_yuv, &color);
            CHECK(r.fields >= 9 && r.par_ok == r.par_seen, "HYBRID field cadence");
        }
    }
    {
        gen_t g = { &CVBS_STD_NTSC_M, 15.36e6, 0, 0.6, 30, 1 };
        mv_t m = {0, 0};
        run_t r = run(&g, (long)(0.3 * 15.36e6), check_motion, &m);
        printf("%-26s fields %2d conc %4.1f%%  worst bar-width error %.2f\n", "NTSC motion + holes", r.fields, 100 * r.conc, m.worst);
        CHECK(m.worst < 0.6, "motion concealment (held one field): bar width off by %.2f", m.worst);
    }
    for (int pal = 0; pal < 2; ++pal) {
        gen_t g = { pal ? &CVBS_STD_PAL_BG : &CVBS_STD_NTSC_M, 15.36e6, 20, 0.6, 0, 2 };
        run_t r = run(&g, (long)(0.45 * g.fs), NULL, NULL);
        printf("%s VBI burst: %d fields, %d false origin/parity corrections\n",
               pal ? "PAL" : "NTSC", r.fields, r.corrections);
        CHECK(r.fields >= (pal ? 20 : 24) && !r.corrections && r.par_ok == r.par_seen, "VBI burst flywheel");
    }
    {
        gen_t dim = { &CVBS_STD_NTSC_M, 15.36e6, 0, 0.0, 0, 5 };
        ae_chk_t ac = {0};
        run(&dim, (long)(0.35 * dim.fs), check_ae, &ac);
        CHECK(ac.gain > 1.7f && ac.black > 0.12f, "auto-level stretch low contrast (g=%.2f b=%.2f)", ac.gain, ac.black);
        CHECK(ac.lo_y < 55 && ac.hi_y >= 180, "auto-level rendered Y spread lo=%d hi=%d", ac.lo_y, ac.hi_y);
        gen_t full = { &CVBS_STD_NTSC_M, 15.36e6, 0, 0.0, 0, 6 };
        ae_chk_t fc = {1, 0, 0, 0, 0};
        run(&full, (long)(0.35 * full.fs), check_ae, &fc);
        CHECK(fc.gain < 1.05f && fc.black < 0.02f, "auto-level passthrough full contrast (g=%.2f b=%.2f)", fc.gain, fc.black);
    }
    test_gaps();
    test_level_drift();
    test_carrier();
    printf(fails ? "cvbs: %d FAILED\n" : "cvbs: ALL PASS\n", fails);
    return fails != 0;
}
