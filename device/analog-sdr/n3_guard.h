/* MIT. Symbol interposition for e3t_zv300 01.00.09.00 only. */
#include <stdint.h>
#include <string.h>
typedef struct {
    uint8_t enable, global, pre, pad;
    uint32_t alpha;
    uint8_t algorithm, order;
    uint8_t rest[14];
} ui_blend;
_Static_assert(sizeof(ui_blend) == 24, "GRAP0 blend");
static ui_blend ui_hidden(ui_blend stock) {
    stock.global = 1;
    stock.alpha = 0;
    return stock;
}
static int background_path(const void *param) {
    uint32_t words[2];
    if (!param)
        return 0;
    memcpy(words, param, sizeof words);
    return words[0] == 16 && words[1] == 1;
}
typedef void (*key_fn)(void *, void *, void *, void *);
typedef void (*touch_fn)(void *, void *, void *, void *, void *);
typedef int (*poll_fn)(void *, void *);
typedef int (*blend_fn)(void *, int8_t, ui_blend *);
typedef int (*panel_fn)(void *, const uint32_t *);
static key_fn stock_key;
static touch_fn stock_touch;
static poll_fn get_key, stock_param;
static int (*get_touch)(void *, void *, void *);
static blend_fn stock_blend;
static panel_fn stock_power, stock_brightness;
static _Atomic int active, seen_key, seen_touch;
static _Atomic unsigned keys, touches, queries, panels;

void EwBspKeyEventProcess(void *a, void *b, void *c, void *d) {
    seen_key = 1;
    if (!active) {
        if (stock_key)
            stock_key(a, b, c, d);
        return;
    }
    for (int i = 0; i < 64 && !get_key(b, c); i++)
        keys++;
}
void EwBspTouchEventProcess(void *a, void *b, void *c, void *d, void *e) {
    seen_touch = 1;
    if (!active) {
        if (stock_touch)
            stock_touch(a, b, c, d, e);
        return;
    }
    for (int i = 0; i < 64 && !get_touch(b, c, d); i++)
        touches++;
}
int media_recorder_get_param(void *handle, void *p) {
    if (active && handle && background_path(p)) {
        queries++;
        return -1;
    }
    return stock_param ? stock_param(handle, p) : -1;
}
int duss_hal_display_panel_set_power(void *h, const uint32_t *p) {
    if (active && p && p[0] == 0x1b && !p[2]) {
        panels++;
        return 0;
    }
    return stock_power ? stock_power(h, p) : -1;
}
int duss_hal_display_panel_set_brightness(void *h, const uint32_t *p) {
    if (active && p && p[0] == 0x1b) {
        panels++;
        return 0;
    }
    return stock_brightness ? stock_brightness(h, p) : -1;
}
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef N3_GUARD_TEST /* host builds (MinGW) lack these; Android has all three */
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif
#ifndef O_NONBLOCK
#define O_NONBLOCK 0
#endif
#endif
#ifndef N3_GUARD_ACK
#define N3_GUARD_ACK "/data/local/tmp/odji/analog-ack"
#endif
#define ACK N3_GUARD_ACK
#define LEASE "/data/local/tmp/odji/analog-on"

/* One tick is 50 ms while active. A lease that is missing, stale or owned
 * by another session must stay that way for GUARD_MISSES ticks before the
 * UI comes back, so one failed read cannot end a session. Losing the GRAP0
 * handle releases at once: without it nothing is hidden anyway. */
#define GUARD_MISSES 3u
enum { GUARD_KEEP, GUARD_RELEASE, GUARD_ACTIVATE };
static int guard_decide(int active, int want, int same_owner, int has_display, int ready,
                        unsigned *misses) {
    if (active) {
        if (!has_display)
            return GUARD_RELEASE;
        if (want && same_owner) {
            *misses = 0;
            return GUARD_KEEP;
        }
        return ++*misses >= GUARD_MISSES ? GUARD_RELEASE : GUARD_KEEP;
    }
    *misses = 0;
    return want && has_display && ready ? GUARD_ACTIVATE : GUARD_KEEP;
}

/* Remove the acknowledgement only if this process wrote it. A duplicate
 * dji_glasses, or one that never owned GRAP0, must not end another
 * process's session. */
