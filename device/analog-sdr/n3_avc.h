/* SPDX-License-Identifier: MIT */
/* MIT. Isolated worker mode of n3_analog_disp. Every buffer has one owner.
 * Only this process waits on OMX and the filesystem. */
#include "n3_mp4.h"
#ifndef SHM3_FMT_FIELD /* host tests: n3_analog_disp.c defines the SHM types itself */
#define SHM3_FMT_FIELD 1u
#endif
#include <OMX_Component.h>
#ifndef N3_AVC_TEST
#include <dirent.h>
#include <spawn.h>
#include <stdatomic.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/statfs.h>
#include <sys/wait.h>
#endif
#define DVR_DIR "/data/local/tmp/odji/"
#define AVC_REQUEST DVR_DIR "avc.request"
#define AVC_STATUS DVR_DIR "avc.status"
#define SD_ROOT "/mnt/media_rw/sdcard0"
#define SD_FOLDER SD_ROOT "/DCIM/100MEDIA"
#define BENCH_FOLDER DVR_DIR "dvr"

typedef OMX_BUFFERHEADERTYPE buffer;
static struct {
    _Atomic unsigned error, state, ready[4], head, tail;
    buffer *in[4], *out[6], *queue[8];
    n3_mp4 movie;
    char path[160];
} enc;

static OMX_ERRORTYPE avc_event(void *h, void *a, OMX_EVENTTYPE e, OMX_U32 cmd, OMX_U32 data, void *d) {
    (void)h;
    (void)a;
    (void)d;
    if (e == OMX_EventCmdComplete && cmd == OMX_CommandStateSet)
        enc.state = data;
    if (e == OMX_EventError)
        enc.error = cmd ? cmd : 1;
    return OMX_ErrorNone;
}
static OMX_ERRORTYPE avc_empty(void *h, void *a, buffer *b) {
    (void)h;
    (void)a;
    for (int i = 0; i < 4; i++)
        if (b == enc.in[i])
            enc.ready[i] = 1;
    return OMX_ErrorNone;
}
static OMX_ERRORTYPE avc_fill(void *h, void *a, buffer *b) {
    (void)h;
    (void)a;
    unsigned t = enc.tail;
    if (t - enc.head >= 8) {
        enc.error = 1;
        return OMX_ErrorNone;
    }
    enc.queue[t % 8] = b;
    enc.tail = t + 1;
    return OMX_ErrorNone;
}
/* Encoder timestamps are microseconds on the capture clock; the file uses 90 kHz. */
static uint32_t avc_ticks(int64_t us) {
    return (uint32_t)((uint64_t)us * 9u / 100u);
}
/* 0 written, MP4_SKIP dropped while a new segment waits for its IDR, -1 error. */
static int avc_write(buffer *b) {
    size_t off = b->nOffset, len = b->nFilledLen, cap = b->nAllocLen;
    if (!len || !b->pBuffer || off > cap || len > cap - off || b->nTimeStamp < 0)
        return -1;
    size_t extra = (off + len + 3) & ~(size_t)3;
    if ((b->nFlags & OMX_BUFFERFLAG_EXTRADATA) &&
        (extra > cap || mp4_extra(&enc.movie, b->pBuffer + extra, cap - extra)))
        return -1;
    return mp4_nals(&enc.movie, b->pBuffer + off, len, avc_ticks(b->nTimeStamp), 0);
}

static int space_for_sample(uint64_t blocks, uint64_t bytes) {
    return bytes && blocks >= ((260ULL << 20) + bytes - 1) / bytes;
}

