/* SPDX-License-Identifier: LicenseRef-PolyForm-Strict-1.0.0 */
/* Read only the two layouts produced by this project. */
#include "n3_mjdec.h"
#include "n3_mp4.h"
#define REPLAY_AVI_MAX 54000u /* 15 min on the 60 fps AVI grid */
#define REPLAY_HOLD (-2)       /* AVI placeholder: keep the previous picture for *delay */
#define REPLAY_MAX_DELAY 3000000u
typedef struct {
    FILE *f;
    unsigned frames, index, fps, timescale;
    uint8_t *meta, *sizes, *timing;
    uint8_t config[528];
    unsigned config_size;
} replay;
static unsigned read_be(const uint8_t *p) {
    return ((unsigned)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
}
static int replay_open(replay *r, FILE *f) {
    uint8_t h[240];
    *r = (replay){.f = f};
    if (fread(h, 1, sizeof h, f) != sizeof h)
        return 0;
    if (!memcmp(h, "RIFF", 4) && !memcmp(h + 8, "AVI ", 4) && !memcmp(h + 188, "MJPG", 4) &&
        !memcmp(h + 236, "movi", 4) && mp4_le(h + 176) == 640 && mp4_le(h + 180) == 360) {
        r->fps = mp4_le(h + 132);
        r->frames = mp4_le(h + 140);
        return r->frames && r->frames <= REPLAY_AVI_MAX && r->fps && r->fps <= 120;
    }
    /* moov at 28 (older builds) or behind the checkpoint selector (n3_mp4.h). A clip
     * cut by a power loss plays up to its last checkpoint. */
    uint32_t bytes = 0;
    long at = memcmp(h + 4, "ftypisom", 8) ? 0 : mp4_locate(f, &bytes);
    if (!at || bytes < 256 || bytes > MP4_FRONT)
        return 0;
    r->meta = malloc(bytes);
    if (!r->meta || fseek(f, at, SEEK_SET) || fread(r->meta, 1, bytes, f) != bytes)
        return 0;
    uint8_t *p = r->meta, *end = p + bytes;
    /* Descend the single video track. Reject foreign sample layouts. */
    const char *path[] = {"moov", "trak", "mdia", "minf", "stbl"};
    r->timescale = 1000; /* builds before n3_mp4.h's 90 kHz clips */
    for (unsigned i = 0; i < 5; i++) {
        while (end - p >= 8 && memcmp(p + 4, path[i], 4)) {
            unsigned n = read_be(p);
            if (n < 8 || n > end - p)
                return 0;
            if (i == 3 && !memcmp(p + 4, "mdhd", 4) && n >= 24 && !p[8])
                r->timescale = read_be(p + 20);
            p += n;
        }
        if (end - p < 8 || read_be(p) < 8 || read_be(p) > end - p)
            return 0;
        end = p + read_be(p);
        p += 8;
    }
    unsigned times = 0, data = 0;
    if (!r->timescale || r->timescale > 1000000)
        return 0;
    while (end - p >= 8) {
        unsigned n = read_be(p);
        if (n < 8 || n > end - p)
            return 0;
        if (!memcmp(p + 4, "stsz", 4)) {
            if (n < 20 || read_be(p + 12))
                return 0;
            r->frames = read_be(p + 16);
            if (!r->frames || r->frames > MP4_MAX || n != 20 + 4 * r->frames)
                return 0;
            r->sizes = p + 20;
        } else if (!memcmp(p + 4, "stts", 4)) {
            if (n < 16)
                return 0;
            times = read_be(p + 12);
            if (!times || times > MP4_MAX || n != 16 + times * 8)
                return 0;
            r->timing = p + 16;
        } else if (!memcmp(p + 4, "stco", 4)) {
            if (n != 20 || read_be(p + 12) != 1)
                return 0;
            data = read_be(p + 16);
        } else if (!memcmp(p + 4, "stsd", 4)) {
            if (n < 120 || memcmp(p + 20, "avc1", 4) || memcmp(p + 106, "avcC", 4))
                return 0;
            unsigned a = 116;
            r->config_size = 0;
            for (int j = 0; j < 2; j++) {
                if (a + 2 > n)
                    return 0;
                unsigned len = (p[a] << 8) | p[a + 1];
                a += 2;
                if (!len || len > 255 || a + len > n || (p[a] & 31) != 7 + j)
                    return 0;
                memcpy(r->config + r->config_size, "\0\0\0\1", 4);
                r->config_size += 4;
                memcpy(r->config + r->config_size, p + a, len);
                r->config_size += len;
                a += len + 1;
            }
        }
        p += n;
    }
    return r->frames && times == r->frames && r->config_size && data >= 36 &&
           !fseek(f, (long)data, SEEK_SET);
}
static int replay_next(replay *r, uint8_t *dst, unsigned cap, unsigned *delay) {
    if (r->index >= r->frames)
        return 0;
    unsigned i = r->index++;
    if (r->fps) {
        uint8_t header[8];
        if (fread(header, 1, 8, r->f) != 8 || memcmp(header, "00dc", 4))
            return -1;
        unsigned n = mp4_le(header + 4);
        *delay = 1000000 / r->fps;
        if (!n) /* placeholder for a frame the recorder dropped: hold the picture */
            return REPLAY_HOLD;
        if (n < 4 || n > cap || fread(dst, 1, n, r->f) != n || dst[0] != 255 || dst[1] != 216 ||
            dst[n - 2] != 255 || dst[n - 1] != 217)
            return -1;
        if (n & 1)
            fgetc(r->f);
        return n;
    }
    unsigned n = read_be(r->sizes + i * 4), skip = i ? 0 : r->config_size;
    uint64_t ticks = read_be(r->timing + i * 8 + 4);
    if (!ticks || n < 5 || skip > cap || n > cap - skip)
        return -1;
    /* A long capture gap (scan, retune, radio recovery) is real time in the clip; the
     * player waits at most 3 s on it. */
    uint64_t us = ticks * 1000000u / r->timescale;
    *delay = us > REPLAY_MAX_DELAY ? REPLAY_MAX_DELAY : us ? (unsigned)us : 1;
    memcpy(dst, r->config, skip);
    dst += skip;
    if (fread(dst, 1, n, r->f) != n)
        return -1;
    for (unsigned a = 0; a < n;) {
        if (n - a < 5)
            return -1;
        unsigned len = read_be(dst + a);
        if (!len || len > n - a - 4)
            return -1;
        memcpy(dst + a, "\0\0\0\1", 4);
        a += 4 + len;
    }
    return n + skip;
}
#ifndef N3_REPLAY_TEST
/* ABI used by the N3 system libavcodec. AVPacket +0x18 is data, +0x2c is size. */
typedef struct {
    uint8_t *data[8];
    int stride[8];
    void *ext;
    int w, h, samples, format;
} frame_prefix;
static struct {
    void *lib, *ctx;
    frame_prefix *frame;
    void (*free_ctx)(void **);
    void (*free_frame)(frame_prefix **);
    void (*packet_init)(void *);
    int (*decode)(void *, frame_prefix *, int *, void *);
} av;
static void replay_close(replay *r) {
    if (av.frame)
        av.free_frame(&av.frame);
    if (av.ctx)
        av.free_ctx(&av.ctx);
    if (r->f)
        fclose(r->f);
    free(r->meta);
    *r = (replay){0};
}
static int h264_open(void) {
    if (!av.lib)
        av.lib = dlopen("libavcodec.so", RTLD_NOW);
    if (!av.lib)
        return 0;
    void (*reg)(void) = dlsym(av.lib, "avcodec_register_all");
    void *(*find)(const char *) = dlsym(av.lib, "avcodec_find_decoder_by_name");
    void *(*alloc)(void *) = dlsym(av.lib, "avcodec_alloc_context3");
    int (*start)(void *, void *, void *) = dlsym(av.lib, "avcodec_open2");
    frame_prefix *(*frame)(void) = dlsym(av.lib, "av_frame_alloc");
    av.free_ctx = dlsym(av.lib, "avcodec_free_context");
    av.free_frame = dlsym(av.lib, "av_frame_free");
    av.decode = dlsym(av.lib, "avcodec_decode_video2");
    av.packet_init = dlsym(av.lib, "av_init_packet");
    if (!reg || !find || !alloc || !start || !frame || !av.free_ctx || !av.free_frame || !av.decode ||
        !av.packet_init)
        return 0;
    reg();
    void *decoder = find("h264");
    return decoder && (av.ctx = alloc(decoder)) && (av.frame = frame()) &&
           !start(av.ctx, decoder, NULL);
}
static int replay_frame(replay *r, uint32_t *canvas, unsigned *delay) {
    static uint8_t data[2097152 + 64];
    int len = replay_next(r, data, sizeof data - 64, delay);
    if (len == REPLAY_HOLD)
        return 1;
    if (len <= 0)
        return 0;
    if (r->fps)
        return mjd_decode(data, len, canvas, 640, 360) == 0;
    if (!av.ctx && !h264_open())
        return 0;
    memset(data + len, 0, 64);
    struct {
        uint64_t prefix[3];
        uint8_t *data;
        int pad[3];
        int size;
        uint64_t rest[24];
    } pkt = {0};
    av.packet_init(&pkt);
    pkt.data = data;
    pkt.size = len;
    int got = 0;
    frame_prefix *v = av.frame;
    if (av.decode(av.ctx, v, &got, &pkt) < 0 || !got || v->w != 1920 || v->h != 1080 ||
        (v->format != 0 && v->format != 12))
        return 0;
    for (int j = 0; j < 3; j++)
        if (!v->data[j] || v->stride[j] < (j ? 960 : 1920) || v->stride[j] > 8192)
            return 0;
    for (int y = 0; y < 360; y++) {
        const uint8_t *Y = v->data[0] + 3 * y * v->stride[0];
        const uint8_t *U = v->data[1] + (3 * y / 2) * v->stride[1];
        const uint8_t *V = v->data[2] + (3 * y / 2) * v->stride[2];
        for (int x = 0; x < 640; x++) {
            int b = U[3 * x / 2] - 128, c = V[3 * x / 2] - 128, l = 298 * (Y[3 * x] - 16);
            canvas[640 * y + x] = 0xff000000u | ((uint32_t)mjd_clamp8((l + 409 * c) >> 8) << 16) |
                                  (mjd_clamp8((l - 100 * b - 208 * c) >> 8) << 8) |
                                  mjd_clamp8((l + 516 * b) >> 8);
        }
    }
    return 1;
}
#endif
