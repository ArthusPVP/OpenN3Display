/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Settings > Look and sound: the home screen picture, the menu colours and the button
 * sounds of DJI's UI.
 * Symbol interposition for e3t_zv300 01.00.09.00 only; include after n3_guard.h.
 *
 * Picture: dji_glasses asks for every external picture through image_loader_request(loader, id,
 * request). request is 288 bytes and starts with the path. For the home screen's file the loader
 * gets a copy with our path, so DJI's picture is never written.
 *
 * Menu background: a panel is one of four near-black pictures in the UI library. Each is copied
 * once, and the copy is painted and put in its place in memory. DJI's picture stays loaded.
 *
 * Highlight: the menus' rows and focus frames are built with #ffcc00 and hand it to a few OnSetColor
 * functions of the UI library. Calls from or for its DuThemedControls classes get our colour.
 * Everything else that is yellow, such as warnings and no-fly hints, stays yellow.
 *
 * Sounds: the UI plays its sounds through buzzer_play(id, "15-MoveFocus.wav", sync, repeat). Only
 * the names in k_wavs are replaced. Warnings, recording and anything unknown go to DJI's player,
 * and the battery and link warnings inside libapp_util.so never come through here at all. */
#ifndef N3_LOOK_H
#define N3_LOOK_H
#include <sys/stat.h>
#include <time.h>
#include "n3_accent.h"

static _Atomic int look_on; /* set by look_arm(); until then every call goes straight to DJI */

/* ---- home screen picture ---- */

enum { PICTURE_DJI, PICTURE_AURORA, PICTURE_STARS, PICTURE_CONTOURS, PICTURE_MINE, PICTURES };
static const char *const k_pictures[PICTURES] = {
    NULL, LOOK_HOME "bg_aurora.jpg", LOOK_HOME "bg_stars.jpg", LOOK_HOME "bg_contours.jpg", LOOK_HOME "bg_mine.jpg",
};

/* A baseline 1920x1080 colour JPEG, like DJI's own. Anything else could upset the hardware
 * decoder at every start of the UI, so it is not handed over. */
static int picture_ok(const char *path)
{
    unsigned char b[8192];
    struct stat st;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return 0;
    int n = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size <= 8 << 20 ? (int)read(fd, b, sizeof b) : 0;
    close(fd);
    if (n < 4 || b[0] != 0xff || b[1] != 0xd8) return 0;
    for (int i = 2; i + 10 <= n && b[i] == 0xff; i += 2 + (b[i + 2] << 8 | b[i + 3])) {
        if (b[i + 1] == 0xc0)
            return (b[i + 5] << 8 | b[i + 6]) == 1080 && (b[i + 7] << 8 | b[i + 8]) == 1920 && b[i + 9] == 3;
        if (b[i + 1] == 0xda || (b[i + 1] >= 0xc1 && b[i + 1] <= 0xcf && b[i + 1] != 0xc4)) return 0;
    }
    return 0;
}

static int picture_choice(void)
{
    int n = conf_get_int(PATH_LOOK_CONF, "picture", PICTURE_DJI);
    return n > PICTURE_DJI && n < PICTURES ? n : PICTURE_DJI;
}

#define REQUEST_SIZE 288
#define REQUEST_PATH 256
typedef int (*picture_fn)(void *, unsigned, void *);
static picture_fn stock_picture;

int image_loader_request(void *loader, unsigned id, void *request)
{
    picture_fn next = GUARD_NEXT(stock_picture, "image_loader_request");
    if (!next) return -1;
    if (look_on && request && (!strcmp(request, "/etc/extern_bitmap/background_disconnect_bright.jpg") ||
                               !strcmp(request, "/system/etc/extern_bitmap/background_disconnect_bright.jpg"))) {
        const char *mine = k_pictures[picture_choice()];
        if (mine && picture_ok(mine)) {
            _Alignas(8) char copy[REQUEST_SIZE];
            memcpy(copy, request, sizeof copy);
            memset(copy, 0, REQUEST_PATH);
            strcpy(copy, mine);
            return next(loader, id, copy);
        }
    }
    return next(loader, id, request);
}

/* ---- highlight colour ---- */

