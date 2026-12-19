/* SPDX-License-Identifier: GPL-3.0-or-later */
/* cvbs_yuv_neon.h - NEON kernels of cvbs_yuv.c (HYBRID native rows), each bit-identical to its scalar _ref there.
 * Included by cvbs_yuv.c after <arm_neon.h> on AArch64, and by the host test after test_neon_shim.h (a plain C
 * model of the intrinsics used here), so the vector code also runs against the references on x86.
 * Needs W, C2, RB (cvbs_yuv.c) and the YUV row layout of cvbs.h. */
#ifndef CVBS_YUV_NEON_H
#define CVBS_YUV_NEON_H

#include <stdint.h>

/* ELA pixel x of the missing row between A and B, scalar (the 2 pixels at each edge search fewer directions) */
static inline uint8_t ela_px_c(const uint8_t *A, const uint8_t *B, int x)
{
    int bd = 0, be = 1 << 30;
    for (int k = -2; k <= 2; k++) {
        int xa = x + k, xb = x - k;
        if (xa < 0 || xb < 0 || xa >= W || xb >= W) continue;
        int e = __builtin_abs(A[xa] - B[xb]) + (k < 0 ? -k : k) * 2;
        if (e < be) { be = e; bd = k; }
    }
    return (uint8_t)((A[x + bd] + B[x - bd] + 1) >> 1);
}

/* ELA, 16 px per pass. Per direction k = -2 .. 2 (in the reference's order): cost |A[x+k] - B[x-k]| + 2|k| in 16 bits
 * (the sum reaches 259), taken where strictly below the best so far, so ties keep the earlier k as the reference. */
static void ela_row_neon(const uint8_t *A, const uint8_t *B, uint8_t *o)
{
    o[0] = ela_px_c(A, B, 0);
    o[1] = ela_px_c(A, B, 1);
    o[W - 2] = ela_px_c(A, B, W - 2);
    o[W - 1] = ela_px_c(A, B, W - 1);
    for (int x = 2;; x += 16) {
        if (x > W - 18) x = W - 18;                       /* last pass overlaps the one before (same values) */
        uint8x16_t a = vld1q_u8(A + x - 2), b = vld1q_u8(B + x + 2);
        const uint16x8_t c4 = vdupq_n_u16(4);
        uint16x8_t el = vaddq_u16(vabdl_u8(vget_low_u8(a), vget_low_u8(b)), c4);
        uint16x8_t eh = vaddq_u16(vabdl_high_u8(a, b), c4);
        uint8x16_t best = vrhaddq_u8(a, b);
        for (int k = -1; k <= 2; k++) {
            const uint16x8_t ck = vdupq_n_u16((uint16_t)(2 * (k < 0 ? -k : k)));
            a = vld1q_u8(A + x + k);
            b = vld1q_u8(B + x - k);
            uint16x8_t nl = vaddq_u16(vabdl_u8(vget_low_u8(a), vget_low_u8(b)), ck);
            uint16x8_t nh = vaddq_u16(vabdl_high_u8(a, b), ck);
            uint8x16_t m = vcombine_u8(vmovn_u16(vcltq_u16(nl, el)), vmovn_u16(vcltq_u16(nh, eh)));
            el = vminq_u16(el, nl);
            eh = vminq_u16(eh, nh);
            best = vbslq_u8(m, vrhaddq_u8(a, b), best);
        }
        vst1q_u8(o + x, best);
        if (x == W - 18) break;
    }
    for (int c = W; c < RB; c += 16) vst1q_u8(o + c, vrhaddq_u8(vld1q_u8(A + c), vld1q_u8(B + c)));
}

/* o = p + ((o - p) * j) >> 3, 8 px: the reference's ((o - p) * wv) >> 8 with wv = 32 j, exactly (floor on both) */
static inline void blend_j8(uint8_t *o, const uint8_t *p, int16x8_t j)
{
    uint8x8_t o8 = vld1_u8(o), p8 = vld1_u8(p);
    int16x8_t dd = vreinterpretq_s16_u16(vsubl_u8(o8, p8));
    int16x8_t r = vaddq_s16(vreinterpretq_s16_u16(vmovl_u8(p8)), vshrq_n_s16(vmulq_s16(dd, j), 3));
    vst1_u8(o, vqmovun_s16(r));
}

/* ADAPTIVE. Motion S = |5-px sum of A - A2| + |5-px sum of B - B2| (<= 2550), m = S / 5 by a doubling multiply-high
 * (S * 13108 >> 16 = floor(S / 5) for S < 4096), weight wv = clamp((m - 6) * 32, 0, 256) = 32 j, j = clamp(m - 6, 0, 8). */