static int guard_drop_ack(const char *owner) {
    char cur[96];
    int fd = open(ACK, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return 0;
    ssize_t n = read(fd, cur, sizeof cur);
    close(fd);
    if (n < 0 || (size_t)n != strlen(owner) || memcmp(cur, owner, (size_t)n))
        return 0;
    return !unlink(ACK);
}

/* An acknowledgement refreshed within the last 2 s belongs to a live
 * guard; a second guard must not claim the session alongside it. */
static int guard_ack_busy(void) {
    struct stat st;
    if (stat(ACK, &st))
        return 0;
    time_t age = time(NULL) - st.st_mtime;
    return age >= -1 && age <= 2;
}

#ifndef N3_GUARD_TEST
#include <pthread.h>
#include <sys/system_properties.h>
static pthread_mutex_t ui_lock = PTHREAD_MUTEX_INITIALIZER;
#else
#define pthread_mutex_lock(x) ((void)0)
#define pthread_mutex_unlock(x) ((void)0)
#endif
static void *display;
static ui_blend saved;
static int (*stock_release)(void *, int8_t);
static _Atomic int armed;
int duss_hal_display_plane_blending_set(void *h, int8_t plane, ui_blend *p) {
    if (!stock_blend)
        return -1;
    if (!armed || plane != 5 || !p)
        return stock_blend(h, plane, p);
    pthread_mutex_lock(&ui_lock);
    ui_blend copy = active ? ui_hidden(*p) : *p;
    int rc = stock_blend(h, plane, &copy);
    if (!rc) {
        display = h;
        saved = *p;
    }
    pthread_mutex_unlock(&ui_lock);
    return rc;
}
int duss_hal_display_release_plane(void *h, int8_t plane) {
    if (!stock_release)
        return -1;
    if (plane == 5) {
        pthread_mutex_lock(&ui_lock);
        if (h == display)
            display = NULL;
        pthread_mutex_unlock(&ui_lock);
    }
    return stock_release(h, plane);
}

#ifndef N3_GUARD_TEST
static int read_lease(char token[96]) {
    int fd = open(LEASE, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return 0;
    struct stat st;
    ssize_t n = read(fd, token, 95);
    int ok = n > 0 && n < 95 && !fstat(fd, &st) && S_ISREG(st.st_mode);
    close(fd);
    if (!ok)
        return 0;
    time_t age = time(NULL) - st.st_mtime;
    token[n] = '\0';
    return age >= 0 && age < 70 && access(PATH_NO_MENU, F_OK) != 0;
}

static void *guard_loop(void *unused) {
    (void)unused;
    char token[96], owner[96] = {0};
    unsigned tick = 0, misses = 0;
    while (1) {
        int want = read_lease(token);
        pthread_mutex_lock(&ui_lock);
        int ready = seen_key && seen_touch && saved.enable && saved.order == 2 && !guard_ack_busy();
        int step = guard_decide(active, want, want && !strcmp(owner, token), display != NULL, ready,
                                &misses);
        if (step == GUARD_RELEASE) {
            if (!display || !stock_blend(display, 5, &saved)) {
                active = 0;
                guard_drop_ack(owner);
                owner[0] = '\0';
                char msg[160];
                snprintf(msg, sizeof msg,
                         "Analog released (lease=%d display=%d): keys=%u touch=%u clip=%u panel=%u",
                         want, display != NULL, keys, touches, queries, panels);
                mlog(msg);
            }
        } else if (step == GUARD_ACTIVATE) {
            keys = touches = queries = panels = 0;
            ui_blend hidden = ui_hidden(saved);
            if (!stock_blend(display, 5, &hidden)) {
                strcpy(owner, token);
                active = 1;
                tick = 0;
            }
        }
        if (active && !(tick++ % 10)) {
            int fd = open(ACK ".tmp", O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600);
            if (fd >= 0) {
                ssize_t n = write(fd, owner, strlen(owner));
                close(fd);
                if (n == (ssize_t)strlen(owner))
                    rename(ACK ".tmp", ACK);
            }
        }
        pthread_mutex_unlock(&ui_lock);
        usleep(active ? 50000 : 100000);
    }
    return NULL;
}
static int guard_resolve(void) {
    stock_key = dlsym(RTLD_NEXT, "EwBspKeyEventProcess");
    stock_touch = dlsym(RTLD_NEXT, "EwBspTouchEventProcess");
    get_key = dlsym(RTLD_NEXT, "EwBspGetKeyCommand");
    get_touch = dlsym(RTLD_NEXT, "EwBspGetTouchEvent");
    stock_param = dlsym(RTLD_NEXT, "media_recorder_get_param");
    stock_blend = dlsym(RTLD_NEXT, "duss_hal_display_plane_blending_set");
    stock_release = dlsym(RTLD_NEXT, "duss_hal_display_release_plane");
    stock_power = dlsym(RTLD_NEXT, "duss_hal_display_panel_set_power");
    stock_brightness = dlsym(RTLD_NEXT, "duss_hal_display_panel_set_brightness");
    return stock_key && stock_touch && get_key && get_touch && stock_param && stock_blend &&
           stock_release && stock_power && stock_brightness;
}
static void guard_arm(void) {
    char model[PROP_VALUE_MAX], fw[PROP_VALUE_MAX];
    __system_property_get("ro.product.device", model);
    __system_property_get("dji.prop.external_version", fw);
    if (strcmp(model, "e3t_zv300") || strcmp(fw, "01.00.09.00"))
        return;
    pthread_t thread;
    if (!pthread_create(&thread, NULL, guard_loop, NULL)) {
        pthread_detach(thread);
        armed = 1;
        mlog("N3 guard ready");
    }
}
#endif
