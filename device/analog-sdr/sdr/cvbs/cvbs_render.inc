/* SPDX-License-Identifier: GPL-3.0-or-later */
/* cvbs_render.inc - the row renderer, written once over the compute type CF and included twice by cvbs_line.c:
 * CF = float (any CPU), and CF = _Float16 on AArch64 CPUs with half-precision arithmetic (the G3's Cortex-A55),
 * where every vector op does 8 pixels instead of 4 (the renderer is compute-bound there). Lines stay float in
 * memory; each chunk converts once on the way in. Half precision is plenty for 8-bit video: inputs are int8
 * codes, the largest intermediate is ~4x that, and the rounding error stays below 0.1 code (~0.3 output levels).
 *
 * Needs: CF, RNAME (function name), RATTR (function attributes), RSUF (suffix for the helpers).
 * RYUV defined: HYBRID output, one YUV row (cvbs.h) at dst, no luma TNR (the grain filter runs on the bytes after). */
#define RCAT2(a, b) a##b
#define RCAT(a, b) RCAT2(a, b)
#define soften_ RCAT(soften, RSUF)
#define sharpen_ RCAT(sharpen, RSUF)
#define comb_ RCAT(comb, RSUF)
#define split_ RCAT(split, RSUF)
#define CABS(x) ((x) < (CF)0 ? -(x) : (x))
#define CCLAMP(x, lo, hi) ((x) < (lo) ? (lo) : ((x) > (hi) ? (hi) : (x)))

/* Eight pixels at a time, in GCC / clang vectors: the PC runs and tests the same code as the goggles. Whole vectors only,
 * and neighbours by shifting registers: a scalar tail or an unaligned load costs the in-order A55 more than the sum. */
#define V8 RCAT(v8, RSUF)
#define v8load_ RCAT(v8load, RSUF)
#define v8loadf_ RCAT(v8loadf, RSUF)
#define v8load8_ RCAT(v8load8, RSUF)
#define v8store_ RCAT(v8store, RSUF)
#define v8abs_ RCAT(v8abs, RSUF)
#define v8min_ RCAT(v8min, RSUF)
#define v8max_ RCAT(v8max, RSUF)
#define chroma_ RCAT(chroma, RSUF)
#define flags_ RCAT(flags, RSUF)
#define glitch_ RCAT(glitch, RSUF)
#define NB (CH / 8 + 2)                                     /* blocks of 8 in [-8, CH+8) */
#ifndef VEXT
#define VEXT(a, b, k) __builtin_shufflevector(a, b, k, k + 1, k + 2, k + 3, k + 4, k + 5, k + 6, k + 7)   /* a[k ..], b[.. k) */
typedef float v8src __attribute__((vector_size(32)));
typedef int8_t v8i8 __attribute__((vector_size(8)));
#endif
typedef CF V8 __attribute__((vector_size(8 * sizeof(CF))));
RATTR static inline V8 v8load_(const CF *p) { V8 r; __builtin_memcpy(&r, p, sizeof r); return r; }
RATTR static inline V8 v8loadf_(const float *p) { v8src r; __builtin_memcpy(&r, p, sizeof r); return __builtin_convertvector(r, V8); }
RATTR static inline V8 v8load8_(const int8_t *p) { v8i8 r; __builtin_memcpy(&r, p, sizeof r); return __builtin_convertvector(r, V8); }
RATTR static inline void v8store_(CF *p, V8 a) { __builtin_memcpy(p, &a, sizeof a); }
#define v8sel_(m, a, b) ((V8)(((m) & (__typeof__(m))(a)) | (~(m) & (__typeof__(m))(b))))
#if defined(__clang__)
RATTR static inline V8 v8abs_(V8 a) { return __builtin_elementwise_abs(a); }
RATTR static inline V8 v8min_(V8 a, V8 b) { return __builtin_elementwise_min(a, b); }
RATTR static inline V8 v8max_(V8 a, V8 b) { return __builtin_elementwise_max(a, b); }
#else
RATTR static inline V8 v8abs_(V8 a) { return v8sel_(a < 0, -a, a); }
RATTR static inline V8 v8min_(V8 a, V8 b) { return v8sel_(a < b, a, b); }
RATTR static inline V8 v8max_(V8 a, V8 b) { return v8sel_(a > b, a, b); }
#endif

/* Luma softening: FM noise rises with frequency (triangular), so the top of the luma band is mostly noise on
 * real links; [1 4 1] / 6 (-3 dB at 3.9 MHz) matches the edge sharpness of the original decoder. y[-3 .. CH+2]. */
RATTR static inline void soften_(const CF *y, CF *Y)
{
    const CF n = (CF)(1.0f / (LUMA_C + 2.0f)), c = (CF)LUMA_C;
    for (int i = -2; i < CH + 2; i++) Y[i] = n * (y[i - 1] + c * y[i] + y[i + 1]);
}

