/* SPDX-License-Identifier: MIT */
/* n3_scale_yuv.h - Fast MIT Catmull-Rom-H + Bilinear-V YUV (640xH) -> 1920x1080 NV12 scaler.
 *
 * Matches SHM3_SCALER_SHARP tradeoffs for 1.2 GHz Cortex-A55 (N3):
 * - 4-tap Catmull-Rom horizontal luma (exact 3x vst3q_u8 in 16:9; unsigned vqtbl1q_u8 in 4:3)
 * - Row-level NEON stroke detector + OSD nearest-neighbor stroke guard
 * - 2-tap bilinear vertical Y + bilinear Chroma (7.68 KB total L1 cache, zero ringing)
 * - Incremental strip rendering via cubic_out_rows_ready()
 */
#ifndef N3_SCALE_YUV_H
#define N3_SCALE_YUV_H

#include <stdint.h>
#include <string.h>
#if defined(__aarch64__) && !defined(N3_SCALE_NO_NEON)
#include <arm_neon.h>
#define N3_SCALE_NEON 1
#endif

enum { CUBIC_GROUP = 16, CUBIC_Y_ROWS = 2, CUBIC_C_ROWS = 2 };

typedef struct {
    uint16_t offset;
    uint8_t index[4][CUBIC_GROUP];
    uint8_t weight[4][CUBIC_GROUP]; /* |w| / 128: taps 0,3 negative; 1,2 positive */
} cubic_group;

typedef struct {
    uint16_t offset;
    uint8_t index[2][CUBIC_GROUP];
    uint8_t weight[2][CUBIC_GROUP]; /* w0 + w1 == 128 */
} cubic_lin_group;

typedef struct {
    uint16_t row0, row1;
    uint8_t w0, w1;                 /* w0 + w1 == 128 */
} cubic_linear_v;

typedef struct {
    int height, aspect, field, parity, x, w;
    uint16_t y_near[1920];
    cubic_group y[1920 / CUBIC_GROUP];
    cubic_lin_group c[960 / CUBIC_GROUP];
    cubic_linear_v dy[1080];
    cubic_linear_v dc[540];
} cubic_geometry;

typedef struct {
    int tag_y[CUBIC_Y_ROWS];
    int tag_c[CUBIC_C_ROWS];
    uint8_t y[CUBIC_Y_ROWS][1920] __attribute__((aligned(64)));
    uint8_t uv[CUBIC_C_ROWS][1920] __attribute__((aligned(64)));
} cubic_rows;

static inline int cubic_clip(int v, int max)
{
    return v < 0 ? 0 : v > max ? max : v;
}

static inline void cubic_cache_reset(cubic_rows *cache)
{
    for (int i = 0; i < CUBIC_Y_ROWS; ++i) cache->tag_y[i] = -1;
    for (int i = 0; i < CUBIC_C_ROWS; ++i) cache->tag_c[i] = -1;
}

/* Catmull-Rom taps at fractional t in [0, 1): |w| / 128 with w1 + w2 - w0 - w3 == 128. */
static void cubic_taps(double at, int extent, uint16_t idx[4], uint8_t w[4], uint16_t *near_out)
{
    int middle = (int)at;
    if (at < middle) --middle;
    double t = at - middle;
    double t2 = t * t, t3 = t2 * t;
    double a = -0.5 * t3 + t2 - 0.5 * t;
    double b = 1.5 * t3 - 2.5 * t2 + 1.0;
    double c = -1.5 * t3 + 2.0 * t2 + 0.5 * t;
    double d = 0.5 * t3 - 0.5 * t2;
    int n0 = (int)(-a * 128.0 + 0.5);
    int n3 = (int)(-d * 128.0 + 0.5);
    int p1 = (int)(b * 128.0 + 0.5);
    int p2 = (int)(c * 128.0 + 0.5);
    int err = 128 - (p1 + p2 - n0 - n3);
    if (p1 >= p2) p1 += err; else p2 += err;
    w[0] = (uint8_t)n0; w[1] = (uint8_t)p1; w[2] = (uint8_t)p2; w[3] = (uint8_t)n3;
    for (int k = 0; k < 4; ++k) idx[k] = (uint16_t)cubic_clip(middle + k - 1, extent - 1);
    if (near_out) {
        double nr = at + 0.5;
        *near_out = (uint16_t)cubic_clip(nr < 0.0 ? 0 : (int)nr, extent - 1);
    }
}

