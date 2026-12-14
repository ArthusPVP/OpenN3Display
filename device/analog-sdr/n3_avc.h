/* MIT. Isolated worker mode of n3_analog_disp. Every buffer has one owner.
 * Only this process waits on OMX and the filesystem. */
#include "n3_mp4.h"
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
static int avc_write(buffer *b) {
    size_t off = b->nOffset, len = b->nFilledLen, cap = b->nAllocLen;
    if (!len || !b->pBuffer || off > cap || len > cap - off || b->nTimeStamp < 0)
        return -1;
    size_t extra = (off + len + 3) & ~(size_t)3;
    if ((b->nFlags & OMX_BUFFERFLAG_EXTRADATA) &&
        (extra > cap || mp4_extra(&enc.movie, b->pBuffer + extra, cap - extra)))
        return -1;
    return mp4_nals(&enc.movie, b->pBuffer + off, len, b->nTimeStamp / 1000, 0);
}

static int space_for_sample(uint64_t blocks, uint64_t bytes) {
    return bytes && blocks >= ((260ULL << 20) + bytes - 1) / bytes;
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
    if (!bench) {
        DIR *list = fdopendir(dup(dir));
        if (!list) {
            close(dir);
            return NULL;
        }
        struct dirent *item;
        while ((item = readdir(list))) {
            const char *n = item->d_name;
            if (!strncasecmp(n, "DJI_", 4) && strspn(n + 4, "0123456789") == 4 && n[8] == '.') {
                int id = atoi(n + 4);
                if (id >= first)
                    first = id + 1;
            }
        }
        closedir(list);
    }
    int fd = -1;
    for (int i = first; i <= 9999; i++) {
        char name[32];
        snprintf(name, sizeof name, bench ? "N3_%04d.MP4" : "DJI_%04d.MP4", i);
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

static void avc_status(int active) {
    int fd = open(AVC_STATUS ".tmp", O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (fd < 0)
        return;
    int ok =
        dprintf(fd, "recording=%d\ndvr_frames=%u\ndvr_file=%s\n", active, enc.movie.count, enc.path);
    if (!close(fd) && ok > 0)
        rename(AVC_STATUS ".tmp", AVC_STATUS);
}

static int avc_render(buffer *b, sdr_shm3_t *s, unsigned seq, int wide, int osd) {
    static uint32_t canvas[CANVAS_W * CANVAS_H];
    if (!s) {
        render_synth_frame(canvas, seq);
        render_nv12(canvas, CANVAS_H, CANVAS_W, NULL, NULL, b->pBuffer);
        return 1;
    }
    unsigned slot = __atomic_load_n(&s->active_slot, __ATOMIC_ACQUIRE) % SHM3_NSLOTS;
    sdr_shm3_slot_t sl = s->slot[slot];
    if (s->magic != SDR_SHM3_MAGIC || sl.w != CANVAS_W || sl.stride != CANVAS_W || !sl.h ||
        sl.h > SHM3_MAX_H || (sl.fmt & SHM3_FMT_UI))
        return 0;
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
    } else {
        resample_shm3_to_640x360(s->pixels[slot], sl.w, sl.h, sl.stride, osd ? s->ovl : NULL, wide, 0,
                                 canvas);
        if (osd)
            draw_osd_banner(canvas, banner);
        render_nv12(canvas, CANVAS_H, CANVAS_W, NULL, NULL, b->pBuffer);
    }
    return __atomic_load_n(&s->slot[slot].gen, __ATOMIC_ACQUIRE) == sl.gen;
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
    sdr_shm3_t *s = NULL;
    if (!synth) {
        int fd = open(DEFAULT_SHM_PATH, O_RDONLY | O_NOFOLLOW);
        struct stat st;
        if (fd < 0 || fstat(fd, &st) || st.st_size < (off_t)sizeof *s)
            return 1;
        s = mmap(NULL, sizeof *s, PROT_READ, MAP_SHARED, fd, 0);
        close(fd);
        if (s == MAP_FAILED)
            return 1;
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
        p.format.video.xFramerate = 60 << 16;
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
    FILE *f = avc_open(internal);
    if (!f) {
        fprintf(stderr, "AVC storage unavailable\n");
        return 1;
    }
    struct stat original = {0};
    if (fstat(fileno(f), &original)) {
        fclose(f);
        return 1;
    }
    unsigned seq = 0, submitted = 0;
    uint64_t start = now_us(), last = start, drain = 0;
    int failed = mp4_begin(&enc.movie, f);
    while (!failed && !enc.error) {
        uint64_t now = now_us();
        if (!drain && (g_stop || (!synth && getppid() == 1) ||
                       (synth ? submitted >= 120 : access(AVC_REQUEST, F_OK) != 0) ||
                       submitted >= MP4_MAX || enc.movie.bytes >= (1u << 30)))
            drain = now;
        while (enc.head != enc.tail) {
            buffer *b = enc.queue[enc.head % 8];
            enc.head++;
            if (!avc_space(fileno(f))) {
                drain = now;
                break;
            }
            if (avc_write(b)) {
                failed = 1;
                break;
            }
            last = now;
            if (!synth && enc.movie.count % 30 == 1)
                avc_status(1);
            b->nFilledLen = 0;
            b->nFlags = 0;
            b->nOffset = 0;
            if (OMX_FillThisBuffer(h, b)) {
                failed = 1;
                break;
            }
        }
        if (failed || now - last > 2000000)
            break;
        if (drain) {
            if (enc.movie.count == submitted || now - drain > 500000)
                break;
            usleep(1000);
            continue;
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
        if (!avc_render(b, s, seq, wide, osd))
            continue;
        enc.ready[i] = 0;
        b->nFilledLen = b->nAllocLen;
        b->nOffset = 0;
        b->nFlags = OMX_BUFFERFLAG_ENDOFFRAME;
        b->nTimeStamp = now - start + 1000;
        if (OMX_EmptyThisBuffer(h, b)) {
            failed = 1;
            break;
        }
        submitted++;
    }
    struct rusage cpu;
    if (!getrusage(RUSAGE_SELF, &cpu))
        fprintf(stderr, "AVC wall_us=%llu cpu_us=%llu\n", (unsigned long long)(now_us() - start),
                (unsigned long long)((cpu.ru_utime.tv_sec + cpu.ru_stime.tv_sec) * 1000000ULL +
                                     cpu.ru_utime.tv_usec + cpu.ru_stime.tv_usec));
    int ok = !mp4_finish(&enc.movie);
    if (ok)
        ok = !ftruncate(fileno(f), MP4_FRONT + 8 + enc.movie.bytes);
    if (ok)
        ok = !fsync(fileno(f));
    if (fclose(f))
        ok = 0;
    if (!ok) {
        struct stat current;
        if (!lstat(enc.path, &current) && current.st_dev == original.st_dev &&
            current.st_ino == original.st_ino)
            unlink(enc.path);
    } else if (!synth)
        avc_status(0);
    fprintf(stderr, "AVC %s submitted=%u frames=%u saved=%d failed=%d error=%x\n", enc.path, submitted,
            enc.movie.count, ok, failed, enc.error);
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
    return ok ? 0 : 1;
}

#endif