static inline void adaptive_row_neon_t(const uint8_t *A, const uint8_t *B, const uint8_t *A2, const uint8_t *B2,
                                       const uint8_t *pr, uint8_t *o, int thr)
{
    ela_row_neon(A, B, o);
    int16_t dA[W + 16], dB[W + 16], jv[W];                /* dA[x + 2] = A[x] - A2[x], edges repeated */
    for (int x = 0; x < W; x += 16) {
        uint8x16_t a = vld1q_u8(A + x), a2 = vld1q_u8(A2 + x), b = vld1q_u8(B + x), b2 = vld1q_u8(B2 + x);
        vst1q_s16(dA + x + 2, vreinterpretq_s16_u16(vsubl_u8(vget_low_u8(a), vget_low_u8(a2))));
        vst1q_s16(dA + x + 10, vreinterpretq_s16_u16(vsubl_high_u8(a, a2)));
        vst1q_s16(dB + x + 2, vreinterpretq_s16_u16(vsubl_u8(vget_low_u8(b), vget_low_u8(b2))));
        vst1q_s16(dB + x + 10, vreinterpretq_s16_u16(vsubl_high_u8(b, b2)));
    }
    dA[0] = dA[1] = dA[2]; dB[0] = dB[1] = dB[2];
    dA[W + 2] = dA[W + 3] = dA[W + 1]; dB[W + 2] = dB[W + 3] = dB[W + 1];
    const int16x8_t z = vdupq_n_s16(0), c6 = vdupq_n_s16((int16_t)thr), c8 = vdupq_n_s16(8);   /* thr = 6 by default */
    for (int x = 0; x < W; x += 8) {
        int16x8_t sa = vaddq_s16(vaddq_s16(vld1q_s16(dA + x), vld1q_s16(dA + x + 1)),
                                 vaddq_s16(vaddq_s16(vld1q_s16(dA + x + 2), vld1q_s16(dA + x + 3)), vld1q_s16(dA + x + 4)));
        int16x8_t sb = vaddq_s16(vaddq_s16(vld1q_s16(dB + x), vld1q_s16(dB + x + 1)),
                                 vaddq_s16(vaddq_s16(vld1q_s16(dB + x + 2), vld1q_s16(dB + x + 3)), vld1q_s16(dB + x + 4)));
        int16x8_t m = vqdmulhq_n_s16(vaddq_s16(vabsq_s16(sa), vabsq_s16(sb)), 6554);
        int16x8_t j = vminq_s16(vmaxq_s16(vsubq_s16(m, c6), z), c8);
        vst1q_s16(jv + x, j);
        blend_j8(o + x, pr + x, j);
    }
    for (int i = 0; i < C2; i += 8) {                     /* chroma: the stronger motion of the pixel pair */
        int16x8x2_t jj = vld2q_s16(jv + 2 * i);
        int16x8_t j = vmaxq_s16(jj.val[0], jj.val[1]);
        blend_j8(o + W + i, pr + W + i, j);
        blend_j8(o + W + C2 + i, pr + W + C2 + i, j);
    }
}

static void adaptive_row_neon(const uint8_t *A, const uint8_t *B, const uint8_t *A2, const uint8_t *B2,
                              const uint8_t *pr, uint8_t *o)
{
    adaptive_row_neon_t(A, B, A2, B2, pr, o, 6);
}

/* y = lut[y], 16 px per pass: four 64-entry table lookups (an index past its table leaves the lane unchanged) */
static void gamma_row_neon(const uint8_t *lut, uint8_t *y, int n)
{
    const uint8x16x4_t t0 = {{ vld1q_u8(lut), vld1q_u8(lut + 16), vld1q_u8(lut + 32), vld1q_u8(lut + 48) }};
    const uint8x16x4_t t1 = {{ vld1q_u8(lut + 64), vld1q_u8(lut + 80), vld1q_u8(lut + 96), vld1q_u8(lut + 112) }};
    const uint8x16x4_t t2 = {{ vld1q_u8(lut + 128), vld1q_u8(lut + 144), vld1q_u8(lut + 160), vld1q_u8(lut + 176) }};
    const uint8x16x4_t t3 = {{ vld1q_u8(lut + 192), vld1q_u8(lut + 208), vld1q_u8(lut + 224), vld1q_u8(lut + 240) }};
    const uint8x16_t c64 = vdupq_n_u8(64);
    for (int i = 0; i < n; i += 16) {
        uint8x16_t v = vld1q_u8(y + i);
        uint8x16_t r = vqtbl4q_u8(t0, v);
        v = vsubq_u8(v, c64);
        r = vqtbx4q_u8(r, t1, v);
        v = vsubq_u8(v, c64);
        r = vqtbx4q_u8(r, t2, v);
        v = vsubq_u8(v, c64);
        r = vqtbx4q_u8(r, t3, v);
        vst1q_u8(y + i, r);
    }
}

#endif