static void cubic_linear_taps(double at, int extent, uint16_t *r0, uint16_t *r1, uint8_t *w0, uint8_t *w1)
{
    int b = (int)at;
    if (at < b) --b;
    double t = at - b;
    int b1 = (int)(t * 128.0 + 0.5);
    if (b1 < 0) b1 = 0; else if (b1 > 128) b1 = 128;
    *r0 = (uint16_t)cubic_clip(b, extent - 1);
    *r1 = (uint16_t)cubic_clip(b + 1, extent - 1);
    *w1 = (uint8_t)b1;
    *w0 = (uint8_t)(128 - b1);
}

static void cubic_horizontal_y(cubic_group *table, int in, int out, uint16_t *near_tbl)
{
    for (int x = 0; x < out; x += CUBIC_GROUP) {
        cubic_group *g = table++;
        uint16_t idx[CUBIC_GROUP][4];
        for (int lane = 0; lane < CUBIC_GROUP; ++lane) {
            double pos = (x + lane + 0.5) * in / out - 0.5;
            uint8_t w[4];
            uint16_t nr = 0;
            cubic_taps(pos, in, idx[lane], w, near_tbl ? &nr : NULL);
            if (near_tbl) near_tbl[x + lane] = nr;
            for (int k = 0; k < 4; ++k) g->weight[k][lane] = w[k];
        }
        int base = cubic_clip((int)idx[0][0], in - 16);
        g->offset = (uint16_t)base;
        for (int lane = 0; lane < CUBIC_GROUP; ++lane) {
            for (int k = 0; k < 4; ++k) g->index[k][lane] = (uint8_t)(idx[lane][k] - base);
        }
    }
}

static void cubic_horizontal_c(cubic_lin_group *table, int in, int out)
{
    for (int x = 0; x < out; x += CUBIC_GROUP) {
        cubic_lin_group *g = table++;
        uint16_t i0[CUBIC_GROUP], i1[CUBIC_GROUP];
        for (int lane = 0; lane < CUBIC_GROUP; ++lane) {
            double pos = (x + lane + 0.5) * in / out - 0.5;
            cubic_linear_taps(pos, in, &i0[lane], &i1[lane], &g->weight[0][lane], &g->weight[1][lane]);
        }
        int base = cubic_clip((int)i0[0], in - 16);
        g->offset = (uint16_t)base;
        for (int lane = 0; lane < CUBIC_GROUP; ++lane) {
            g->index[0][lane] = (uint8_t)(i0[lane] - base);
            g->index[1][lane] = (uint8_t)(i1[lane] - base);
        }
    }
}

static void cubic_setup(cubic_geometry *g, int height, int aspect, int field, int parity)
{
    aspect = aspect ? 1 : 0;
    field = field ? 1 : 0;
    parity = (field && parity) ? 1 : 0;
    if (g->height == height && g->aspect == aspect && g->field == field && g->parity == parity)
        return;
    g->height = height;
    g->aspect = aspect;
    g->field = field;
    g->parity = parity;
    g->w = aspect ? 1920 : 1440;
    g->x = (1920 - g->w) / 2;
    cubic_horizontal_y(g->y, 640, g->w, g->y_near);
    cubic_horizontal_c(g->c, 320, g->w / 2);
    for (int y = 0; y < 1080; ++y) {
        double at = (y + 0.5) * height / 1080.0 - 0.5;
        if (field) at += 0.25 - 0.5 * parity;
        cubic_linear_taps(at, height, &g->dy[y].row0, &g->dy[y].row1,
                          &g->dy[y].w0, &g->dy[y].w1);
        if (!(y & 1)) {
            at += 0.5 * height / 1080.0;
            cubic_linear_taps(at, height, &g->dc[y / 2].row0, &g->dc[y / 2].row1,
                              &g->dc[y / 2].w0, &g->dc[y / 2].w1);
        }
    }
}