/* cfg.sharpness, in place of soften_: cored horizontal peaking Y = y + k core(y - [1 2 1] / 4 y), core(h) =
 * sign(h) min(|h| - thr, pmax) where |h| > thr, else 0. FM grain (|h| <= thr) passes untouched (not even softened),
 * real edges get an overshoot of at most k pmax. Same range as soften_. */
RATTR static inline void sharpen_(const CF *y, CF *Y, CF thr, CF k, CF pmax)
{
    const CF c0 = (CF)0, ch = (CF)0.5f, cq = (CF)0.25f;
    for (int i = -2; i < CH + 2; i++) {
        CF h = ch * y[i] - cq * (y[i - 1] + y[i + 1]);
        CF ah = CABS(h) - thr;
        if (ah <= c0) { Y[i] = y[i]; continue; }
        ah = ah > pmax ? pmax : ah;
        Y[i] = y[i] + k * (h < c0 ? -ah : ah);
    }
}

/* Comb match for one chunk: 3-line where both neighbours match, else the matching 2-line, else 1-D (band-pass
 * alone). Match: the line difference with the subcarrier notched out, over 3 px. Missing neighbour: bu / bd huge.
 * Out: c (the comb's chroma estimate) and kw (0 lines match .. 1 1-D) at [-5, CH+5); s[-8 .. CH+8). */
RATTR static inline void comb_(const CF *s, const float *uu0, const float *ww0, CF bu, CF bd, int both_lines, CF T,
                               CF iT2, CF m0, CF m1, CF m2, CF m3, CF *c, CF *kw)
{
    const CF c0 = (CF)0, c1 = (CF)1, chalf = (CF)0.5f, cq = (CF)0.25f;
    CF dub[CH + 16], dwb[CH + 16], *du = dub + 8, *dw = dwb + 8;
    for (int i = -8; i < CH + 8; i++) { du[i] = s[i] - (CF)uu0[i]; dw[i] = s[i] - (CF)ww0[i]; }
    for (int i = -5; i < CH + 5; i++) {
        CF du_ = du[i], dw_ = dw[i];
        CF fu = m0 * du[i] + m1 * (du[i - 1] + du[i + 1]) + m2 * (du[i - 2] + du[i + 2]) + m3 * (du[i - 3] + du[i + 3]);
        CF fd = m0 * dw[i] + m1 * (dw[i - 1] + dw[i + 1]) + m2 * (dw[i - 2] + dw[i + 2]) + m3 * (dw[i - 3] + dw[i + 3]);
        CF eu = CABS(fu) + bu, ed = CABS(fd) + bd;
        CF c3 = cq * (du_ + dw_), cu = chalf * du_, cd = chalf * dw_;
        int both = (eu < T) & (ed < T) & both_lines;
        CF c2 = eu <= ed ? cu : cd, e2 = eu <= ed ? eu : ed;
        CF cm = both ? c3 : c2, e = both ? (eu > ed ? eu : ed) : e2;
        CF al = (e - T) * iT2;
        al = CCLAMP(al, c0, c1);
        c[i] = cm + al * (s[i] - cm);
        kw[i] = al;
    }
}

/* Colour: luma yr and chroma band v (chroma on its subcarrier) of one chunk, and kw as comb_: valid at
 * [-4, CH+4), written at [-8, CH+8).
 * Two estimates of the chroma band:
 *  - Line comb, from the lines above and below. The match test of comb_ is blind to differences inside the chroma band:
 *    fine slanted detail passed it and turned into rainbows, and the luma lost it (dots). So v is only what both lines
 *    agree on (beyond the noise tn): real colour is in both differences alike, slanted detail is not.
 *  - Frame comb, from the same line one frame ago (p1): exact for a still picture. It replaces the line comb where that
 *    one is in doubt (the lines differ) and nothing moved: no change against p1 outside the chroma band, none at all
 *    against two frames ago (p2, same chroma phase), and no more chroma than one of the lines shows (without this, fine
 *    detail that moves half its period per frame passes as chroma). Else the pixel comes from its own field alone.
 *    It costs as much as the rest of the split, so a chunk with less than FC_MIN pixels' worth of doubt goes without.
 * p1 / p2 = 0: not available. lone: no line above or below either, band-pass alone. */
