/* Offline ABI/queue and mux/replay tests. No device libraries are loaded. */
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define N3_AVC_TEST
#define N3_REPLAY_TEST
#include "n3_avc.h"
#include "n3_play.h"
#include "sdr/dvr_mjpeg.h"
#define N3_GUARD_TEST
#define N3_GUARD_ACK "analog-ack"
#include "n3_guard.h"
#include <stdio.h>

static int passes, pending;
static int query(void *a, void *b) {
    (void)a;
    (void)b;
    passes++;
    return 7;
}
static int drain(void *a, void *b) {
    (void)a;
    (void)b;
    return pending-- <= 0;
}
static int touch(void *a, void *b, void *c) {
    (void)c;
    return drain(a, b);
}
static void key(void *a, void *b, void *c, void *d) {
    assert(a == b && c == d);
    passes++;
}
static void tap(void *a, void *b, void *c, void *d, void *e) {
    assert(e == &pending);
    key(a, b, c, d);
}
static int panel(void *h, const uint32_t *p) {
    (void)p;
    (void)h;
    passes++;
    return 3;
}
static ui_blend observed;
static int blend(void *h, int8_t plane, ui_blend *p) {
    (void)h;
    (void)plane;
    observed = *p;
    return 0;
}
static int release(void *h, int8_t plane) {
    (void)h;
    return plane;
}
static void guard_test(void) {
    stock_key = key;
    stock_touch = tap;
    get_key = drain;
    get_touch = touch;
    stock_param = query;
    stock_power = stock_brightness = panel;
    stock_blend = blend;
    stock_release = release;
    armed = 1;
    ui_blend src = {.enable = 1, .alpha = 255, .order = 2};
    uint32_t q[] = {16, 1}, power[] = {27, 0, 0};
    EwBspKeyEventProcess(NULL, NULL, NULL, NULL);
    EwBspTouchEventProcess(NULL, NULL, NULL, NULL, &pending);
    assert(passes == 2 && media_recorder_get_param(q, q) == 7);
    assert(!duss_hal_display_plane_blending_set(q, 5, &src) && observed.alpha == 255);
    active = 1;
    pending = 3;
    EwBspKeyEventProcess(NULL, NULL, NULL, NULL);
    pending = 67;
    EwBspTouchEventProcess(NULL, NULL, NULL, NULL, NULL);
    assert(passes == 3 && keys == 3 && touches == 64);
    assert(media_recorder_get_param(q, q) == -1 && queries == 1);
    q[1] = 0;
    assert(media_recorder_get_param(q, q) == 7);
    q[1] = 1;
    q[0] = 17;
    assert(media_recorder_get_param(q, q) == 7);
    assert(media_recorder_get_param(q, NULL) == 7);
    assert(!duss_hal_display_panel_set_power(q, power));
    assert(!duss_hal_display_panel_set_brightness(q, power));
    power[2] = 1;
    assert(duss_hal_display_panel_set_power(q, power) == 3);
    assert(!duss_hal_display_plane_blending_set(q, 4, &src) && observed.alpha == 255);
    assert(!duss_hal_display_plane_blending_set(q, 5, &src) && observed.alpha == 0 && observed.global);
    assert(!memcmp(&saved, &src, sizeof src) && saved.alpha == 255);
    assert(duss_hal_display_release_plane(q, 5) == 5 && !display);
    active = 0;
    assert(duss_hal_display_panel_set_brightness(q, power) == 3);
}
/* Lease/ack lifecycle: transient misses never end a session, a guard
 * without GRAP0 never claims one, and only the owner removes the ack. */