/* Output rows [0..n) (even bound, whole NV12 UV pairs) ready given stored rows [0..rows_ready). */
static inline int cubic_out_rows_ready(const cubic_geometry *g, int rows_ready)
{
    if (rows_ready >= g->height) return 1080;
    if (rows_ready <= 0) return 0;
    int lo = 0, hi = 1080;
    while (lo < hi) {
        int mid = (lo + hi) >> 1;
        int need_y = (int)g->dy[mid].row1;
        int need_c = (int)g->dc[mid >> 1].row1;
        int need = (need_y > need_c ? need_y : need_c) + 1;
        if (need <= rows_ready) lo = mid + 1;
        else hi = mid;
    }
    return lo & ~1;
}

static inline uint8_t cubic_px(int p1, int p2, int n0, int n3)
{
    int v = p1 + p2 - n0 - n3;
    if (v < 0) v = 0;
    v = (v + 64) >> 7;
    return (uint8_t)(v > 255 ? 255 : v);
}

#ifdef N3_SCALE_NEON
static inline uint8x16_t cubic_h16_u(const uint8_t *p, const cubic_group *g)
{
    const uint8x16_t win = vld1q_u8(p + g->offset);
    uint8x16_t s0 = vqtbl1q_u8(win, vld1q_u8(g->index[0]));
    uint8x16_t s1 = vqtbl1q_u8(win, vld1q_u8(g->index[1]));
    uint8x16_t s2 = vqtbl1q_u8(win, vld1q_u8(g->index[2]));
    uint8x16_t s3 = vqtbl1q_u8(win, vld1q_u8(g->index[3]));
    uint8x16_t w0 = vld1q_u8(g->weight[0]), w1 = vld1q_u8(g->weight[1]);
    uint8x16_t w2 = vld1q_u8(g->weight[2]), w3 = vld1q_u8(g->weight[3]);
    uint16x8_t pl = vmlal_u8(vmull_u8(vget_low_u8(s1), vget_low_u8(w1)), vget_low_u8(s2), vget_low_u8(w2));
    uint16x8_t ph = vmlal_high_u8(vmull_high_u8(s1, w1), s2, w2);
    uint16x8_t nl = vmlal_u8(vmull_u8(vget_low_u8(s0), vget_low_u8(w0)), vget_low_u8(s3), vget_low_u8(w3));
    uint16x8_t nh = vmlal_high_u8(vmull_high_u8(s0, w0), s3, w3);
    return vcombine_u8(vqrshrn_n_u16(vqsubq_u16(pl, nl), 7), vqrshrn_n_u16(vqsubq_u16(ph, nh), 7));
}

static inline uint8x16_t cubic_h16_lin(const uint8_t *p, const cubic_lin_group *g)
{
    const uint8x16_t win = vld1q_u8(p + g->offset);
    uint8x16_t s0 = vqtbl1q_u8(win, vld1q_u8(g->index[0]));
    uint8x16_t s1 = vqtbl1q_u8(win, vld1q_u8(g->index[1]));
    uint8x16_t w0 = vld1q_u8(g->weight[0]), w1 = vld1q_u8(g->weight[1]);
    uint16x8_t lo = vmlal_u8(vmull_u8(vget_low_u8(s0), vget_low_u8(w0)), vget_low_u8(s1), vget_low_u8(w1));
    uint16x8_t hi = vmlal_high_u8(vmull_high_u8(s0, w0), s1, w1);
    return vcombine_u8(vqrshrn_n_u16(lo, 7), vqrshrn_n_u16(hi, 7));
}