RATTR static inline void split_(const CF *s, const float *uu0, const float *ww0, CF bu, CF bd, int lone, CF T, CF iT2,
                                CF tn, const int8_t *p1, const int8_t *p2, CF o1, CF o2, CF iL, CF iH, CF iC,
                                CF b0, CF b1, CF b2, CF *restrict yr, CF *restrict v, CF *restrict kw)
{
    const V8 z = { 0 }, one = z + (CF)1;
    const CF c2f = (CF)2, chalf = (CF)0.5f, cq = (CF)0.25f, c13 = (CF)(1.0f / 3.0f), iT = c2f * iT2;
    /* Block j holds pixels 8 j - 8 ..; two more of zeros let the loops below run out. Each loop reads block j, filters
     * block j - 1 and finishes block j - 2, so every value is loaded once and shifted in registers. */
    V8 du[NB + 2], dw[NB + 2], pu[NB + 2], pw[NB + 2], c[NB + 2], g[NB + 2];
    for (int j = 0; j < NB; j++) {
        const V8 q = v8load_(s - 8 + 8 * j);
        du[j] = lone ? c2f * q : q - v8loadf_(uu0 - 8 + 8 * j);
        dw[j] = lone ? c2f * q : q - v8loadf_(ww0 - 8 + 8 * j);
    }
    du[NB] = du[NB + 1] = dw[NB] = dw[NB + 1] = z;
    /* line differences u, w; n: without their chroma band; h: how far apart the two lines are in the chroma band */
    V8 u0 = z, u1 = z, w0 = z, w1 = z, nu0 = z, nu1 = z, nw0 = z, nw1 = z, h0 = z, h1 = z, sum = z;
    for (int j = 0; j < NB + 2; j++) {
        const V8 u2 = du[j], w2 = dw[j];
        const V8 pu1 = b0 * u1 + b1 * (VEXT(u0, u1, 7) + VEXT(u1, u2, 1)) + b2 * (VEXT(u0, u1, 6) + VEXT(u1, u2, 2));
        const V8 pw1 = b0 * w1 + b1 * (VEXT(w0, w1, 7) + VEXT(w1, w2, 1)) + b2 * (VEXT(w0, w1, 6) + VEXT(w1, w2, 2));
        const V8 nu2 = u1 - pu1, nw2 = w1 - pw1, h2 = v8abs_(chalf * (pu1 - pw1));
        if (j) { pu[j - 1] = pu1; pw[j - 1] = pw1; }
        if (j > 1) {
            const int o = 8 * (j - 2) - 8;
            const V8 eu = v8abs_(c13 * (VEXT(nu0, nu1, 7) + nu1 + VEXT(nu1, nu2, 1))) + bu;                /* as comb_ */
            const V8 ed = v8abs_(c13 * (VEXT(nw0, nw1, 7) + nw1 + VEXT(nw1, nw2, 1))) + bd;
            const V8 c3 = cq * (u0 + w0), c2 = v8sel_(eu <= ed, chalf * u0, chalf * w0), e2 = v8min_(eu, ed), e3 = v8max_(eu, ed);
            const V8 cm = v8sel_(e3 < T, c3, c2), e = v8sel_(e3 < T, e3, e2), al = v8min_(v8max_((e - T) * iT2, z), one);
            c[j - 2] = cm + al * (v8load_(s + o) - cm);
            v8store_(kw + o, al);
            const V8 m = cq * (pu[j - 2] + pw[j - 2]), hd = v8max_(v8abs_(cq * (pu[j - 2] - pw[j - 2])) - tn, z);
            const V8 am = v8max_(v8abs_(m) - hd, z);          /* the smaller of the two where they have one sign, else 0 */
            v8store_(v + o, v8sel_(m < z, -am, am));
            g[j - 2] = v8min_(v8max_(iT * (e3 + c13 * (VEXT(h0, h1, 7) + h1 + VEXT(h1, h2, 1))) - chalf, z), one);
            if (j > 2 && j < NB + 1) sum += g[j - 2];       /* g: doubt about the line comb, 0 .. 1 */
        }
        u0 = u1; u1 = u2; w0 = w1; w1 = w2;
        nu0 = nu1; nu1 = nu2; nw0 = nw1; nw1 = nw2; h0 = h1; h1 = h2;
    }
    CF doubt = (CF)0;
    for (int i = 0; i < 8; i++) doubt += sum[i];
    if (p2 && doubt >= (CF)FC_MIN) {
        V8 d0 = z, d1 = z, a0 = z, a1 = z, n0 = z, n1 = z, x0 = z, x1 = z, q0 = z;
        for (int j = 0; j < NB + 2; j++) {
            V8 d2 = z, a2 = z;
            if (j < NB) {
                const V8 q = v8load_(s - 8 + 8 * j);
                d2 = q - v8load8_(p1 - 8 + 8 * j) - o1;
                a2 = v8abs_(q - v8load8_(p2 - 8 + 8 * j) - o2);
            }
            V8 q1 = z, n2 = z, x2 = z;
            if (j && j <= NB) {
                q1 = b0 * d1 + b1 * (VEXT(d0, d1, 7) + VEXT(d1, d2, 1)) + b2 * (VEXT(d0, d1, 6) + VEXT(d1, d2, 2));
                const V8 hi = q1 - v8max_(v8max_(pu[j - 1], pw[j - 1]), z), lo = v8min_(v8min_(pu[j - 1], pw[j - 1]), z) - q1;
                n2 = d1 - q1;
                x2 = iH * a1 + iC * v8max_(v8max_(hi, lo), z); /* q1 beyond what the lines show, either sign */
            }
            if (j > 1) {
                const int o = 8 * (j - 2) - 8;
                const V8 e1 = v8abs_(iL * c13 * (VEXT(n0, n1, 7) + n1 + VEXT(n1, n2, 1)));
                const V8 e2 = c13 * (VEXT(x0, x1, 7) + x1 + VEXT(x1, x2, 1));
                const V8 w = v8min_(v8max_(c2f - v8max_(e1, e2), z), one) * g[j - 2];
                const V8 vo = v8load_(v + o), ko = v8load_(kw + o);
                v8store_(v + o, vo + w * (chalf * q0 - vo));
                c[j - 2] += w * (chalf * d0 - c[j - 2]);
                v8store_(kw + o, ko - w * ko);
            }
            d0 = d1; d1 = d2; a0 = a1; a1 = a2; n0 = n1; n1 = n2; x0 = x1; x1 = x2; q0 = q1;
        }
        (void)a0;
    }
    /* Luma = the rest. Where the lines match (kw -> 0) the whole comb output, which also averages the luma over the
     * matching lines ([1 2 1] / 4 vertically, or 2 lines): FM noise down by ~1.6x, vertical detail kept (the lines are
     * equal there by the match test). */
    for (int j = 0; j < NB; j++) {
        const int o = 8 * j - 8;
        const V8 vo = v8load_(v + o);
        v8store_(yr + o, v8load_(s + o) - vo - (one - v8load_(kw + o)) * (c[j] - vo));
    }
}