static void guard_lease_test(void) {
    unsigned misses = 0;
    assert(guard_decide(0, 1, 0, 0, 1, &misses) == GUARD_KEEP);     /* duplicate: no display */
    assert(guard_decide(0, 1, 0, 1, 0, &misses) == GUARD_KEEP);     /* another ack is live */
    assert(guard_decide(0, 1, 0, 1, 1, &misses) == GUARD_ACTIVATE);
    assert(guard_decide(1, 1, 1, 1, 1, &misses) == GUARD_KEEP && misses == 0);
    assert(guard_decide(1, 0, 0, 1, 1, &misses) == GUARD_KEEP && misses == 1);
    assert(guard_decide(1, 1, 1, 1, 1, &misses) == GUARD_KEEP && misses == 0);
    assert(guard_decide(1, 0, 0, 1, 1, &misses) == GUARD_KEEP);
    assert(guard_decide(1, 1, 0, 1, 1, &misses) == GUARD_KEEP);     /* other session's lease */
    assert(guard_decide(1, 0, 0, 1, 1, &misses) == GUARD_RELEASE);
    misses = 0;
    assert(guard_decide(1, 1, 1, 0, 1, &misses) == GUARD_RELEASE);  /* GRAP0 handle lost */

    FILE *f = fopen(N3_GUARD_ACK, "wb");
    assert(f && fputs("boot:42\n", f) >= 0 && !fclose(f));
    assert(guard_ack_busy());
    assert(!guard_drop_ack("boot:41\n") && !access(N3_GUARD_ACK, F_OK));
    assert(!guard_drop_ack("boot:42") && !access(N3_GUARD_ACK, F_OK));
    assert(guard_drop_ack("boot:42\n") && access(N3_GUARD_ACK, F_OK));
    assert(!guard_ack_busy() && !guard_drop_ack("boot:42\n"));
}
static void avc_test(void) {
    assert(!space_for_sample(0, 4096) && !space_for_sample(259, 1 << 20) &&
           space_for_sample(260, 1 << 20));
    avc_event(NULL, NULL, OMX_EventCmdComplete, OMX_CommandStateSet, OMX_StateIdle, NULL);
    assert(enc.state == OMX_StateIdle);
    uint8_t data[48] = {0, 0, 0,    1,   0x65, 1,  2, 3, 40,  0,  0, 0,    1, 0, 0,
                        0, 1, 0,    0,   0,    1,  0, 0, 127, 15, 0, 0,    0, 0, 0,
                        0, 1, 0x67, 100, 0,    52, 1, 0, 0,   0,  1, 0x68, 1};
    buffer b = {.pBuffer = data,
                .nAllocLen = 48,
                .nFilledLen = 8,
                .nTimeStamp = 1000,
                .nFlags = OMX_BUFFERFLAG_EXTRADATA};
    enc.in[1] = &b;
    avc_empty(NULL, NULL, &b);
    assert(enc.ready[1] && !enc.ready[0]);
    for (int i = 0; i < 8; i++)
        avc_fill(NULL, NULL, &b);
    assert(!enc.error && enc.tail == 8);
    avc_fill(NULL, NULL, &b);
    assert(enc.error);
    FILE *f = fopen("roundtrip.mp4", "wb+");
    assert(f && !mp4_begin(&enc.movie, f));
    assert(mp4_finish(&enc.movie) < 0);
    b.nAllocLen = 39;
    assert(avc_write(&b) < 0);
    b.nAllocLen = 48;
    assert(!avc_write(&b));
    b.nTimeStamp = 19000;
    b.nFlags = 0;
    data[4] = 0x61;
    assert(!avc_write(&b));
    assert(enc.movie.keys == 1 && enc.movie.count == 2 && !mp4_finish(&enc.movie));
    rewind(f);
    replay r;
    assert(replay_open(&r, f) && r.frames == 2);
    unsigned delay;
    uint8_t dst[128];
    assert(replay_next(&r, dst, sizeof dst, &delay) == 23 && delay == 18000 && dst[4] == 0x67 &&
           dst[19] == 0x65);
    assert(replay_next(&r, dst, sizeof dst, &delay) == 8 && dst[4] == 0x61);
    assert(!replay_next(&r, dst, sizeof dst, &delay));
    free(r.meta);
    fclose(f);
}
static void avi_test(void) {
    static uint32_t pixels[640 * 360];
    static uint8_t jpg[DVR_JPEG_CAP];
    unsigned n = dvr_encode_jpeg_argb(pixels, 640, 360, jpg, sizeof jpg);
    assert(n > 0);
    uint8_t hdr[240], chunk[8] = {'0', '0', 'd', 'c'};
    dvr_build_avi_header(hdr, 640, 360, 40, 1, n + 8, 0);
    dvr_le32(chunk + 4, n);
    FILE *f = fopen("roundtrip.avi", "wb+");
    assert(f);
    fwrite(hdr, 1, 240, f);
    fwrite(chunk, 1, 8, f);
    fwrite(jpg, 1, n, f);
    rewind(f);
    replay r;
    assert(replay_open(&r, f));
    unsigned delay;
    assert(replay_next(&r, jpg, sizeof jpg, &delay) == (int)n && delay == 25000);
    assert(!mjd_decode(jpg, n, pixels, 640, 360));
    assert((pixels[100] & 255) < 5);
    assert(mjd_decode(jpg, 12, pixels, 640, 360) < 0);
    uint8_t bad[] = {255, 216, 255, 196, 0, 3, 0};
    assert(mjd_decode(bad, sizeof bad, pixels, 640, 360) < 0);
    fclose(f);
}
int main(void) {
    guard_test();
    guard_lease_test();
    avc_test();
    avi_test();
    return 0;
}