/* Exact 3x Catmull-Rom (640 -> 1920) without vqtbl1q_u8. */
static inline void cubic_h3x_y(const uint8_t *src, uint8_t *dst)
{
    uint8_t pad[648] __attribute__((aligned(16)));
    pad[0] = pad[1] = src[0];
    memcpy(pad + 2, src, 640);
    pad[642] = pad[643] = pad[644] = src[639];
    const uint8x8_t k5 = vdup_n_u8(5), k9 = vdup_n_u8(9), k43 = vdup_n_u8(43), k99 = vdup_n_u8(99);
    const uint8x16_t q5 = vdupq_n_u8(5), q9 = vdupq_n_u8(9), q43 = vdupq_n_u8(43), q99 = vdupq_n_u8(99);
    for (int x = 0; x < 640; x += 16) {
        uint8x16_t a = vld1q_u8(pad + x);
        uint8x16_t b = vld1q_u8(pad + x + 1);
        uint8x16_t c = vld1q_u8(pad + x + 2);
        uint8x16_t d = vld1q_u8(pad + x + 3);
        uint8x16_t e = vld1q_u8(pad + x + 4);
        uint16x8_t p0l = vmlal_u8(vmull_u8(vget_low_u8(b), k43), vget_low_u8(c), k99);
        uint16x8_t p0h = vmlal_high_u8(vmull_high_u8(b, q43), c, q99);
        uint16x8_t n0l = vmlal_u8(vmull_u8(vget_low_u8(a), k5), vget_low_u8(d), k9);
        uint16x8_t n0h = vmlal_high_u8(vmull_high_u8(a, q5), d, q9);
        uint8x16_t o0 = vcombine_u8(vqrshrn_n_u16(vqsubq_u16(p0l, n0l), 7),
                                    vqrshrn_n_u16(vqsubq_u16(p0h, n0h), 7));
        uint16x8_t p2l = vmlal_u8(vmull_u8(vget_low_u8(c), k99), vget_low_u8(d), k43);
        uint16x8_t p2h = vmlal_high_u8(vmull_high_u8(c, q99), d, q43);
        uint16x8_t n2l = vmlal_u8(vmull_u8(vget_low_u8(b), k9), vget_low_u8(e), k5);
        uint16x8_t n2h = vmlal_high_u8(vmull_high_u8(b, q9), e, q5);
        uint8x16_t o2 = vcombine_u8(vqrshrn_n_u16(vqsubq_u16(p2l, n2l), 7),
                                    vqrshrn_n_u16(vqsubq_u16(p2h, n2h), 7));
        vst3q_u8(dst + 3 * x, ((uint8x16x3_t){{ o0, c, o2 }}));
    }
}

/* Fast 3x bilinear chroma (320 -> 960 CbCr interleaved). */
static inline void cubic_h3x_uv(const uint8_t *cb, const uint8_t *cr, uint8_t *ouv)
{
    uint8_t pcb[336] __attribute__((aligned(16))), pcr[336] __attribute__((aligned(16)));
    pcb[0] = cb[0]; memcpy(pcb + 1, cb, 320); pcb[321] = pcb[322] = cb[319];
    pcr[0] = cr[0]; memcpy(pcr + 1, cr, 320); pcr[321] = pcr[322] = cr[319];
    const uint8x8_t k85 = vdup_n_u8(85), k43 = vdup_n_u8(43);
    const uint8x16_t q85 = vdupq_n_u8(85), q43 = vdupq_n_u8(43);
    for (int x = 0; x < 320; x += 16) {
        uint8x16_t ab = vld1q_u8(pcb + x), bb = vld1q_u8(pcb + x + 1), cbv = vld1q_u8(pcb + x + 2);
        uint8x16_t ar = vld1q_u8(pcr + x), br = vld1q_u8(pcr + x + 1), crv = vld1q_u8(pcr + x + 2);
        uint8x16_t b0 = vcombine_u8(
            vqrshrn_n_u16(vmlal_u8(vmull_u8(vget_low_u8(bb), k85), vget_low_u8(ab), k43), 7),
            vqrshrn_n_u16(vmlal_high_u8(vmull_high_u8(bb, q85), ab, q43), 7));
        uint8x16_t b2 = vcombine_u8(
            vqrshrn_n_u16(vmlal_u8(vmull_u8(vget_low_u8(bb), k85), vget_low_u8(cbv), k43), 7),
            vqrshrn_n_u16(vmlal_high_u8(vmull_high_u8(bb, q85), cbv, q43), 7));
        uint8x16_t r0 = vcombine_u8(
            vqrshrn_n_u16(vmlal_u8(vmull_u8(vget_low_u8(br), k85), vget_low_u8(ar), k43), 7),
            vqrshrn_n_u16(vmlal_high_u8(vmull_high_u8(br, q85), ar, q43), 7));
        uint8x16_t r2 = vcombine_u8(
            vqrshrn_n_u16(vmlal_u8(vmull_u8(vget_low_u8(br), k85), vget_low_u8(crv), k43), 7),
            vqrshrn_n_u16(vmlal_high_u8(vmull_high_u8(br, q85), crv, q43), 7));
        vst3q_u16((uint16_t *)(ouv + 6 * x), ((uint16x8x3_t){{
            vreinterpretq_u16_u8(vzip1q_u8(b0, r0)),
            vreinterpretq_u16_u8(vzip1q_u8(bb, br)),
            vreinterpretq_u16_u8(vzip1q_u8(b2, r2)) }}));
        vst3q_u16((uint16_t *)(ouv + 6 * x + 48), ((uint16x8x3_t){{
            vreinterpretq_u16_u8(vzip2q_u8(b0, r0)),
            vreinterpretq_u16_u8(vzip2q_u8(bb, br)),
            vreinterpretq_u16_u8(vzip2q_u8(b2, r2)) }}));
    }
}