/* ---- Recording policy (audit P0-10 / P1-8), host-tested ---- */
#define AVC_CHECKPOINT_US 3000000ULL /* moov rewrite: at most 3 s of a clip lost to a cut */
#define AVC_STALL_US 5000000ULL      /* frames in the encoder and no output: encoder hung */
#define AVC_KEY_WAIT_US 10000000ULL  /* new segment with no IDR: give up */
#define AVC_ROLL_FRAMES (MP4_MAX - 1200u)
#define AVC_ROLL_BYTES (MP4_BYTES_MAX - (64u << 20))
/* PAL 50 / NTSC 59.94 output rate from the published frame size. */
typedef struct {
    uint32_t q16, ticks;
} avc_rate;
static avc_rate avc_frame_rate(unsigned h, unsigned fmt) {
    unsigned lines = (fmt & SHM3_FMT_FIELD) ? 2 * h : h;
    if (lines >= 540)
        return (avc_rate){50u << 16, MP4_TIMESCALE / 50u};
    return (avc_rate){3928227u /* 59.94 * 65536 */, 1502u};
}
/* Capture time of a frame, kept strictly increasing by at least 1 ms so a
 * repeated or reordered daemon timestamp never makes the MP4 invalid. */
static uint64_t avc_capture_us(uint64_t ts_us, uint64_t last_us) {
    return ts_us > last_us + 1000u ? ts_us : last_us + 1000u;
}
/* 0 keep going, 1 start the next file at this IDR, 2 the file is full: start
 * the next one now (it drops frames until the next IDR). */
static int avc_roll_due(const n3_mp4 *m, int key, size_t next_bytes) {
    if (!m->count)
        return 0;
    if (m->count >= MP4_MAX || m->bytes + next_bytes + 8192u > MP4_BYTES_MAX)
        return 2;
    return key && (m->count >= AVC_ROLL_FRAMES || m->bytes >= AVC_ROLL_BYTES);
}
/* A capture gap (scan, retune, radio recovery) produces no input and must not
 * end the clip; only frames stuck inside the encoder do. */
static int avc_stalled(unsigned pending, uint64_t now, uint64_t last_out) {
    return pending && now - last_out > AVC_STALL_US;
}
/* Keep every clip with at least one sample: its last checkpoint plays. */
static int avc_keep(unsigned count) {
    return count > 0;
}
/* Left by an earlier recorder and safe to delete: our own layout with no moov
 * (no checkpoint was ever written), or an empty bench file. head is the first
 * 36 bytes (n of them read). Never DJI's own clips: those have other headers. */