/* Chroma low-pass [1 2 3 4 3 2 1] / 16 (kills the 2 fsc image, which the pixel rate folds to 3.5..5 MHz), attenuated
 * where it is mostly cross-colour (luma leaking into the chroma band): at sharp horizontal luma steps (OSD glyph sides,
 * fine detail) and where the comb fell back. Real colour loses ~1 px at such edges, below the chroma bandwidth. */
RATTR static inline void chroma_(const CF *wr, const CF *wi, const CF *kw, const CF *Y, CF inv_raw, CF *U, CF *V)
{
    const V8 z = { 0 }, one = z + (CF)1;
    const CF c2f = (CF)2, c3f = (CF)3, c4f = (CF)4, c04 = (CF)0.4f, c015 = (CF)0.15f, c16 = (CF)(1.0f / 16.0f);
    V8 r0 = v8load_(wr - 8), r1 = v8load_(wr), m0 = v8load_(wi - 8), m1 = v8load_(wi), k0 = v8load_(kw - 8), k1 = v8load_(kw);
    V8 y0 = v8load_(Y - 8), y1 = v8load_(Y);
    UNROLL2
    for (int i = 0; i < CH; i += 8) {
        const V8 r2 = v8load_(wr + i + 8), m2 = v8load_(wi + i + 8), k2 = v8load_(kw + i + 8), y2 = v8load_(Y + i + 8);
        const V8 km = v8max_(v8max_(v8max_(VEXT(k0, k1, 6), VEXT(k0, k1, 7)), k1), v8max_(VEXT(k1, k2, 1), VEXT(k1, k2, 2)));
        const V8 e = v8abs_(VEXT(y1, y2, 2) - VEXT(y0, y1, 6)) * inv_raw;     /* luma step over 4 px */
        const V8 at = (one - c04 * km) * v8min_(v8max_(one - (e - c015) * c3f, z), one) * c16;
        v8store_(U + i, at * (VEXT(r0, r1, 5) + VEXT(r1, r2, 3) + c2f * (VEXT(r0, r1, 6) + VEXT(r1, r2, 2)) +
                             c3f * (VEXT(r0, r1, 7) + VEXT(r1, r2, 1)) + c4f * r1));
        v8store_(V + i, at * (VEXT(m0, m1, 5) + VEXT(m1, m2, 3) + c2f * (VEXT(m0, m1, 6) + VEXT(m1, m2, 2)) +
                             c3f * (VEXT(m0, m1, 7) + VEXT(m1, m2, 1)) + c4f * m1));
        r0 = r1; r1 = r2; m0 = m1; m1 = m2; k0 = k1; k1 = k2; y0 = y1; y1 = y2;
    }
}

#ifndef RYUV
/* block x1 between x0 and x2 without the chroma band */
#define NOTCH(x0, x1, x2) \
    ((x1) - (b0 * (x1) + b1 * (VEXT(x0, x1, 7) + VEXT(x1, x2, 1)) + b2 * (VEXT(x0, x1, 6) + VEXT(x1, x2, 2))))

/* Streak filter (cvbs_despike_line): a flag per picture pixel in fl[] (1 light, -1 dark, 0), against u and w and, unless
 * they are 0, p1 and n1. Returns 1 if there are any. */
