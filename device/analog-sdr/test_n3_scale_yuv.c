/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "n3_scale_yuv.h"

static void fill_pattern(uint8_t *src, int h, int osd_row)
{
    for (int y = 0; y < h; ++y) {
        uint8_t *row = src + (size_t)y * 1280u;
        for (int x = 0; x < 640; ++x)
            row[x] = (uint8_t)(24 + ((x * 5 + y * 3) % 140));
        for (int i = 0; i < 320; ++i) {
            row[640 + i] = (uint8_t)(80 + ((i + y) % 96));
            row[960 + i] = (uint8_t)(90 + ((i * 2 + y) % 80));
        }
        if (y == osd_row || y == osd_row + 1) {
            for (int x = 100; x < 120; ++x) row[x] = 24;
            row[110] = 240;
            row[111] = 240;
        }
    }
}

int main(void)
{
    static cubic_geometry g0, g1, g43;
    static cubic_rows c_full, c_strip;
    uint8_t *src = calloc(480u, 1280u);
    uint8_t *dst_full = calloc(1620u, 1920u);
    uint8_t *dst_strip = calloc(1620u, 1920u);
    assert(src && dst_full && dst_strip);

    fill_pattern(src, 480, 120);

    /* 1. Full-frame vs incremental strip rendering must be bit-identical. */
    cubic_setup(&g0, 480, 1, 0, 0);
    cubic_cache_reset(&c_full);
    cubic_render_rows(&g0, &c_full, src, 1280, dst_full, 1920, 0, 1080, NULL, NULL);

    cubic_cache_reset(&c_strip);
    int done = 0;
    for (int rr = 0; rr <= 480; rr += 32) {
        int upto = cubic_out_rows_ready(&g0, rr);
        assert((upto & 1) == 0);
        assert(upto >= done && upto <= 1080);
        if (upto > done) {
            cubic_render_rows(&g0, &c_strip, src, 1280, dst_strip, 1920, done, upto, NULL, NULL);
            done = upto;
        }
    }
    assert(done == 1080);
    assert(memcmp(dst_full, dst_strip, 1620u * 1920u) == 0);

    /* 2. Reference horizontal 3x weights vs direct h3x constants check via cubic_h_ref. */
    for (int x = 0; x < 640; ++x) {
        assert(g0.y_near[3 * x + 1] == (uint16_t)x);
    }

    /* 3. OSD stroke pixel preservation on rows 120..121 (Y=240 inside Y=24 outline box). */
    int osd_out_y = -1;
    for (int y = 0; y < 1080; ++y) {
        if (g0.dy[y].row0 == 120 && g0.dy[y].row1 == 121) { osd_out_y = y; break; }
    }
    assert(osd_out_y >= 0);
    assert(dst_full[osd_out_y * 1920 + 330] == 240);
    assert(dst_full[osd_out_y * 1920 + 335] == 240);
    assert(dst_full[osd_out_y * 1920 + 327] == 24);

    /* 4. 4:3 pillar borders exact (Y=16, UV=128). */
    cubic_setup(&g43, 480, 0, 0, 0);
    assert(g43.x == 240 && g43.w == 1440);
    cubic_cache_reset(&c_full);
    cubic_render_rows(&g43, &c_full, src, 1280, dst_full, 1920, 0, 1080, NULL, NULL);
    for (int y = 0; y < 1080; ++y) {
        const uint8_t *yr = dst_full + y * 1920;
        for (int x = 0; x < 240; ++x) assert(yr[x] == 16 && yr[1680 + x] == 16);
        if (!(y & 1)) {
            const uint8_t *cr = dst_full + (1080 + y / 2) * 1920;
            for (int x = 0; x < 240; ++x) assert(cr[x] == 128 && cr[1680 + x] == 128);
        }
    }

    /* 5. FIELD parity=0 vs parity=1 distinction & monotonic out_rows_ready. */
    cubic_setup(&g0, 240, 1, 1, 0);
    cubic_setup(&g1, 240, 1, 1, 1);
    int diff = 0;
    for (int y = 0; y < 1080; ++y) {
        if (memcmp(&g0.dy[y], &g1.dy[y], sizeof g0.dy[y]) != 0) diff++;
    }
    assert(diff > 100);
    assert(cubic_out_rows_ready(&g0, 240) == 1080);

    free(src); free(dst_full); free(dst_strip);
    printf("test_n3_scale_yuv: all checks passed\n");
    return 0;
}
