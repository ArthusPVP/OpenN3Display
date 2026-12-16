/* SPDX-License-Identifier: GPL-3.0-or-later */
/* test_cvbs_weak.c - lock on weak signals and whatever the picture shows, no lock on noise. Uses the generator of test_cvbs.c.
 *   cc -O3 test_cvbs_weak.c cvbs.c cvbs_line.c cvbs_field.c cvbs_yuv.c -lm -o test_cvbs_weak && ./test_cvbs_weak */
#define main test_cvbs_main
#include "test_cvbs.c"
#undef main
#include "cvbs_sync.c"                 /* acq_smooth() is static */

/* plain reference: sorted median of 5, then the mean of 5 rounded half away from zero; edge samples repeat */
static void smooth_ref(const int8_t *in, int8_t *out, int n)
{
    int8_t *m = malloc((size_t)n);
    for (int i = 0; i < n; i++) {
        int w[5];
        for (int k = 0; k < 5; k++) w[k] = in[clampi(i + k - 2, 0, n - 1)];
        for (int x = 1; x < 5; x++)
            for (int y = x; y > 0 && w[y - 1] > w[y]; y--) { int q = w[y]; w[y] = w[y - 1]; w[y - 1] = q; }
        m[i] = (int8_t)w[2];
    }
    for (int i = 0; i < n; i++) {
        int s = 0;
        for (int k = -2; k <= 2; k++) s += m[clampi(i + k, 0, n - 1)];
        out[i] = (int8_t)((s + (s >= 0 ? 2 : -2)) / 5);
    }
    free(m);
}

static void test_smooth(void)
{
    static int8_t a[4099], want[4099];
    unsigned seed = 99;
    static const int sizes[] = { 0, 1, 4, 7, 8, 9, 23, 64, 4099 };
    for (unsigned s = 0; s < sizeof sizes / sizeof *sizes; s++) {
        const int n = sizes[s];
        for (int i = 0; i < n; i++) { seed = seed * 1664525u + 1013904223u; a[i] = (int8_t)(seed >> 24); }
        if (n >= 8) smooth_ref(a, want, n); else memcpy(want, a, (size_t)n);
        acq_smooth(a, n);
        CHECK(!memcmp(a, want, (size_t)n), "smoothing of %d samples differs from the reference", n);
    }
}

typedef struct { double sync, blank; int n, std_ok; const cvbs_std_t *want; } lvl_t;
static void levels(const cvbs_t *d, int idx, void *ctx)
{
    lvl_t *l = ctx;
    (void)idx;
    l->sync += d->sync_h; l->blank += d->blank; l->n++;
    l->std_ok += d->std->id == l->want->id;
}

/* The camera may look at bright sky or a white wall when Analog starts or the signal comes back: the lock must not
 * depend on the picture. */
static void test_even_pictures(void)
{
    const cvbs_std_t *S[2] = { &CVBS_STD_NTSC_M, &CVBS_STD_PAL_BG };
    static const int white[] = { 0, 90, 100 }, cnr[] = { 0, 20, 10 };     /* 0 dB: clean */
    for (int pal = 0; pal < 2; pal++)
        for (int c = 0; c < 3; c++)
            for (int w = 0; w < 3; w++) {
                gen_t g = { S[pal], 15.36e6, cnr[c], 0.6, 0, 100 + white[w] };
                lvl_t l = { 0, 0, 0, 0, S[pal] };
                g_seed = 777u;
                run_t r = run(&g, (long)(0.3 * g.fs), levels, &l);
                const double sync = l.n ? l.sync / l.n : 0.0, blank = l.n ? l.blank / l.n : 0.0;
                printf("%s %3d %% white, %2d dB: %d fields, sync %.1f, blank %.1f\n", pal ? "PAL" : "NTSC", white[w], cnr[c],
                       r.fields, sync, blank);
                CHECK(r.fields >= (pal ? 10 : 12), "%s %d %% white at %d dB: %d fields", pal ? "PAL" : "NTSC", white[w],
                      cnr[c], r.fields);
                CHECK(l.std_ok == l.n && r.par_ok >= r.par_seen - 2, "%s %d %% white at %d dB: standard or field order",
                      pal ? "PAL" : "NTSC", white[w], cnr[c]);
                CHECK(l.n && fabs(sync - 22.0) < 2.2 && fabs(blank + 29.0) < 2.2, "%s %d %% white at %d dB: levels",
                      pal ? "PAL" : "NTSC", white[w], cnr[c]);
            }
}

int main(void)
{
    const cvbs_std_t *S[2] = { &CVBS_STD_NTSC_M, &CVBS_STD_PAL_BG };
    const char *name[2] = { "NTSC", "PAL" };
    test_smooth();
    for (int pal = 0; pal < 2; pal++) {
        for (int cnr = 10; cnr >= 6; cnr -= 2) {
            for (unsigned k = 0; k < 3; k++) {
                gen_t g = { S[pal], 15.36e6, cnr, 0.6, 0, 0 };
                lvl_t l = { 0, 0, 0, 0, S[pal] };
                g_seed = 777u + 1013u * k;
                run_t r = run(&g, (long)(0.3 * g.fs), levels, &l);
                printf("%s %2d dB run %u: %d fields, sync %.1f, blank %.1f\n", name[pal], cnr, k, r.fields,
                       l.n ? l.sync / l.n : 0.0, l.n ? l.blank / l.n : 0.0);
                CHECK(r.fields >= (pal ? 8 : 10), "%s at %d dB: %d fields", name[pal], cnr, r.fields);
                CHECK(l.std_ok == l.n, "%s at %d dB: wrong standard", name[pal], cnr);
                CHECK(r.par_ok >= r.par_seen - 2, "%s at %d dB: field order %d/%d", name[pal], cnr, r.par_ok, r.par_seen);
                CHECK(l.n && fabs(l.sync / l.n - 22.0) < 2.2 && fabs(l.blank / l.n + 29.0) < 2.2,
                      "%s at %d dB: levels", name[pal], cnr);
            }
        }
    }
    test_even_pictures();
    for (unsigned k = 0; k < 8; k++) {                  /* no carrier: the picture must stay off */
        gen_t g = { S[k & 1], 15.36e6, -60, 0.6, 0, 0 };
        g_seed = 4242u + 7919u * k;
        run_t r = run(&g, (long)(0.4 * g.fs), NULL, NULL);
        CHECK(r.fields == 0, "noise run %u: %d false fields", k, r.fields);
    }
    printf(fails ? "cvbs weak: %d FAILED\n" : "cvbs weak: ALL PASS\n", fails);
    return fails != 0;
}
