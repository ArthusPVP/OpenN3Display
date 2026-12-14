/* MIT. N3 AVC access units -> single track ISO BMFF, no B frames.
 * One contiguous chunk. Front space covers worst-case stts, stsz, stss. */
#ifndef N3_MP4_H
#define N3_MP4_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define MP4_MAX 54000u
#define MP4_FRONT (1024u * 1024u)
typedef struct {
    FILE *file;
    unsigned count, bytes, nsps, npps;
    uint8_t sps[256], pps[256];
    uint32_t sizes[MP4_MAX], times[MP4_MAX], sync[MP4_MAX], keys;
} n3_mp4;

static void be32(FILE *f, uint32_t v) {
    const uint8_t b[] = {v >> 24, v >> 16, v >> 8, v};
    fwrite(b, 1, 4, f);
}
static void zeros(FILE *f, unsigned n) {
    while (n--)
        fputc(0, f);
}
static long box(FILE *f, const char *id) {
    long off = ftell(f);
    be32(f, 0);
    fwrite(id, 1, 4, f);
    return off;
}
static int end_box(FILE *f, long pos) {
    long end = ftell(f);
    if (pos < 0 || end < pos + 8 || fseek(f, pos, SEEK_SET))
        return -1;
    be32(f, (uint32_t)(end - pos));
    return fseek(f, end, SEEK_SET) || ferror(f) ? -1 : 0;
}
static int mp4_begin(n3_mp4 *m, FILE *f) {
    memset(m, 0, sizeof *m);
    m->file = f;
    be32(f, 28);
    fwrite("ftypisom", 1, 8, f);
    be32(f, 512);
    fwrite("isomavc1mp41", 1, 12, f);
    be32(f, MP4_FRONT - 28);
    fwrite("free", 1, 4, f);
    if (fseek(f, MP4_FRONT, SEEK_SET))
        return -1;
    box(f, "mdat");
    return ferror(f) ? -1 : 0;
}
static size_t annex_start(const uint8_t *p, size_t n, size_t i) {
    for (; i + 3 <= n; ++i)
        if (!p[i] && !p[i + 1] && (p[i + 2] == 1 || (!p[i + 2] && i + 3 < n && p[i + 3] == 1)))
            return i;
    return n;
}
/* Caller supplies one complete frame or a config block. */
static int mp4_nals(n3_mp4 *m, const uint8_t *p, size_t n, uint32_t ms, int config) {
    if (m->count >= MP4_MAX || !n || n > 4096 * 1024 || m->bytes >= 1u << 30 ||
        annex_start(p, n, 0) != 0)
        return -1;
    unsigned bytes = 0, key = 0, vcl = 0;
    for (size_t i = 0; i < n;) {
        size_t a = i + (p[i + 2] == 1 ? 3 : 4);
        i = annex_start(p, n, a);
        if (i <= a)
            return -1;
        size_t len = i - a;
        int type = p[a] & 31;
        if (type == 7 || type == 8) {
            if (len > 255 || (type == 7 && len < 4))
                return -1;
            uint8_t *buf = type == 7 ? m->sps : m->pps;
            unsigned *saved = type == 7 ? &m->nsps : &m->npps;
            if (*saved && (*saved != len || memcmp(buf, p + a, len)))
                return -1;
            memcpy(buf, p + a, len);
            *saved = len;
        } else if (!config) {
            key |= type == 5;
            vcl |= type == 1 || type == 5;
            be32(m->file, (uint32_t)len);
            if (fwrite(p + a, 1, len, m->file) != len)
                return -1;
            bytes += 4 + len;
        }
    }
    if (config)
        return 0;
    if (!vcl || !m->nsps || !m->npps || (!m->count && !key) ||
        (m->count && ms <= m->times[m->count - 1]))
        return -1;
    if (key)
        m->sync[m->keys++] = m->count + 1;
    m->times[m->count] = ms;
    m->sizes[m->count++] = bytes;
    m->bytes += bytes;
    return 0;
}
static uint32_t mp4_le(const uint8_t *p) {
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}
static int mp4_extra(n3_mp4 *m, const uint8_t *p, size_t n) {
    while (n >= 20) {
        uint32_t size = mp4_le(p), type = mp4_le(p + 12), len = mp4_le(p + 16);
        if (size < 20 || size > n || len > size - 20)
            return -1;
        if (!type)
            return 0;
        if (type == 0x7f000001)
            return mp4_nals(m, p + 20, len, 0, 1);
        p += size;
        n -= size;
    }
    return -1;
}
static void mp4_matrix(FILE *f) {
    be32(f, 65536);
    zeros(f, 12);
    be32(f, 65536);
    zeros(f, 12);
    be32(f, 0x40000000);
}
static int mp4_finish(n3_mp4 *m) {
    FILE *f = m->file;
    unsigned n = m->count;
    if (!n || ferror(f) || fseek(f, MP4_FRONT, SEEK_SET))
        return -1;
    be32(f, 8 + m->bytes);
    if (fseek(f, 28, SEEK_SET))
        return -1;
    uint32_t duration = m->times[n - 1] - m->times[0] + 17;
#define BOX(name) long name = box(f, #name)
#define END(name)                                                                                      \
    if (end_box(f, name))                                                                              \
    return -1
    BOX(moov);
    be32(f, 21);
    fwrite("freeOpenN3Display", 1, 17, f);
    BOX(mvhd);
    zeros(f, 12);
    be32(f, 1000);
    be32(f, duration);
    be32(f, 65536);
    be32(f, 0x01000000);
    zeros(f, 8);
    mp4_matrix(f);
    zeros(f, 24);
    be32(f, 2);
    END(mvhd);
    BOX(trak);
    BOX(tkhd);
    be32(f, 7);
    zeros(f, 8);
    be32(f, 1);
    be32(f, 0);
    be32(f, duration);
    zeros(f, 16);
    mp4_matrix(f);
    be32(f, 1920 << 16);
    be32(f, 1080 << 16);
    END(tkhd);
    BOX(mdia);
    BOX(mdhd);
    zeros(f, 12);
    be32(f, 1000);
    be32(f, duration);
    be32(f, 0x55c40000);
    END(mdhd);
    BOX(hdlr);
    zeros(f, 8);
    fwrite("vide", 1, 4, f);
    zeros(f, 12);
    fwrite("Video", 1, 6, f);
    END(hdlr);
    BOX(minf);
    BOX(vmhd);
    be32(f, 1);
    zeros(f, 8);
    END(vmhd);
    BOX(dinf);
    BOX(dref);
    be32(f, 0);
    be32(f, 1);
    be32(f, 12);
    fwrite("url ", 1, 4, f);
    be32(f, 1);
    END(dref);
    END(dinf);
    BOX(stbl);
    BOX(stsd);
    be32(f, 0);
    be32(f, 1);
    BOX(avc1);
    zeros(f, 7);
    fputc(1, f);
    zeros(f, 16);
    be32(f, (1920 << 16) | 1080);
    be32(f, 72 << 16);
    be32(f, 72 << 16);
    zeros(f, 5);
    fputc(1, f);
    zeros(f, 32);
    be32(f, 0x0018ffff);
    BOX(avcC);
    fputc(1, f);
    fwrite(m->sps + 1, 1, 3, f);
    fputc(255, f);
    fputc(225, f);
    fputc(0, f);
    fputc(m->nsps, f);
    fwrite(m->sps, 1, m->nsps, f);
    fputc(1, f);
    fputc(0, f);
    fputc(m->npps, f);
    fwrite(m->pps, 1, m->npps, f);
    END(avcC);
    END(avc1);
    END(stsd);
    BOX(stts);
    be32(f, 0);
    be32(f, n);
    for (unsigned i = 0; i < n; i++) {
        be32(f, 1);
        be32(f, i + 1 < n ? m->times[i + 1] - m->times[i] : 17);
    }
    END(stts);
    BOX(stss);
    be32(f, 0);
    be32(f, m->keys);
    for (unsigned i = 0; i < m->keys; i++)
        be32(f, m->sync[i]);
    END(stss);
    BOX(stsc);
    be32(f, 0);
    be32(f, 1);
    be32(f, 1);
    be32(f, n);
    be32(f, 1);
    END(stsc);
    BOX(stsz);
    zeros(f, 8);
    be32(f, n);
    for (unsigned i = 0; i < n; i++)
        be32(f, m->sizes[i]);
    END(stsz);
    BOX(stco);
    be32(f, 0);
    be32(f, 1);
    be32(f, MP4_FRONT + 8);
    END(stco);
    END(stbl);
    END(minf);
    END(mdia);
    END(trak);
    END(moov);
#undef BOX
#undef END
    long off = ftell(f);
    if (off < 0 || off > MP4_FRONT - 8)
        return -1;
    be32(f, MP4_FRONT - off);
    fwrite("free", 1, 4, f);
    return fflush(f) || ferror(f) ? -1 : 0;
}
#endif