#else
static inline int cubic_row_has_osd_stroke(const uint8_t *row)
{
    for (int x = 0; x < 640; ++x) {
        if (row[x] < 188) continue;
        for (int k = -3; k <= 3; ++k) {
            int xx = x + k;
            if (xx >= 0 && xx < 640 && row[xx] <= 80) return 1;
        }
    }
    return 0;
}
#endif

static inline void cubic_h_ref(const cubic_group *table, const uint8_t *src, int out_w, uint8_t *dst)
{
    for (int x = 0; x < out_w; x += CUBIC_GROUP) {
        const cubic_group *g = &table[x / CUBIC_GROUP];
        const uint8_t *p = src + g->offset;
        for (int lane = 0; lane < CUBIC_GROUP; ++lane) {
            int p1 = p[g->index[1][lane]] * g->weight[1][lane];
            int p2 = p[g->index[2][lane]] * g->weight[2][lane];
            int n0 = p[g->index[0][lane]] * g->weight[0][lane];
            int n3 = p[g->index[3][lane]] * g->weight[3][lane];
            dst[x + lane] = cubic_px(p1, p2, n0, n3);
        }
    }
}

static inline void cubic_hc_ref(const cubic_lin_group *table, const uint8_t *src, int out_w, uint8_t *dst)
{
    for (int x = 0; x < out_w; x += CUBIC_GROUP) {
        const cubic_lin_group *g = &table[x / CUBIC_GROUP];
        const uint8_t *p = src + g->offset;
        for (int lane = 0; lane < CUBIC_GROUP; ++lane) {
            int v0 = p[g->index[0][lane]] * g->weight[0][lane];
            int v1 = p[g->index[1][lane]] * g->weight[1][lane];
            dst[x + lane] = (uint8_t)((v0 + v1 + 64) >> 7);
        }
    }
}