RATTR static int flags_(const float *s, const float *u, const float *w, const float *p1, const float *n1, const float *bp,
                        float tmin, float tag, int8_t *fl)
{
    const V8 z = { 0 };
    const CF b0 = (CF)bp[0], b1 = (CF)bp[1], b2 = (CF)bp[2], T = (CF)tmin, A = (CF)tag;
    V8 u0 = z, u1 = z, w0 = z, w1 = z, p0 = z, p2 = z, n0 = z, n2 = z;
    uint64_t any = 0;
    UNROLL2
    for (int j = PXO - 8; j <= PXO + CVBS_W; j += 8) {      /* block j is read, block j - 8 is done */
        const V8 q = v8loadf_(s + j), un = q - v8loadf_(u + j), wn = q - v8loadf_(w + j);
        const V8 pn = p1 ? q - v8loadf_(p1 + j) : z, nn = p1 ? q - v8loadf_(n1 + j) : z;
        if (j > PXO) {
            const V8 fu = NOTCH(u0, u1, un), fd = NOTCH(w0, w1, wn);
            const V8 lo = v8min_(fu, fd), hi = v8max_(fu, fd);
            __typeof__(lo > T) up = lo > T, dn = hi < -T;
            if (p1) {
                const V8 gu = NOTCH(p0, p2, pn), gd = NOTCH(n0, n2, nn);
                up &= v8min_(gu, gd) > T;
                dn &= v8max_(gu, gd) < -T;
            }
            const v8i8 f = __builtin_convertvector((dn - up) & (v8abs_(fu - fd) < A), v8i8);     /* a true lane is -1 */
            uint64_t m;
            __builtin_memcpy(&m, &f, sizeof m);
            __builtin_memcpy(fl + j - 8, &f, sizeof f);
            any |= m;
        }
        u0 = u1; u1 = un; w0 = w1; w1 = wn; p0 = p2; p2 = pn; n0 = n2; n2 = nn;
    }
    return any != 0;
}

/* OSD glitch (cvbs_despike_line): does line s show text that neither it had one (h1) and two (h2) frames ago, nor
 * the lines above and below explain, which look as they did a frame ago (hu, hw)? h*: pixels from -FC_M on, o*: what to
 * add to them. Bits of gm[x]: 2 lighter, 4 darker than ever by more than T, between two still lines or with a streak flag
 * (fl), which stands in for them over a moving picture; 1 changed by more than T / 3 beside a still line. Returns 0 if
 * hardly anything changed. */
RATTR static int glitch_(const float *s, const float *u, const float *w, const int8_t *h1, const int8_t *h2, const int8_t *hu,
                         const int8_t *hw, float o1, float o2, float on, const float *bp, float Tf, const int8_t *fl, int8_t *gm)
{
    const V8 z = { 0 };
    const CF b0 = (CF)bp[0], b1 = (CF)bp[1], b2 = (CF)bp[2], T = (CF)Tf, T3 = (CF)(Tf / 3.0f), oa = (CF)o1, ob = (CF)o2, oc = (CF)on;
    __typeof__(z > z) n = z > z;
    for (int x = 0; x < CVBS_W; x += 8) n -= v8abs_(v8loadf_(s + PXO + x) - v8load8_(h2 + FC_M + x) - ob) > T;
    int c = 0;
    for (int i = 0; i < 8; i++) c += (int)n[i];
    if (c < 2 * GLITCH_MIN) return 0;                       /* most candidates are still detail: out here */
    V8 s0 = z, s1 = z, u0 = z, u1 = z, w0 = z, w1 = z;
    for (int x = -8; x <= CVBS_W; x += 8) {                 /* block x is read, block x - 8 is done */
        const V8 s2 = v8loadf_(s + PXO + x) - v8load8_(h1 + FC_M + x) - oa;
        const V8 u2 = v8loadf_(u + PXO + x) - v8load8_(hu + FC_M + x) - oc, w2 = v8loadf_(w + PXO + x) - v8load8_(hw + FC_M + x) - oc;
        if (x > 0) {
            v8i8 f;
            __builtin_memcpy(&f, fl + PXO + x - 8, sizeof f);
            const V8 d = v8loadf_(s + PXO + x - 8) - v8load8_(h2 + FC_M + x - 8) - ob;
            const __typeof__(z > z) su = v8abs_(NOTCH(u0, u1, u2)) < T, sw = v8abs_(NOTCH(w0, w1, w2)) < T;
            const __typeof__(z > z) flag = __builtin_convertvector(f, V8) != z;
            const __typeof__(z > z) chg = (v8abs_(NOTCH(s0, s1, s2)) > T) & (v8abs_(d) > T) & ((su & sw) | flag);
            const v8i8 m = __builtin_convertvector((chg & (d > z) & 2) | (chg & (d < z) & 4) | ((v8abs_(d) > T3) & (su | sw) & 1), v8i8);
            __builtin_memcpy(gm + x - 8, &m, sizeof m);
        }
        s0 = s1; s1 = s2; u0 = u1; u1 = u2; w0 = w1; w1 = w2;
    }
    return 1;
}
#endif