#define DJI_ACCENT 0xff00ccffu /* #ffcc00, opaque, as the UI passes it: red in the lowest byte */
static _Atomic uint32_t look_accent = DJI_ACCENT;
static int look_panel = -1; /* panel_rgb() of what is shown now */
#ifndef look_name_of
#define look_name_of(at) __extension__({ Dl_info i_; dladdr(at, &i_) && i_.dli_sname ? i_.dli_sname : ""; })
#endif

enum { CLASS_OTHER, CLASS_MENU, CLASS_MENU_ICON };

/* Which kind of class `at`, code or a class table, belongs to. Looking up a name is slow and
 * there are under 100 such places, so each answer is kept. UI thread only, like the setters. */
static int menu_class(const void *at)
{
    static struct { const void *at; int kind; } seen[256];
    unsigned i = (unsigned)((uintptr_t)at >> 2) % 256, tries = 0;
    for (; tries < 256 && seen[i].at; tries++, i = (i + 1) % 256)
        if (seen[i].at == at) return seen[i].kind;
    const char *name = look_name_of(at);
    int kind = strstr(name, "DuThemedControlsIconTextMenuItem") ? CLASS_MENU_ICON
             : strstr(name, "DuThemedControls") ? CLASS_MENU : CLASS_OTHER;
    if (tries < 256) seen[i].at = at, seen[i].kind = kind;
    return kind;
}

/* While a row is built the call comes from its class. Later it can come by way of a tail call, but
 * by then the element has its owner, the row (Core::View.Owner at 48; the class table is first). */
static uint32_t accent_for(void *view, uint32_t color, const void *from)
{
    uint32_t mine = look_accent;
    if (!look_on || color != DJI_ACCENT || mine == DJI_ACCENT) return color;
    void **owner = *(void ***)((char *)view + 48);
    return menu_class(from) != CLASS_OTHER || (owner && menu_class(*owner) != CLASS_OTHER) ? mine : color;
}