/* Preserve bright OSD font pixels (>= 188 with a <= 80 outline within 3 px) as sharp nearest-neighbor. */
static inline void cubic_osd_guard(const cubic_geometry *g, const uint8_t *src, uint8_t *out)
{
#ifdef N3_SCALE_NEON
    uint8_t pad[648] __attribute__((aligned(16)));
    uint8_t hit[648] __attribute__((aligned(16)));
    pad[0] = pad[1] = pad[2] = src[0];
    memcpy(pad + 3, src, 640);
    pad[643] = pad[644] = pad[645] = src[639];
    hit[0] = hit[1] = hit[642] = hit[643] = 0;
    const uint8x16_t hi_th = vdupq_n_u8(188), lo_th = vdupq_n_u8(80);
    uint8x16_t any = vdupq_n_u8(0);
    for (int x = 0; x < 640; x += 16) {
        uint8x16_t c = vld1q_u8(pad + x + 3);
        uint8x16_t m = vminq_u8(vld1q_u8(pad + x), vld1q_u8(pad + x + 1));
        m = vminq_u8(m, vminq_u8(vld1q_u8(pad + x + 2), c));
        m = vminq_u8(m, vminq_u8(vld1q_u8(pad + x + 4), vld1q_u8(pad + x + 5)));
        m = vminq_u8(m, vld1q_u8(pad + x + 6));
        uint8x16_t h = vandq_u8(vcgeq_u8(c, hi_th), vcleq_u8(m, lo_th));
        vst1q_u8(hit + 2 + x, h);
        any = vorrq_u8(any, h);
    }
    if (vmaxvq_u8(any) == 0) return;

    if (g->aspect) {
        for (int x = 0; x < 640; x += 16) {
            uint8x16_t d = vorrq_u8(vld1q_u8(hit + x), vld1q_u8(hit + x + 1));
            d = vorrq_u8(d, vorrq_u8(vld1q_u8(hit + x + 2), vld1q_u8(hit + x + 3)));
            d = vorrq_u8(d, vld1q_u8(hit + x + 4));
            if (vmaxvq_u8(d) == 0) continue;
            uint8x16_t s = vld1q_u8(src + x);
            uint8x16x3_t dst3 = vld3q_u8(out + 3 * x);
            dst3.val[0] = vbslq_u8(d, s, dst3.val[0]);
            dst3.val[1] = vbslq_u8(d, s, dst3.val[1]);
            dst3.val[2] = vbslq_u8(d, s, dst3.val[2]);
            vst3q_u8(out + 3 * x, dst3);
        }
    } else {
        uint8_t ext[640] __attribute__((aligned(16)));
        for (int x = 0; x < 640; x += 16) {
            uint8x16_t d = vorrq_u8(vld1q_u8(hit + x), vld1q_u8(hit + x + 1));
            d = vorrq_u8(d, vorrq_u8(vld1q_u8(hit + x + 2), vld1q_u8(hit + x + 3)));
            d = vorrq_u8(d, vld1q_u8(hit + x + 4));
            vst1q_u8(ext + x, d);
        }
        for (int x = 0; x < g->w; ++x) {
            uint16_t nr = g->y_near[x];
            if (ext[nr]) out[x] = src[nr];
        }
    }
#else
    if (!cubic_row_has_osd_stroke(src)) return;
    uint8_t osd[640];
    int any = 0;
    for (int x = 0; x < 640; ++x) {
        osd[x] = 0;
        if (src[x] < 188) continue;
        for (int k = -3; k <= 3; ++k) {
            int xx = x + k;
            if (xx >= 0 && xx < 640 && src[xx] <= 80) { osd[x] = 1; any = 1; break; }
        }
    }
    if (!any) return;
    for (int x = 0; x < 640; ++x) {
        if (osd[x] == 1) {
            for (int k = -2; k <= 2; ++k) {
                int xx = x + k;
                if (xx >= 0 && xx < 640 && !osd[xx]) osd[xx] = 2;
            }
        }
    }
    if (g->aspect) {
        for (int x = 0; x < 640; ++x) {
            if (osd[x]) out[3 * x] = out[3 * x + 1] = out[3 * x + 2] = src[x];
        }
    } else {
        for (int x = 0; x < g->w; ++x) {
            uint16_t nr = g->y_near[x];
            if (osd[nr]) out[x] = src[nr];
        }
    }
#endif
}

static inline int cubic_cache_y(const cubic_geometry *g, cubic_rows *cache, const uint8_t *src, int pitch, int y)
{
    const int slot = y & (CUBIC_Y_ROWS - 1);
    if (cache->tag_y[slot] == y) return slot;
    const uint8_t *row = src + (size_t)y * (size_t)pitch;
#ifdef N3_SCALE_NEON
    if (g->aspect) {
        cubic_h3x_y(row, cache->y[slot]);
    } else {
        for (int x = 0; x < g->w; x += CUBIC_GROUP)
            vst1q_u8(cache->y[slot] + x, cubic_h16_u(row, &g->y[x / CUBIC_GROUP]));
    }
#else
    cubic_h_ref(g->y, row, g->w, cache->y[slot]);
#endif
    cubic_osd_guard(g, row, cache->y[slot]);
    cache->tag_y[slot] = y;
    return slot;
}

static inline int cubic_cache_uv(const cubic_geometry *g, cubic_rows *cache, const uint8_t *src, int pitch, int y)
{
    const int slot = y & (CUBIC_C_ROWS - 1);
    if (cache->tag_c[slot] == y) return slot;
    const uint8_t *row = src + (size_t)y * (size_t)pitch;
#ifdef N3_SCALE_NEON
    if (g->aspect) {
        cubic_h3x_uv(row + 640, row + 960, cache->uv[slot]);
    } else {
        for (int x = 0; x < g->w / 2; x += CUBIC_GROUP) {
            const cubic_lin_group *h = &g->c[x / CUBIC_GROUP];
            uint8x16x2_t uv = {{ cubic_h16_lin(row + 640, h), cubic_h16_lin(row + 960, h) }};
            vst2q_u8(cache->uv[slot] + 2 * x, uv);
        }
    }
#else
    uint8_t cb[960], cr[960];
    cubic_hc_ref(g->c, row + 640, g->w / 2, cb);
    cubic_hc_ref(g->c, row + 960, g->w / 2, cr);
    for (int i = 0; i < g->w / 2; ++i) {
        cache->uv[slot][2 * i] = cb[i];
        cache->uv[slot][2 * i + 1] = cr[i];
    }
#endif
    cache->tag_c[slot] = y;
    return slot;
}