static int avc_orphan(const uint8_t *head, size_t n, uint64_t size, int bench) {
    static const uint8_t ours[28] = {0, 0, 0, 28, 'f', 't', 'y', 'p', 'i', 's', 'o', 'm', 0, 0, 2, 0,
                                     'i', 's', 'o', 'm', 'a', 'v', 'c', '1', 'm', 'p', '4', '1'};
    if (!size)
        return bench;
    if (n < 36 || memcmp(head, ours, sizeof ours) || memcmp(head + 32, "free", 4))
        return 0;
    return mp4_be(head + 28) == MP4_FRONT - 28; /* selector still spans the front */
}
#ifndef N3_AVC_TEST
static int avc_wait(unsigned state) {
    for (int i = 0; i < 1200 && !enc.error; i++) {
        if (enc.state == state)
            return 0;
        usleep(1000);
    }
    fprintf(stderr, "AVC state %u failed: %x\n", state, enc.error);
    return -1;
}
static int avc_space(int fd) {
    struct statfs s;
    return !fstatfs(fd, &s) && s.f_bsize > 0 && space_for_sample(s.f_bavail, s.f_bsize);
}
static FILE *avc_open(int bench) {
    const char *folder = bench ? BENCH_FOLDER : SD_FOLDER;
    struct stat root, parent;
    if (!bench &&
        (stat(SD_ROOT, &root) || stat("/mnt/media_rw", &parent) || root.st_dev == parent.st_dev))
        return NULL;
    if (!bench)
        mkdir(SD_ROOT "/DCIM", 0770);
    mkdir(folder, 0770);
    int dir = open(folder, O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (dir < 0)
        return NULL;
    if (!avc_space(dir) || fstat(dir, &parent) || (!bench && root.st_dev != parent.st_dev)) {
        close(dir);
        return NULL;
    }
    int first = 1;
    DIR *list = fdopendir(dup(dir));
    if (!list) {
        close(dir);
        return NULL;
    }
    struct dirent *item;
    const char *prefix = bench ? "N3_" : "DJI_";
    size_t plen = strlen(prefix);
    while ((item = readdir(list))) {
        const char *n = item->d_name;
        if (strncasecmp(n, prefix, plen) || strspn(n + plen, "0123456789") != 4 || n[plen + 4] != '.')
            continue;
        /* Orphans of an earlier crash (no moov ever written) are removed so they
         * cannot hold free space under the reserve; anything recoverable stays. */
        struct stat st;
        if (!strcasecmp(n + plen + 4, ".MP4") && !fstatat(dir, n, &st, AT_SYMLINK_NOFOLLOW) &&
            S_ISREG(st.st_mode) && time(NULL) - st.st_mtime > 30) {
            uint8_t head[36];
            ssize_t got = 0;
            int fd = openat(dir, n, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
            if (fd >= 0) {
                got = pread(fd, head, sizeof head, 0);
                close(fd);
            }
            if (fd >= 0 && got >= 0 && avc_orphan(head, (size_t)got, (uint64_t)st.st_size, bench) &&
                !unlinkat(dir, n, 0)) {
                fprintf(stderr, "AVC removed orphan %s\n", n);
                continue;
            }
        }
        int id = atoi(n + plen);
        if (id >= first)
            first = id + 1;
    }
    closedir(list);
    int fd = -1;
    for (int i = first; i <= 9999; i++) {
        char name[32];
        snprintf(name, sizeof name, "%s%04d.MP4", prefix, i);
        fd = openat(dir, name, O_CREAT | O_WRONLY | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd >= 0) {
            snprintf(enc.path, sizeof enc.path, "%s/%s", folder, name);
            break;
        }
        if (errno != EEXIST)
            break;
    }
    close(dir);
    if (fd < 0)
        return NULL;
    FILE *f = fdopen(fd, "wb");
    if (!f) {
        close(fd);
        unlink(enc.path);
    }
    return f;
}

/* Heartbeat for the renderer's watchdog (n3_dvr.h): rewritten at least once a
 * second while the worker runs, capture gap or not. state is one of
 * recording, rollover, saved, stopped, error:<what>. */
static unsigned avc_segment;
static void avc_status(int active, const char *state) {
    int fd = open(AVC_STATUS ".tmp", O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (fd < 0)
        return;
    int ok = dprintf(fd, "recording=%d\ndvr_frames=%u\ndvr_file=%s\nsegment=%u\nstate=%s\n", active,
                     enc.movie.count, enc.path, avc_segment, state);
    if (!close(fd) && ok > 0)
        rename(AVC_STATUS ".tmp", AVC_STATUS);
}

static int avc_render(buffer *b, sdr_shm3_t *s, unsigned seq, int wide, int osd, uint64_t *ts_us) {
    static uint32_t canvas[CANVAS_W * CANVAS_H];
    if (!s) {
        render_synth_frame(canvas, seq);
        render_nv12(canvas, CANVAS_H, CANVAS_W, NULL, NULL, b->pBuffer);
        *ts_us = now_us();
        return 1;
    }
    unsigned slot = __atomic_load_n(&s->active_slot, __ATOMIC_ACQUIRE) % SHM3_NSLOTS;
    sdr_shm3_slot_t sl = s->slot[slot];
    if (s->magic != SDR_SHM3_MAGIC || sl.w != CANVAS_W || sl.stride != CANVAS_W || !sl.h ||
        sl.h > SHM3_MAX_H || (sl.fmt & SHM3_FMT_UI))
        return 0;
    /* The daemon's publish time of this frame, not the time this worker got to it. */
    *ts_us = sl.ts_us ? sl.ts_us : now_us();
    char banner[64];
    if (osd)
        snprintf(banner, sizeof banner, "ANALOG  %uMHZ  RSSI %dDB", s->freq_mhz, s->signal_db);
    if (sl.fmt & SHM3_FMT_YUV) {
        yuv_overlay ov = {.canvas = canvas};
        if (osd) {
            memcpy(canvas, s->ovl, sizeof s->ovl);
            memset(canvas + (CANVAS_H - 23) * CANVAS_W, 0, 15 * CANVAS_W * sizeof *canvas);
            draw_osd_banner(canvas, banner);
            ov.rect[ov.count++] =
                (overlay_rect){CANVAS_H - 23, CANVAS_H - 8, 10, 26 + 6 * strlen(banner)};
            ov.rect[ov.count++] = (overlay_rect){0, SHM3_OVL_H, 0, SHM3_OVL_W};
        }
        render_yuv_finish(s->pixels[slot], sl.h, sl.stride, sl.fmt, wide, b->pBuffer, &ov, 0, 1);
    } else if (wide) {
        /* QUALITY (ARGB) 16:9: scale the native 480/576 lines straight to 1080 like the live
         * picture does, not through the 640x360 canvas (audit P1-2: 360-line recordings). */
        render_nv12(s->pixels[slot], sl.h, sl.stride, osd ? s->ovl : NULL, osd ? banner : NULL, b->pBuffer);
    } else {
        /* 4:3 pillarbox: same 640x360 canvas as the live 4:3 QUALITY picture. */
        resample_shm3_to_640x360(s->pixels[slot], sl.w, sl.h, sl.stride, osd ? s->ovl : NULL, wide, 0,
                                 canvas);
        if (osd)
            draw_osd_banner(canvas, banner);
        render_nv12(canvas, CANVAS_H, CANVAS_W, NULL, NULL, b->pBuffer);
    }
    return __atomic_load_n(&s->slot[slot].gen, __ATOMIC_ACQUIRE) == sl.gen;
}
/* The daemon re-creates the SHM file on a restart; follow the new inode so a
 * recording survives a radio recovery instead of reading a dead mapping. */
static sdr_shm3_t *avc_map(sdr_shm3_t *old, ino_t *ino) {
    int fd = open(DEFAULT_SHM_PATH, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    struct stat st;
    if (fd < 0)
        return old;
    if (fstat(fd, &st) || st.st_size < (off_t)sizeof *old || (old && st.st_ino == *ino)) {
        close(fd);
        return old;
    }
    sdr_shm3_t *s = mmap(NULL, sizeof *s, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (s == MAP_FAILED)
        return old;
    if (old)
        munmap(old, sizeof *old);
    *ino = st.st_ino;
    return s;
}
/* Finalise or keep the current file. Returns 1 when it holds a playable clip. */
static int avc_close(FILE *f, const struct stat *original) {
    int ok = enc.movie.count && !mp4_finish(&enc.movie);
    if (ok)
        ok = !ftruncate(fileno(f), MP4_FRONT + 8 + enc.movie.bytes);
    if (ok)
        ok = !fsync(fileno(f));
    if (fclose(f))
        ok = 0;
    if (avc_keep(enc.movie.count))
        return 1; /* not finalised: its last checkpoint still plays */
    struct stat current;
    if (!lstat(enc.path, &current) && current.st_dev == original->st_dev &&
        current.st_ino == original->st_ino)
        unlink(enc.path);
    return ok;
}
static FILE *avc_start_file(int internal, struct stat *original, int next) {
    FILE *f = avc_open(internal);
    if (!f)
        return NULL;
    if (fstat(fileno(f), original) || (next ? mp4_next(&enc.movie, f) : mp4_begin(&enc.movie, f))) {
        fclose(f);
        unlink(enc.path);
        return NULL;
    }
    return f;
}
/* Best effort. The N3 encoder answers OMX_ErrorNotImplemented (bench 2026-12-14) and
 * keeps its own IDR every 30 frames, which is what rollover actually waits for. */
static void avc_request_idr(void *h) {
    OMX_CONFIG_INTRAREFRESHVOPTYPE idr = {.nSize = sizeof idr, .nVersion.nVersion = 1, .nPortIndex = 1,
                                          .IntraRefreshVOP = OMX_TRUE};
    if (OMX_SetConfig(h, OMX_IndexConfigVideoIntraVOPRefresh, &idr))
        fprintf(stderr, "AVC IDR request not supported; rolling over at the next IDR\n");
}
static int avc_run(int synth, int wide, int osd, int allow_internal) {
    prctl(PR_SET_NAME, "n3_avc", 0, 0, 0);
    signal(SIGTERM, on_sig);
    signal(SIGINT, on_sig);
    /* posix_spawn inherits VIDEO0 FIFO priority and CPU affinity. */
    struct sched_param normal = {0};
    cpu_set_t allowed;
    CPU_ZERO(&allowed);
    for (int i = 1; i <= 3; ++i)
        CPU_SET(i, &allowed);
    if (sched_setscheduler(0, SCHED_OTHER, &normal) || sched_setaffinity(0, sizeof allowed, &allowed) ||
        setpriority(PRIO_PROCESS, 0, 8))
        return 1;
    /* Scaling one 1080p frame on this thread alone kept up with 41 of 59.94 fps
     * next to the live pipeline (bench, 2026-12-14). Split it like the live
     * renderer does; the helpers inherit the background priority set above. */
    render_background = 1;
    yuv_geom[0].vlinear = yuv_geom[1].vlinear = 1;
    render_helpers_start();
    sdr_shm3_t *s = NULL;
    ino_t shm_ino = 0;
    avc_rate rate = {60u << 16, MP4_TIMESCALE / 60u};
    if (!synth) {
        if (!(s = avc_map(NULL, &shm_ino)))
            return 1;
        unsigned slot = __atomic_load_n(&s->active_slot, __ATOMIC_ACQUIRE) % SHM3_NSLOTS;
        rate = avc_frame_rate(s->slot[slot].h, s->slot[slot].fmt);
    }
    void *hal = dlopen("libduml_hal.so", RTLD_NOW | RTLD_GLOBAL);
    void *core = dlopen("libOmxCore.so", RTLD_NOW);
    if (!hal || !core)
        return 1;
    fn_hal_init_t hal_init = dlsym(hal, "duss_hal_initialize");
    static duss_hal_dev_desc_t devices[1];
    __typeof__(&OMX_Init) init = dlsym(core, "OMX_Init");
    __typeof__(&OMX_Deinit) deinit = dlsym(core, "OMX_Deinit");
    __typeof__(&OMX_GetHandle) get = dlsym(core, "OMX_GetHandle");
    __typeof__(&OMX_FreeHandle) release = dlsym(core, "OMX_FreeHandle");
    OMX_CALLBACKTYPE cb = {avc_event, avc_empty, avc_fill};
    void *h = NULL;
    if (!hal_init || !init || !get || !release || !deinit || hal_init(devices) || init() ||
        get(&h, "OMX.dji.video_encoder.avc.vc8000e", NULL, &cb))
        return 1;
    _Static_assert(sizeof(OMX_PARAM_PORTDEFINITIONTYPE) == 112, "N3 OMX ABI");
    for (unsigned i = 0; i < 2; i++) {
        OMX_PARAM_PORTDEFINITIONTYPE p = {.nSize = sizeof p, .nVersion.nVersion = 1, .nPortIndex = i};
        if (OMX_GetParameter(h, OMX_IndexParamPortDefinition, &p))
            return 1;
        unsigned count = i ? 6 : 4;
        p.nBufferCountActual = count;
        p.format.video.nBitrate = 3000000;
        p.format.video.xFramerate = rate.q16; /* PAL 50, NTSC 59.94 (audit P1-8) */
        if (OMX_SetParameter(h, OMX_IndexParamPortDefinition, &p) ||
            OMX_GetParameter(h, OMX_IndexParamPortDefinition, &p))
            return 1;
        OMX_VIDEO_PORTDEFINITIONTYPE v = p.format.video;
        if (p.nBufferCountActual != count || p.eDir != i || v.nFrameWidth != DISP_W ||
            v.nFrameHeight != DISP_H ||
            (i ? v.eCompressionFormat != OMX_VIDEO_CodingAVC
               : (v.eColorFormat != OMX_COLOR_FormatYUV420SemiPlanar || v.nStride != DISP_STRIDE ||
                  v.nSliceHeight != DISP_H)))
            return 1;
        for (unsigned j = 0; j < count; j++) {
            buffer **b = i ? &enc.out[j] : &enc.in[j];
            if (OMX_AllocateBuffer(h, b, i, NULL, p.nBufferSize) || !*b || !(*b)->pBuffer ||
                (!i && (*b)->nAllocLen < DISP_STRIDE * DISP_H * 3 / 2))
                return 1;
            if (!i)
                enc.ready[j] = 1;
        }
    }
    if (OMX_SendCommand(h, OMX_CommandStateSet, OMX_StateIdle, NULL) || avc_wait(OMX_StateIdle) ||
        OMX_SendCommand(h, OMX_CommandStateSet, OMX_StateExecuting, NULL) ||
        avc_wait(OMX_StateExecuting))
        return 1;
    for (int i = 0; i < 6; i++)
        if (OMX_FillThisBuffer(h, enc.out[i]))
            return 1;
    /* Only explicit host MP4 requests may record internally without a mounted SD. */
    int internal = synth || (allow_internal && access(SD_ROOT, F_OK) && errno == ENOENT);
    struct stat original = {0};
    FILE *f = avc_start_file(internal, &original, 0);
    if (!f) {
        fprintf(stderr, "AVC storage unavailable\n");
        avc_status(0, "error:storage");
        return 1;
    }
    enc.movie.frame_ticks = rate.ticks;
    if (!synth)
        avc_status(1, "recording");
    const char *why = "saved";
    unsigned seq = 0, submitted = 0, outputs = 0, idr_asked = 0;
    uint64_t start = now_us(), last_out = start, drain = 0, next_status = start, next_ckpt = start,
             next_map = start + 1000000, key_wait = 0, first_us = 0, last_us = 0;
    int failed = 0;
    while (!failed && !enc.error) {
        uint64_t now = now_us();
        if (!drain && (g_stop || (!synth && getppid() == 1) ||
                       (synth ? submitted >= 120 : access(AVC_REQUEST, F_OK) != 0)))
            drain = now, why = "saved";
        while (enc.head != enc.tail) {
            buffer *b = enc.queue[enc.head % 8];
            enc.head++;
            outputs++;
            last_out = now;
            if (!avc_space(fileno(f))) {
                drain = now, why = "error:storage full";
                break;
            }
            int key = b->nFilledLen && b->pBuffer &&
                      mp4_is_key(b->pBuffer + b->nOffset, b->nFilledLen);
            int roll = avc_roll_due(&enc.movie, key, b->nFilledLen);
            if (roll && !idr_asked) {
                avc_request_idr(h);
                idr_asked = 1;
            } else if (!roll && !idr_asked && enc.movie.count >= AVC_ROLL_FRAMES - 600) {
                avc_request_idr(h); /* so the IDR the rollover waits for comes soon */
                idr_asked = 1;
            }
            if (roll) {
                /* Cap reached: close this file and continue in the next one. */
                avc_close(f, &original);
                avc_segment++;
                if (!(f = avc_start_file(internal, &original, 1))) {
                    failed = 1, why = "error:next file";
                    break;
                }
                idr_asked = 0;
                key_wait = key ? 0 : now;
                if (!key)
                    avc_request_idr(h); /* hard cap mid-GOP: the new file starts at the next IDR */
                avc_status(1, "rollover");
                next_ckpt = now;
                fprintf(stderr, "AVC rollover to %s\n", enc.path);
            }
            int rc = avc_write(b);
            if (rc < 0) {
                failed = 1, why = "error:write";
                break;
            }
            if (rc == MP4_SKIP && !key_wait)
                key_wait = now;
            if (rc == MP4_SKIP && now - key_wait > AVC_KEY_WAIT_US) {
                failed = 1, why = "error:no IDR";
                break;
            }
            if (rc == 0)
                key_wait = 0;
            b->nFilledLen = 0;
            b->nFlags = 0;
            b->nOffset = 0;
            if (OMX_FillThisBuffer(h, b)) {
                failed = 1, why = "error:encoder";
                break;
            }
        }
        if (failed)
            break;
        /* First sample at once, then every 3 s: what a power cut can lose. */
        if (enc.movie.count > enc.movie.saved && (enc.movie.saved == 0 || now >= next_ckpt)) {
            if (mp4_checkpoint(&enc.movie)) {
                failed = 1, why = "error:write";
                break;
            }
            next_ckpt = now + AVC_CHECKPOINT_US;
        }
        if (!synth && now >= next_status) {
            avc_status(1, "recording");
            next_status = now + 1000000;
        }
        /* outputs can run ahead by a codec-config buffer: never let pending wrap. */
        if (avc_stalled(submitted > outputs ? submitted - outputs : 0, now, last_out)) {
            failed = 1, why = "error:encoder stalled";
            break;
        }
        if (drain) {
            if (outputs >= submitted || now - drain > 500000)
                break;
            usleep(1000);
            continue;
        }
        if (s && now >= next_map) {
            s = avc_map(s, &shm_ino);
            next_map = now + 1000000;
        }
        unsigned next = s ? __atomic_load_n(&s->commit_seq, __ATOMIC_ACQUIRE) : seq + 1;
        if (next == seq || (synth && now - start < submitted * 16667ULL)) {
            usleep(1000);
            continue;
        }
        int i = 0;
        while (i < 4 && !enc.ready[i])
            i++;
        if (i == 4) {
            usleep(1000);
            continue;
        }
        seq = next;
        buffer *b = enc.in[i];
        uint64_t ts = 0;
        if (!avc_render(b, s, seq, wide, osd, &ts))
            continue;
        if (!first_us)
            first_us = last_us = ts - 1000;
        last_us = avc_capture_us(ts, last_us);
        enc.ready[i] = 0;
        b->nFilledLen = b->nAllocLen;
        b->nOffset = 0;
        b->nFlags = OMX_BUFFERFLAG_ENDOFFRAME;
        b->nTimeStamp = (OMX_TICKS)(last_us - first_us);
        if (OMX_EmptyThisBuffer(h, b)) {
            failed = 1, why = "error:encoder";
            break;
        }
        if (submitted == outputs)
            last_out = now; /* the stall clock starts with the first frame in flight */
        submitted++;
    }
    if (enc.error && !failed)
        failed = 1, why = "error:encoder";
    struct rusage cpu;
    if (!getrusage(RUSAGE_SELF, &cpu))
        fprintf(stderr, "AVC wall_us=%llu cpu_us=%llu\n", (unsigned long long)(now_us() - start),
                (unsigned long long)((cpu.ru_utime.tv_sec + cpu.ru_stime.tv_sec) * 1000000ULL +
                                     cpu.ru_utime.tv_usec + cpu.ru_stime.tv_usec));
    int kept = f ? avc_close(f, &original) : 0;
    const char *state = !strncmp(why, "error", 5) ? why : kept ? "saved" : "stopped";
    if (!synth)
        avc_status(0, state);
    fprintf(stderr, "AVC %s submitted=%u frames=%u segments=%u kept=%d state=%s error=%x\n", enc.path,
            submitted, enc.movie.count, avc_segment + 1, kept, state, enc.error);
    if (!OMX_SendCommand(h, OMX_CommandStateSet, OMX_StateIdle, NULL) && !avc_wait(OMX_StateIdle) &&
        !OMX_SendCommand(h, OMX_CommandStateSet, OMX_StateLoaded, NULL)) {
        for (int i = 0; i < 4; i++)
            OMX_FreeBuffer(h, 0, enc.in[i]);
        for (int i = 0; i < 6; i++)
            OMX_FreeBuffer(h, 1, enc.out[i]);
        if (!avc_wait(OMX_StateLoaded)) {
            release(h);
            deinit();
        }
    }
    return failed ? 1 : 0;
}

#endif