typedef void (*color_fn)(void *, uint32_t);
#define ACCENT_SETTER(name)                                                        \
    __attribute__((noinline)) void name(void *view, uint32_t color)                                          \
    {                                                                              \
        static color_fn stock;                                                     \
        color_fn next = GUARD_NEXT(stock, #name);                                  \
        if (next) next(view, accent_for(view, color, __builtin_return_address(0))); \
    }
ACCENT_SETTER(ViewsText_OnSetColor)
ACCENT_SETTER(ViewsBorder_OnSetColor)
ACCENT_SETTER(ViewsRectangle_OnSetColor)
ACCENT_SETTER(MxViewBackgroundProxy_OnSetColor)
ACCENT_SETTER(MxViewBorderProxy_OnSetColor)
ACCENT_SETTER(MxBindableSelectorLabel_OnSetColor)

/* The main menu's icons are pictures: 0 white, 1 yellow (selected), 2 grey. In another colour the
 * selected one is the white picture, tinted. */
__attribute__((noinline)) void ViewsImage_OnSetFrameNumber(void *view, int frame)
{
    static void (*stock)(void *, int);
    static color_fn stock_tint;
    static int tinted; /* until the first other colour, every icon is left alone */
    void (*next)(void *, int) = GUARD_NEXT(stock, "ViewsImage_OnSetFrameNumber");
    uint32_t mine = look_accent;
    if (look_on && (tinted || mine != DJI_ACCENT) && menu_class(__builtin_return_address(0)) == CLASS_MENU_ICON) {
        color_fn tint = GUARD_NEXT(stock_tint, "ViewsImage_OnSetColor");
        int swap = tint && frame == 1 && mine != DJI_ACCENT;
        if (tint) tint(view, swap ? mine : 0xffffffffu);
        if (swap) frame = 0;
        tinted = 1;
    }
    if (next) next(view, frame);
}

/* ---- menu background ---- */

typedef struct { int x, y; } ui_point;
typedef struct { int x1, y1, x2, y2; } ui_rect;
typedef struct { uint8_t *pixel; int pitch_x, pitch_y; } ui_pixels; /* the start of XBitmapLock */
static void *(*ui_load)(const void *res, const void *vmt);
static void (*ui_keep)(void *obj);
static void *(*ui_bitmap)(int format, ui_point size, int delay, int frames);
static ui_pixels *(*ui_lock_bitmap)(void *bitmap, int frame, ui_rect area, _Bool read, _Bool write);
static void (*ui_unlock)(ui_pixels *lock);
static void (*ui_redraw)(void *root, ui_rect area);
static const void *ui_bitmap_vmt;
static void *ui_root; /* what redraws everything */

/* EwGuiRun asks this about its root, which lives as long as the UI, in every round and never while
 * it draws. A view must not be kept to find the root later: menus free theirs. */
int CoreRoot__DoesNeedUpdate(void *root)
{
    static int (*stock)(void *);
    int (*next)(void *) = GUARD_NEXT(stock, "CoreRoot__DoesNeedUpdate");
    ui_root = root;
    return next ? next(root) : 1;
}

/* DJI's pixels, a little darker, plus the colour. They are R, G, B, A and already multiplied with A. */
static int panel_paint(void *from, void *to, ui_point size, int rgb)
{
    ui_rect all = {0, 0, size.x, size.y};
    ui_pixels *in = ui_lock_bitmap(from, 0, all, 1, 0), *out = in ? ui_lock_bitmap(to, 0, all, 0, 1) : NULL;
    for (int y = 0; out && y < size.y; y++) {
        const uint8_t *s = in->pixel + y * in->pitch_y;
        uint8_t *d = out->pixel + y * out->pitch_y;
        for (int x = 0; x < size.x; x++, s += in->pitch_x, d += out->pitch_x) {
            for (int c = 0; c < 3; c++) {
                int v = s[c] - PANEL_LESS * s[3] / 255;
                v = (v > 0 ? v : 0) + (rgb >> (16 - 8 * c) & 255) * s[3] / 255;
                d[c] = (uint8_t)(v < s[3] ? v : s[3]);
            }
            d[3] = s[3];
        }
    }
    if (out) ui_unlock(out);
    if (in) ui_unlock(in);
    return out != NULL;
}

/* Main menu, second and third level, and the lists. A copy is made the first time a colour is
 * chosen (4 MB for all) and kept, as DJI's picture is, until the UI ends. */
static void panel_show(int rgb)
{
    static struct { const char *name; char *obj; void *stock, *mine; } p[] = {
        {.name = "ZV300ResourcesLevel1Background"}, {.name = "ZV300ResourcesLevel2Background"},
        {.name = "ZV300ResourcesLevel4Background"}, {.name = "DuThemedControlsCommonBackground"},
    };
    if (rgb == look_panel || !ui_redraw) return;
    look_panel = rgb;
    for (unsigned i = 0; i < sizeof p / sizeof p[0]; i++) {
        if (!p[i].obj) {
            const void *res = guard_lookup(p[i].name);
            if (!res || !(p[i].obj = ui_load(res, ui_bitmap_vmt))) continue;
            ui_keep(p[i].obj);
            p[i].stock = *(void **)(p[i].obj + 40); /* Resources::Bitmap: the bitmap, and its size at 56 */
        }
        ui_point size = *(ui_point *)(p[i].obj + 56);
        if (p[i].stock && rgb >= 0 && !p[i].mine) p[i].mine = ui_bitmap(0, size, 0, 1);
        int ok = p[i].mine && rgb >= 0 && panel_paint(p[i].stock, p[i].mine, size, rgb);
        *(void **)(p[i].obj + 40) = ok ? p[i].mine : p[i].stock;
    }
    if (ui_root) ui_redraw(ui_root, (ui_rect){0, 0, 1920, 1080});
}

static void panel_arm(void)
{
    ui_load = (void *(*)(const void *, const void *))guard_lookup("EwLoadResource");
    ui_keep = (void (*)(void *))guard_lookup("EwLockObject");
    ui_bitmap = (void *(*)(int, ui_point, int, int))guard_lookup("EwCreateBitmap");
    ui_lock_bitmap = (ui_pixels *(*)(void *, int, ui_rect, _Bool, _Bool))guard_lookup("EwLockBitmap");
    ui_unlock = (void (*)(ui_pixels *))guard_lookup("EwUnlockBitmap");
    ui_bitmap_vmt = guard_lookup("__vmt_ResourcesBitmap");
    if (ui_load && ui_keep && ui_bitmap && ui_lock_bitmap && ui_unlock && ui_bitmap_vmt)
        ui_redraw = (void (*)(void *, ui_rect))guard_lookup("CoreRoot_InvalidateArea");
}

/* Runs on the UI thread, from EwBspKeyEventProcess in EwGuiRun. Loads the picture again after
 * another choice, or after the PC sent another picture. A new highlight shows on every row that is
 * drawn or built from then on. */
static void *(*look_picture_obj)(void);
static void (*look_reload)(void *);
static void look_read_accent(void)
{
    uint32_t c = (uint32_t)accent_rgb();
    look_accent = 0xff000000u | (c & 0xff) << 16 | (c & 0xff00) | c >> 16;
}
static void look_tick(void)
{
    static struct timespec next_look, seen;
    static int shown = -1;
    struct timespec now;
    struct stat st = {0};
    if (!look_on || clock_gettime(CLOCK_MONOTONIC, &now) || now.tv_sec < next_look.tv_sec) return;
    next_look.tv_sec = now.tv_sec + 1;
    look_read_accent();
    panel_show(panel_rgb());
    if (!look_picture_obj || !look_reload) return;
    int n = picture_choice();
    if (k_pictures[n] && stat(k_pictures[n], &st)) st.st_mtim = (struct timespec){0};
    int same = n == shown && st.st_mtim.tv_sec == seen.tv_sec && st.st_mtim.tv_nsec == seen.tv_nsec;
    int first = shown < 0;
    shown = n;
    seen = st.st_mtim;
    void *obj = same || first ? NULL : look_picture_obj();
    if (obj) look_reload(obj);
}

/* ---- button sounds ---- */

typedef struct { uint16_t hz; uint8_t duty, ms; } note_t; /* duty in percent; 0 is a rest */
enum { KIND_MOVE, KIND_SELECT, KIND_BACK, KIND_CONNECTED, KINDS };
enum { SOUND_DJI, SOUND_SOFT, SOUND_CHIME, SOUND_BUBBLE, SOUND_WOOD, SOUND_TICK, SOUND_OFF, SOUNDS };
#define NOTES 5

/* The buzzer is loudest near 2.7 kHz and adds about 3 ms of silence to every note. */
static const note_t k_notes[SOUND_OFF][KINDS][NOTES] = {
    [SOUND_DJI] = { /* DJI's own click (B_DI in buzzer.json), for a volume other than 100 % */
        [KIND_MOVE] = {{2730, 8, 50}}, [KIND_SELECT] = {{2730, 8, 50}}, [KIND_BACK] = {{2730, 8, 50}},
    },
    [SOUND_SOFT] = {
        [KIND_MOVE] = {{2150, 4, 14}},
        [KIND_SELECT] = {{2350, 6, 16}, {2350, 2, 14}},
        [KIND_BACK] = {{1850, 7, 16}, {1850, 3, 14}},
        [KIND_CONNECTED] = {{1950, 6, 60}, {2450, 5, 60}, {2450, 2, 50}},
    },
    [SOUND_CHIME] = {
        [KIND_MOVE] = {{2794, 4, 22}},
        [KIND_SELECT] = {{2349, 6, 34}, {3136, 6, 44}, {3136, 2, 36}},
        [KIND_BACK] = {{3136, 6, 34}, {2349, 6, 44}, {2349, 2, 36}},
        [KIND_CONNECTED] = {{1865, 8, 70}, {2349, 7, 70}, {2794, 6, 70}, {3729, 6, 110}, {3729, 2, 70}},
    },
    [SOUND_BUBBLE] = {
        [KIND_MOVE] = {{1700, 8, 8}, {2250, 6, 8}},
        [KIND_SELECT] = {{1500, 10, 8}, {1950, 9, 8}, {2500, 7, 8}, {3200, 5, 10}},
        [KIND_BACK] = {{3000, 5, 8}, {2350, 7, 8}, {1850, 9, 8}, {1450, 10, 10}},
        [KIND_CONNECTED] = {{1500, 10, 10}, {2400, 7, 12}, {2400, 0, 45}, {1900, 9, 10}, {3100, 6, 14}},
    },
    [SOUND_WOOD] = {
        [KIND_MOVE] = {{1250, 16, 8}},
        [KIND_SELECT] = {{1550, 22, 9}, {1050, 14, 9}},
        [KIND_BACK] = {{1050, 22, 9}, {820, 16, 10}},
        [KIND_CONNECTED] = {{1050, 22, 10}, {1050, 0, 55}, {1300, 22, 10}, {1300, 0, 55}, {1650, 22, 12}},
    },
    [SOUND_TICK] = {
        [KIND_MOVE] = {{3400, 3, 8}},
        [KIND_SELECT] = {{3400, 6, 8}},
        [KIND_BACK] = {{2900, 6, 8}},
        [KIND_CONNECTED] = {{2900, 6, 8}, {2900, 0, 70}, {3400, 6, 8}},
    },
};

/* The sounds that DJI's buzzer map on this firmware answers with a click, and the connected chime.
 * The UI also names sounds that the N3 keeps silent (3-Selector.wav); those stay silent. */
static int sound_kind(const char *name)
{
    static const struct { const char *wav; int kind; } k_wavs[] = {
        {"15-MoveFocus.wav", KIND_MOVE},         {"2-ButtonAndSelectBox.wav", KIND_SELECT},
        {"6-EnterMenu.wav", KIND_SELECT},        {"4-Back.wav", KIND_BACK},
        {"7-ExitMenu.wav", KIND_BACK},           {"13-Connected.wav", KIND_CONNECTED},
    };
    const char *base = strrchr(name, '/');
    base = base ? base + 1 : name;
    for (unsigned i = 0; i < sizeof k_wavs / sizeof k_wavs[0]; i++)
        if (!strcmp(base, k_wavs[i].wav)) return k_wavs[i].kind;
    return -1;
}

/* The loudness of a pulse wave's first harmonic is sin(pi * duty): 0 to 1000 for 0 to 50 %,
 * with Bhaskara's approximation of the sine. */
static int loudness(int duty)
{
    int q = duty * (100 - duty);
    return 16000 * q / (50000 - 4 * q);
}

static int duty_at(int duty, int volume)
{
    if (!duty) return 0;
    int want = loudness(duty) * volume / 100, d = 1;
    while (d < 50 && loudness(d) < want) d++;
    return d;
}

typedef int (*buzzer_fn)(unsigned, const char *, _Bool, unsigned);
static buzzer_fn stock_buzzer;
static void *(*buzzer_get)(void);                  /* BuzzerManager::getInstance() */
static int (*buzzer_note)(void *, int, int, int);  /* BuzzerManager::playBack(hz, duty, ms), returns after the note */

static pthread_mutex_t tune_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t tune_ready = PTHREAD_COND_INITIALIZER;
static note_t tune_next[NOTES];
static int tune_waiting;
static _Atomic unsigned tune_turn; /* a newer sound, ours or DJI's, ends the rest of an older one */

static void *tune_loop(void *unused)
{
    (void)unused;
    for (;;) {
        note_t tune[NOTES];
        pthread_mutex_lock(&tune_lock);
        while (!tune_waiting) pthread_cond_wait(&tune_ready, &tune_lock);
        memcpy(tune, tune_next, sizeof tune);
        tune_waiting = 0;
        unsigned turn = tune_turn;
        pthread_mutex_unlock(&tune_lock);
        void *manager = buzzer_get();
        for (int i = 0; manager && i < NOTES && tune[i].ms && turn == tune_turn; i++)
            buzzer_note(manager, tune[i].hz, tune[i].duty, tune[i].ms);
    }
    return NULL;
}

/* 1 when the sound is ours (played, or silent with Off), 0 when it is DJI's. Never waits. */
static int look_sound(int kind)
{
    int sound = conf_get_int(PATH_LOOK_CONF, "sound", SOUND_DJI);
    int volume = conf_get_int(PATH_LOOK_CONF, "volume", 100);
    if (sound < 0 || sound >= SOUNDS || (sound == SOUND_DJI && volume == 100)) return 0;
    if (sound == SOUND_OFF) return kind != KIND_CONNECTED;
    const note_t *notes = k_notes[sound][kind];
    if (!notes[0].ms) return 0;
    volume = volume < 10 ? 10 : volume > 200 ? 200 : volume;
    pthread_mutex_lock(&tune_lock);
    for (int i = 0; i < NOTES; i++) {
        tune_next[i] = notes[i];
        tune_next[i].duty = (uint8_t)duty_at(notes[i].duty, volume);
    }
    tune_waiting = 1;
    tune_turn++;
    pthread_cond_signal(&tune_ready);
    pthread_mutex_unlock(&tune_lock);
    return 1;
}

int buzzer_play(unsigned id, const char *name, _Bool sync, unsigned repeat)
{
    buzzer_fn next = GUARD_NEXT(stock_buzzer, "buzzer_play");
    if (look_on && buzzer_note && name && !repeat) {
        int kind = sound_kind(name);
        if (kind >= 0 && look_sound(kind)) return 1;
    }
    pthread_mutex_lock(&tune_lock);
    tune_waiting = 0;
    tune_turn++;
    pthread_mutex_unlock(&tune_lock);
    return next ? next(id, name, sync, repeat) : 0;
}

/* ---- the lists on the page ---- */

static int look_picture(void) { return picture_choice(); }
static void look_set_picture(int n)
{
    if (n >= 0 && n < PICTURES) (void)conf_set_int(PATH_LOOK_CONF, "picture", n);
}
static int look_picture_count(void) { return access(k_pictures[PICTURE_MINE], F_OK) ? PICTURES - 1 : PICTURES; }

static void look_set_color(int n)
{
    if (n >= 0 && n < COLORS && conf_set_int(PATH_LOOK_CONF, "color", n)) look_read_accent();
}
static void look_set_panel(int n)
{
    if (n >= 0 && n < COLORS) (void)conf_set_int(PATH_LOOK_CONF, "panel", n);
}
static int look_color_count(void) { return accent_mine() < 0 ? COLORS - 1 : COLORS; }

static void look_preview(void) { (void)buzzer_play(0, "2-ButtonAndSelectBox.wav", 0, 0); }

static int look_sound_choice(void)
{
    int n = conf_get_int(PATH_LOOK_CONF, "sound", SOUND_DJI);
    return n >= 0 && n < SOUNDS ? n : SOUND_DJI;
}
static void look_set_sound(int n)
{
    if (n >= 0 && n < SOUNDS && conf_set_int(PATH_LOOK_CONF, "sound", n)) look_preview();
}

static const int k_volumes[] = {25, 50, 75, 100, 150, 200};
#define VOLUMES ((int)(sizeof k_volumes / sizeof k_volumes[0]))
static int look_volume(void)
{
    int v = conf_get_int(PATH_LOOK_CONF, "volume", 100), n = 0;
    while (n < VOLUMES - 1 && k_volumes[n] < v) n++;
    return n;
}
static void look_set_volume(int n)
{
    if (n >= 0 && n < VOLUMES && conf_set_int(PATH_LOOK_CONF, "volume", k_volumes[n])) look_preview();
}

/* Call once the crash guard has passed, on the firmware whose layouts are above. A symbol that is
 * missing keeps DJI's sounds, or shows a new picture only after the next start of the UI. */
static void look_arm(void)
{
    pthread_t thread;
    buzzer_get = (void *(*)(void))guard_lookup("_ZN13BuzzerManager11getInstanceEv");
    int (*note)(void *, int, int, int) =
        (int (*)(void *, int, int, int))guard_lookup("_ZN13BuzzerManager8playBackEiii");
    look_picture_obj = (void *(*)(void))guard_lookup("ZV300Resources_GetBackgroundExternalBitmap");
    look_reload = (void (*)(void *))guard_lookup("DuBitmapExternBitmap_Reload");
    if (buzzer_get && note && !pthread_create(&thread, NULL, tune_loop, NULL)) {
        pthread_detach(thread);
        buzzer_note = note;
    }
    panel_arm();
    look_read_accent();
    look_on = 1;
}
#endif