#ifdef RYUV
RATTR static void RNAME(const cvbs_t *d, int64_t lam, const cvbs_rowc_t *rc, cvbs_scr_t *sc, uint8_t *dst)
{
    uint8_t *const yh = 0;
    const int tnr = 0;
#else
RATTR static void RNAME(const cvbs_t *d, int64_t lam, const cvbs_rowc_t *rc, cvbs_scr_t *sc, uint32_t *dst, uint8_t *yh, int tnr)
{
#endif
    const cvbs_std_t *S = d->std;
    const cvbs_aline_t *a = slot(d, lam), *up = slot(d, lam - S->comb_d), *dn = slot(d, lam + S->comb_d);
    if (!a) return;
    const float spanf = (float)S->span_ratio * d->depth_f;
    const float inv0_f = 1.0f / spanf;
    const CF inv_raw = (CF)inv0_f, bl_raw = (CF)rc->blank;
    float invf = inv0_f * (d->cfg.auto_level ? d->ae_gain : 1.0f);
    float blf = rc->blank + (d->cfg.auto_level ? d->ae_black * spanf : 0.0f);
    if (d->cfg.contrast || d->cfg.brightness) {   /* yv' = g (yv - 1/2) + 1/2 + beta, folded into inv and bl */
        const float g = 1.0f + 0.01f * (float)d->cfg.contrast, beta = (float)d->cfg.brightness * (1.0f / 219.0f);
        blf += (0.5f * (g - 1.0f) - beta) / (g * invf);
        invf *= g;
    }
    const CF inv = (CF)invf, bl = (CF)blf;
    const int color = rc->color, mcomb = !color && d->cfg.mono_comb;
    const int sharp = d->cfg.sharpness;           /* 0: [1 4 1] / 6 soften; 1..3: cored peaking (thresholds in codes / 219) */
    const CF s_thr = (CF)(SHARP_CORE * (1.0f / 219.0f) * spanf), s_pk = (CF)(SHARP_PEAK * (1.0f / 219.0f) * spanf);
    const CF s_k = (CF)(0.25f * (float)sharp);
#define LUMA_(src) do { if (sharp) sharpen_(src, Y, s_thr, s_k, s_pk); else soften_(src, Y); } while (0)
    /* the line, despiked (cfg.despike) into the slice scratch when it has a streak; the comb neighbours stay as loaded */
    const float *line = a->px;
    if (d->cfg.despike && up && dn && sc && cvbs_despike_line(d, lam, rc, a->px, up->px, dn->px, sc, sc->raw))
        line = sc->raw;
    /* comb (comb_): 3-line, 2-line or 1-D. Missing neighbour: an infinite mismatch. In colour, a lone burst outlier
     * (bbad: its chroma is turned) is missing too, on its own row (1-D) and as the neighbour of another. */
    const int cbad = color && a->bbad;
    const cvbs_aline_t *cu = up && !cbad && !(color && up->bbad) ? up : 0, *cw = dn && !cbad && !(color && dn->bbad) ? dn : 0;
    const float *u = (cu ? cu : cw ? cw : a)->px + PXO, *w = (cw ? cw : cu ? cu : a)->px + PXO;
    const CF huge = (CF)60000.0f;
    const CF bu = cu ? (CF)0 : huge, bd = cw ? (CF)0 : huge;
    const int both_lines = cu && cw;
    float Tf = 0.05f * spanf;
    if (d->wa & WA_COMB) Tf = Tf > WA_COMB_K * d->nz_f ? Tf : WA_COMB_K * d->nz_f;   /* noise is no mismatch */
    const CF T = (CF)Tf, iT2 = (CF)(1.0f / (2.0f * Tf));
    const CF m0 = (CF)d->mk[0], m1 = (CF)d->mk[1], m2 = (CF)d->mk[2], m3 = (CF)d->mk[3];
    const CF b0 = (CF)d->bp[0], b1 = (CF)d->bp[1], b2 = (CF)d->bp[2];
    const CF c0 = (CF)0, c1 = (CF)1, chalf = (CF)0.5f;
    /* frame comb (split_): the line one and two frames ago, and the changes up to which a pixel counts as still. With
     * noise: twice these limits take over dashes of the earlier frames in a moving picture, half of them gain nothing. */
    const cvbs_fline_t *f1 = color && !cbad ? frame_line(d, lam - FC_LINES, rc) : 0, *f2 = f1 ? frame_line(d, lam - 2 * FC_LINES, rc) : 0;
    const CF o1 = (CF)(f2 ? rc->blank - f1->blank : 0.0f), o2 = (CF)(f2 ? rc->blank - f2->blank : 0.0f);
    const float nz = d->nz_f, Lf = FC_LF * spanf, Hf = FC_HF * spanf, Cf = FC_CH * spanf;
    const CF iL = (CF)(1.0f / (Lf > 0.75f * nz ? Lf : 0.75f * nz)), iH = (CF)(1.0f / (Hf > 1.25f * nz ? Hf : 1.25f * nz));
    const CF iC = (CF)(1.0f / (Cf > 1.0f * nz ? Cf : 1.0f * nz)), tn = (CF)nz;
    /* demodulation reference, rotated to pixel 0's carrier phase on this line */
    const float rre = color ? rc->rre * a->cth - rc->rim * a->sth : 0.0f, rim = color ? rc->rre * a->sth + rc->rim * a->cth : 0.0f;
    const float gu = color ? rc->gu : 0.0f, gv = color ? rc->gv : 0.0f;
    /* TNR (luma): blend with the last field of the same parity (itself filtered: a first-order recursive filter)
     * where the picture has not changed. The change is averaged over 3 px, so FM noise (~4 codes rms) passes as
     * still and real motion does not. Still: 50/50 (noise x0.58 at steady state); fades to the live value between
     * 8 and 16 codes of change. yh keeps the result in codes. */
    const CF k = (CF)(255.0f / spanf), ik = (CF)(spanf / 255.0f);
    CF dprev = c0;                                          /* TNR change at x0 - 1 (before yh[x0 - 1] was updated) */

    for (int x0 = 0; x0 < CVBS_W; x0 += CH) {
        const float *sf = line + PXO + x0, *uu0 = u + x0, *ww0 = w + x0;    /* index i = x - x0 */
        CF sb[CH + 16], *s = sb + 8;                        /* this line, s[-8 .. CH+8) */
        for (int i = -8; i < CH + 8; i++) s[i] = (CF)sf[i];
        CF Yb[CH + 16], U[CH], V[CH], *Y = Yb + 8;          /* valid at [-2 .. CH+1], as sources of the two */
        if (color) {
            CF kwb[CH + 16], vb[CH + 16], wrb[CH + 16], wib[CH + 16], yrb[CH + 16];
            CF *kw = kwb + 8, *v = vb + 8, *wr = wrb + 8, *wi = wib + 8, *yr = yrb + 8;
            split_(s, uu0, ww0, bu, bd, !cu && !cw, T, iT2, tn, f2 ? f1->px + FC_M + x0 : 0,
                   f2 ? f2->px + FC_M + x0 : 0, o1, o2, iL, iH, iC, b0, b1, b2, yr, v, kw);
            /* demodulate by the carrier table (the line's phase is in rre / rim) */
            for (int i = -8; i < CH + 8; i += 8) {
                const V8 q = v8load_(v + i);
                v8store_(wr + i, q * v8loadf_(d->lo_c + PXO + x0 + i));
                v8store_(wi + i, -q * v8loadf_(d->lo_s + PXO + x0 + i));
            }
            LUMA_(yr);
            if (x0 == 0) Y[-2] = Y[-1] = huge;               /* no chroma in the 2 edge pixels (step test in chroma_) */
            if (x0 + CH == CVBS_W) Y[CH] = Y[CH + 1] = huge;
            chroma_(wr, wi, kw, Y, inv_raw, U, V);
        } else if (mcomb) {
            /* colour off (MONO, colour killer, 7.68 MSPS), cfg.mono_comb: the same comb, luma only. The subcarrier
             * of a colour camera is still in the line; [1 4 1] / 6 alone leaves it at -4.8 dB (dot crawl). No
             * demodulation, no chroma filter: less work than the colour path. */
            CF cbuf[CH + 10], kwb[CH + 10], yrb[CH + 6];
            CF *c = cbuf + 5, *kw = kwb + 5, *yr = yrb + 3;
            comb_(s, uu0, ww0, bu, bd, both_lines, T, iT2, m0, m1, m2, m3, c, kw);
            for (int i = -3; i < CH + 3; i++) {
                CF v = b0 * c[i] + b1 * (c[i - 1] + c[i + 1]) + b2 * (c[i - 2] + c[i + 2]);
                yr[i] = s[i] - v - (c1 - kw[i]) * (c[i] - v);
            }
            LUMA_(yr);
            for (int i = 0; i < CH; i++) U[i] = V[i] = c0;
        } else {
            LUMA_(s);
            for (int i = 0; i < CH; i++) U[i] = V[i] = c0;
        }
        if (yh) {
            uint8_t *yc = yh + x0;
            if (tnr) {
                CF ddb[CH + 2], *dd = ddb + 1;              /* dd[-1 .. CH] */
                dd[-1] = dprev;
                for (int i = 0; i < CH; i++) dd[i] = (Y[i] - bl_raw) * k - (CF)yc[i];
                dd[CH] = x0 + CH < CVBS_W ? (Y[CH] - bl_raw) * k - (CF)yc[CH] : c0;
                dprev = dd[CH - 1];
                const int i0 = x0 == 0 ? 1 : 0, i1 = x0 + CH == CVBS_W ? CH - 1 : CH;   /* the 2 edge pixels stay live */
                const CF c13 = (CF)(1.0f / 3.0f), c16t = (CF)16, ci16 = (CF)(1.0f / 16.0f);
                for (int i = i0; i < i1; i++) {
                    CF s3 = dd[i - 1] + dd[i] + dd[i + 1];
                    s3 = CABS(s3) * c13;
                    CF wt = (c16t - s3) * ci16;               /* 8 -> 0.5 .. 16 -> 0 */
                    wt = CCLAMP(wt, c0, chalf);
                    Y[i] -= wt * dd[i] * ik;
                }
            }
            const CF c255 = (CF)255, ch5 = (CF)0.5f;
            for (int i = 0; i < CH; i++) {
                CF q = (Y[i] - bl_raw) * k + ch5;
                q = CCLAMP(q, c0, c255);
                yc[i] = (uint8_t)q;
            }
        }
        if (d->cfg.auto_level && sc) {
            for (int j = 0; j < CH; j += 8) {
                float y01 = ((float)Y[j] - rc->blank) * inv0_f;
                int bin = (int)(y01 * 31.0f + 0.5f);
                bin = bin < 0 ? 0 : (bin > 31 ? 31 : bin);
                sc->ae_hist[bin]++;
            }
        }

#ifdef RYUV
        /* -> BT.709 video-range Y'CbCr: the same saturation gate and soft coring as the ARGB path below, then the
         * (y, u, v) -> RGB -> Y'CbCr matrix in one step; Cb / Cr the mean of each pixel pair */
        uint8_t *oy = dst + x0, *ocb = dst + CVBS_W + x0 / 2, *ocr = dst + CVBS_W + CVBS_W / 2 + x0 / 2;
        int i = 0;
        RENDER_OUT_YUV_NEON
        for (; i < CH; i += 2) {
            float cb = 0.0f, cr = 0.0f;
            for (int k = 0; k < 2; k++) {
                float yv = ((float)Y[i + k] - (float)bl) * (float)inv;
                float sat = clampf((1.04f - yv) * (1.0f / 0.12f), 0.0f, 1.0f) * clampf(yv * (1.0f / 0.05f), 0.0f, 1.0f);
                float r0 = (float)U[i + k], i0 = (float)V[i + k];
                float uu = gu * sat * (r0 * rre + i0 * rim), vv = gv * sat * (i0 * rre - r0 * rim);
                float m2v = uu * uu + vv * vv, cr2 = m2v / (m2v + CORE2);
                uu *= cr2;
                vv *= cr2;
                oy[i + k] = (uint8_t)clampf(16.5f + 219.0f * (yv + K709_YU * uu + K709_YV * vv), 0.0f, 255.0f);
                cb += K709_BU * uu + K709_BV * vv;
                cr += K709_RU * uu + K709_RV * vv;
            }
            ocb[i / 2] = (uint8_t)clampf(128.5f + 112.0f * cb, 0.0f, 255.0f);
            ocr[i / 2] = (uint8_t)clampf(128.5f + 112.0f * cr, 0.0f, 255.0f);
        }
#else
        /* YUV -> ARGB. Soft chroma coring: weak chroma (a camera's tint on grey walls, residual noise) x m^2/(m^2+t^2),
         * t = 0.03 (U/V units, white = 1); strong colour almost untouched (0.15 -> x0.96). No colour in clipped
         * highlights (super-white OSD, sky) or at black (noise, and the receiver's I/Q-imbalance spur at 2 x f_inst
         * sits in the chroma band there; the real fix is radio side). */
        uint32_t *o = dst + x0;
        int i = 0;
        RENDER_YUV_NEON
        for (; i < CH; i++) {
            float yv = ((float)Y[i] - (float)bl) * (float)inv;
            float sat = clampf((1.04f - yv) * (1.0f / 0.12f), 0.0f, 1.0f) * clampf(yv * (1.0f / 0.05f), 0.0f, 1.0f);
            float r0 = (float)U[i], i0 = (float)V[i];
            float uu = gu * sat * (r0 * rre + i0 * rim), vv = gv * sat * (i0 * rre - r0 * rim);
            float m2v = uu * uu + vv * vv, cr = m2v / (m2v + CORE2);
            uu *= cr;
            vv *= cr;
            float R = yv + 1.1403f * vv, B = yv + 2.0325f * uu, G = yv - 0.3947f * uu - 0.5806f * vv;
            int ri = (int)(clampf(R, 0.0f, 1.0f) * 255.0f + 0.5f);
            int gi = (int)(clampf(G, 0.0f, 1.0f) * 255.0f + 0.5f);
            int bi = (int)(clampf(B, 0.0f, 1.0f) * 255.0f + 0.5f);
            o[i] = 0xff000000u | (uint32_t)(ri << 16) | (uint32_t)(gi << 8) | (uint32_t)bi;
        }
#endif
    }
}

#undef LUMA_
#undef soften_
#undef sharpen_
#undef comb_
#undef split_
#undef chroma_
#undef NOTCH
#undef flags_
#undef glitch_
#undef V8
#undef v8load_
#undef v8loadf_
#undef v8load8_
#undef v8store_
#undef v8abs_
#undef v8min_
#undef v8max_
#undef v8sel_
#undef NB
#undef CABS
#undef CCLAMP
#undef RCAT
#undef RCAT2