static inline void cubic_vpass_lin2(const uint8_t *r0, const uint8_t *r1, uint8_t w0i, uint8_t w1i, uint8_t *out, int n)
{
    int x = 0;
#ifdef N3_SCALE_NEON
    if (w0i == 128) {
        for (; x + 16 <= n; x += 16) vst1q_u8(out + x, vld1q_u8(r0 + x));
    } else {
        const uint8x8_t w0 = vdup_n_u8(w0i), w1 = vdup_n_u8(w1i);
        const uint8x16_t q0 = vdupq_n_u8(w0i), q1 = vdupq_n_u8(w1i);
        for (; x + 16 <= n; x += 16) {
            uint8x16_t a = vld1q_u8(r0 + x), b = vld1q_u8(r1 + x);
            uint16x8_t lo = vmlal_u8(vmull_u8(vget_low_u8(a), w0), vget_low_u8(b), w1);
            uint16x8_t hi = vmlal_high_u8(vmull_high_u8(a, q0), b, q1);
            vst1q_u8(out + x, vcombine_u8(vqrshrn_n_u16(lo, 7), vqrshrn_n_u16(hi, 7)));
        }
    }
#endif
    for (; x < n; ++x) out[x] = (uint8_t)((r0[x] * w0i + r1[x] * w1i + 64) >> 7);
}

typedef void (*cubic_overlay)(uint8_t *row, int y, int chroma, const void *context);

static void cubic_render_rows(const cubic_geometry *g, cubic_rows *cache, const uint8_t *src,
                              int pitch, uint8_t *dst, int stride, int start, int end,
                              cubic_overlay compose, const void *context)
{
    uint8_t row[1920] __attribute__((aligned(64)));
    const int buffered = (g->x != 0 || compose != NULL);
    for (int y = start; y < end; ++y) {
        const cubic_linear_v *vy = &g->dy[y];
        int s0 = cubic_cache_y(g, cache, src, pitch, vy->row0);
        int s1 = cubic_cache_y(g, cache, src, pitch, vy->row1);
        uint8_t *ydst = dst + (size_t)y * (size_t)stride;
        if (buffered) {
            if (g->x) {
                memset(row, 16, (size_t)g->x);
                memset(row + g->x + g->w, 16, (size_t)g->x);
            }
            cubic_vpass_lin2(cache->y[s0], cache->y[s1], vy->w0, vy->w1, row + g->x, g->w);
            if (compose) compose(row, y, 0, context);
            memcpy(ydst, row, sizeof row);
        } else {
            cubic_vpass_lin2(cache->y[s0], cache->y[s1], vy->w0, vy->w1, ydst, 1920);
        }
        if (!(y & 1)) {
            const cubic_linear_v *vc = &g->dc[y >> 1];
            int c0 = cubic_cache_uv(g, cache, src, pitch, vc->row0);
            int c1 = cubic_cache_uv(g, cache, src, pitch, vc->row1);
            uint8_t *cdst = dst + (size_t)(1080 + (y >> 1)) * (size_t)stride;
            if (buffered) {
                if (g->x) {
                    memset(row, 128, (size_t)g->x);
                    memset(row + g->x + g->w, 128, (size_t)g->x);
                }
                cubic_vpass_lin2(cache->uv[c0], cache->uv[c1], vc->w0, vc->w1, row + g->x, g->w);
                if (compose) compose(row, y, 1, context);
                memcpy(cdst, row, sizeof row);
            } else {
                cubic_vpass_lin2(cache->uv[c0], cache->uv[c1], vc->w0, vc->w1, cdst, 1920);
            }
        }
    }
}

#endif
