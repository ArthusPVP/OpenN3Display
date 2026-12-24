/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Offline test of n3_look.h: which calls are replaced, and with what. No device libraries. */
#undef NDEBUG
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#define LOOK_HOME "./"
#define N3_GUARD_TEST
#define N3_GUARD_ACK "analog-ack"
static void look_tick(void);
#define N3_UI_TICK look_tick
#include "n3_conf.h"
#include "n3_guard.h"
#undef pthread_mutex_lock /* the guard's test build has no threads; this one does */
#undef pthread_mutex_unlock
static const char *name_of(const void *at);
#define look_name_of(at) name_of(at)
#include <time.h>
static int fake_seconds; /* the page looks for changes once a second */
#define clock_gettime(id, t) (*(t) = (struct timespec){++fake_seconds, 0}, 0)
#include "n3_look.h"

static char asked[256], stock_sound[64];
static _Atomic int stock_plays, notes, busy_ms;
static int reloads;
static note_t played[64];
static pthread_mutex_t seen = PTHREAD_MUTEX_INITIALIZER;

static int stock_request(void *loader, unsigned id, void *request)
{
    assert(loader == asked && id == 7);
    assert(((char *)request)[REQUEST_SIZE - 1] == 'z'); /* the fields after the path came along */
    snprintf(asked, sizeof asked, "%s", (char *)request);
    return 5;
}
static int stock_play(unsigned id, const char *name, _Bool sync, unsigned repeat)
{
    (void)id, (void)sync, (void)repeat;
    stock_plays++;
    snprintf(stock_sound, sizeof stock_sound, "%s", name);
    return 1;
}
static void *manager(void) { return played; }
static int note(void *self, int hz, int duty, int ms)
{
    assert(self == played && hz > 0 && hz <= 10000 && duty >= 0 && duty <= 50);
    pthread_mutex_lock(&seen);
    if (notes < 64) played[notes++] = (note_t){(uint16_t)hz, (uint8_t)duty, (uint8_t)ms};
    pthread_mutex_unlock(&seen);
    usleep((unsigned)(busy_ms ? busy_ms : 1) * 1000);
    return 0;
}
static void *picture_obj(void) { return &reloads; }
static void reload(void *obj) { assert(obj == &reloads); reloads++; }

/* The UI library, as far as colours go: class tables, one call site, and a setter that keeps the value. */
static const int row_class, hint_class;
static int lookups, from_row, shown_frame;
static uint32_t shown_color;
static const char *name_of(const void *at)
{
    lookups++;
    return at == &row_class ? "__vmt_DuThemedControlsIconTextMenuItem" : at == &hint_class ? "__vmt_DuHintWindowHintBox"
         : from_row == 2 ? "DuThemedControlsIconTextMenuItem_UpdateViewState"
         : from_row ? "DuThemedControlsSwitchMenuItem__Init" : "CoreGroup__Something";
}
static void stock_color(void *view, uint32_t color) { assert(view); shown_color = color; }
static void stock_frame(void *view, int frame) { assert(view); shown_frame = frame; }


/* A picture resource as the UI library keeps it: its bitmap at 40, its size at 56. The four panels
 * are 3x2 here, with a gap at the end of each line. */
typedef struct { uint8_t px[2][4][4]; } bitmap_t;
static union { char raw[72]; struct { void *pad[5]; bitmap_t *bitmap; int frame, delay, w, h; } f; } res[4];
static bitmap_t dji[4], copies[4];
static int made, locked, kept, redrawn, lock_fails;
static const char *const k_res[4] = {"ZV300ResourcesLevel1Background", "ZV300ResourcesLevel2Background",
                                     "ZV300ResourcesLevel4Background", "DuThemedControlsCommonBackground"};
static void *fake_load(const void *r, const void *vmt) { assert(vmt == &row_class); return (void *)r; }
static void fake_keep(void *obj) { assert(obj); kept++; }
static void *fake_bitmap(int format, ui_point size, int delay, int frames)
{
    assert(!format && size.x == 3 && size.y == 2 && !delay && frames == 1 && made < 4);
    return &copies[made++];
}
static ui_pixels *fake_lock(void *bitmap, int frame, ui_rect a, _Bool read, _Bool write)
{
    static ui_pixels l[2];
    assert(!frame && !a.x1 && !a.y1 && a.x2 == 3 && a.y2 == 2 && read != write);
    if (write && lock_fails) return NULL;
    locked++;
    l[write] = (ui_pixels){((bitmap_t *)bitmap)->px[0][0], 4, 16};
    return &l[write];
}
static void fake_unlock(ui_pixels *l) { assert(l); locked--; }
static int the_root;
static int fake_need(void *root) { assert(root == &the_root); return 0; }
static void fake_redraw(void *root, ui_rect a) { assert(root == &the_root && a.x2 == 1920 && a.y2 == 1080); redrawn++; }

static void *guard_lookup(const char *name)
{
    for (int i = 0; i < 4; i++) if (!strcmp(name, k_res[i])) return &res[i];
    static const struct { const char *name; void *fn; } k[] = {
        {"image_loader_request", stock_request}, {"buzzer_play", stock_play},
        {"_ZN13BuzzerManager11getInstanceEv", manager}, {"_ZN13BuzzerManager8playBackEiii", note},
        {"ZV300Resources_GetBackgroundExternalBitmap", picture_obj}, {"DuBitmapExternBitmap_Reload", reload},
        {"ViewsText_OnSetColor", stock_color}, {"ViewsBorder_OnSetColor", stock_color},
        {"EwLoadResource", fake_load}, {"EwLockObject", fake_keep}, {"EwCreateBitmap", fake_bitmap},
        {"EwLockBitmap", fake_lock}, {"EwUnlockBitmap", fake_unlock}, {"CoreRoot__DoesNeedUpdate", fake_need},
        {"CoreRoot_InvalidateArea", fake_redraw}, {"__vmt_ResourcesBitmap", (void *)&row_class},
        {"ViewsImage_OnSetFrameNumber", stock_frame}, {"ViewsImage_OnSetColor", stock_color},
    };
    for (unsigned i = 0; i < sizeof k / sizeof k[0]; i++)
        if (!strcmp(name, k[i].name)) return k[i].fn;
    return NULL;
}

static const char *request(const char *path)
{
    char r[REQUEST_SIZE] = {0};
    strcpy(r, path);
    r[REQUEST_SIZE - 1] = 'z';
    assert(image_loader_request(asked, 7, r) == 5);
    assert(!strcmp(r, path)); /* the caller's own request is untouched */
    return asked;
}
static void jpeg(const char *path, int w, int h, int sof)
{
    const unsigned char b[] = {0xff, 0xd8, 0xff, 0xe0, 0, 4, 1, 2, 0xff, (unsigned char)sof, 0, 17, 8,
                               (unsigned char)(h >> 8), (unsigned char)h, (unsigned char)(w >> 8), (unsigned char)w,
                               3, 1, 0x11, 0, 2, 0x11, 1, 3, 0x11, 1, 0xff, 0xda};
    FILE *f = fopen(path, "wb");
    assert(f && fwrite(b, 1, sizeof b, f) == sizeof b && !fclose(f));
}
static int play(const char *name) { notes = 0; stock_plays = 0; return buzzer_play(0, name, 0, 0); }
static void settle(void) { usleep(60000); }
static void next_second(void) { usleep(10000); look_tick(); } /* 10 ms: a newer file time */

/* Two call sites of their own, as the answer for each is kept. */
static __attribute__((noinline)) uint32_t text(void *view, uint32_t c) { ViewsText_OnSetColor(view, c); return shown_color; }
static __attribute__((noinline)) uint32_t border(void *view, uint32_t c) { ViewsBorder_OnSetColor(view, c); return shown_color; }

static __attribute__((noinline)) int icon(void *view, int n) { ViewsImage_OnSetFrameNumber(view, n); return shown_frame; }
static __attribute__((noinline)) int photo(void *view, int n) { ViewsImage_OnSetFrameNumber(view, n); return shown_frame + 10; } /* unlike icon(), or gcc merges them */

static void colors(void)
{
    const uint32_t white = 0xffffffffu, blue = 0xffffa96au; /* #6aa9ff */
    const void *row = &row_class, *hint = &hint_class;
    void *view[8] = {0};

    /* DJI yellow: nothing is looked up or changed. */
    assert(text(view, DJI_ACCENT) == DJI_ACCENT && !lookups);
    look_set_color(COLOR_BLUE);
    assert(accent_choice() == COLOR_BLUE);
    view[6] = &hint; /* a warning, shown by another class: stays yellow */
    assert(text(view, DJI_ACCENT) == DJI_ACCENT);
    view[6] = &row;  /* the main menu's text */
    assert(text(view, DJI_ACCENT) == blue);
    assert(text(view, white) == white && text(view, 0x80000000u) == 0x80000000u);
    view[6] = NULL;  /* a row being built: no owner yet, but the call comes from its class */
    from_row = 1;
    assert(border(view, DJI_ACCENT) == blue);
    int before = lookups;
    for (int i = 0; i < 100; i++) assert(border(view, DJI_ACCENT) == blue);
    assert(lookups == before);

    /* The main menu's icon: the white picture in our colour; every other picture is left alone. */
    from_row = 2;
    assert(icon(view, 1) == 0 && shown_color == blue);
    assert(icon(view, 0) == 0 && shown_color == white);
    assert(icon(view, 2) == 2 && shown_color == white);
    from_row = 0;
    shown_color = 7;
    assert(photo(view, 1) == 11 && shown_color == 7);
    look_set_color(COLOR_DJI);
    assert(icon(view, 1) == 1 && shown_color == white); /* DJI's yellow picture, without the tint */

    /* My color is offered, and counts, only when the PC sent one. */
    assert(look_color_count() == COLORS - 1);
    look_set_color(COLOR_MINE);
    assert(accent_choice() == COLOR_DJI && border(view, DJI_ACCENT) == DJI_ACCENT);
    conf_set_int(PATH_LOOK_CONF, "my_color", 0x123456);
    assert(look_color_count() == COLORS && accent_choice() == COLOR_MINE);
    next_second();
    assert(border(view, DJI_ACCENT) == 0xff563412u);
    conf_set_int(PATH_LOOK_CONF, "my_color", 0x1000000);
    assert(accent_choice() == COLOR_DJI);
    look_set_color(COLORS);
    look_set_color(COLOR_DJI);
    assert(border(view, DJI_ACCENT) == DJI_ACCENT);
}

static void backgrounds(void)
{
    bitmap_t before = dji[0];

    /* DJI gray: nothing is loaded or drawn. */
    next_second();
    assert(!made && !kept && !redrawn && panel_choice() == COLOR_DJI);

    look_set_panel(COLOR_BLUE);
    next_second();
    assert(!redrawn); /* the loop has not shown its root yet: a view on the screen is no way to it */
    look_set_panel(COLOR_DJI);
    next_second();
    assert(!CoreRoot__DoesNeedUpdate(&the_root));

    look_set_panel(COLOR_BLUE); /* 6aa9ff: its deep shade is 00 13 2e, times 230 / 255 */
    next_second();
    int rgb = panel_rgb(), g = rgb >> 8 & 255, b = rgb & 255;
    assert(rgb == 0x00132e);
    assert(made == 4 && kept == 4 && redrawn == 1 && !locked);
    for (int i = 0; i < 4; i++) {
        uint8_t (*p)[4][4] = res[i].f.bitmap->px;
        assert(res[i].f.bitmap == &copies[i] && !memcmp(&dji[i], &before, sizeof before));
        assert(!memcmp(p[0][0], (uint8_t[4]){0}, 4));
        assert(p[1][1][0] == 8 && p[1][1][1] == 8 + g * 230 / 255 && p[1][1][2] == 6 + b * 230 / 255 && p[1][1][3] == 230);
        assert(p[1][2][0] == 196 && p[1][2][2] == 230 && !p[0][3][3] && !p[1][3][3]); /* never more than its alpha, nothing past the edge */
    }
    next_second();
    assert(redrawn == 1); /* only a change draws */

    /* Another colour uses the same copies; the PC can send one of its own. */
    look_set_panel(COLOR_GREEN);
    next_second();
    assert(made == 4 && kept == 4 && redrawn == 2 && copies[0].px[1][1][1] > copies[0].px[1][1][2]);
    look_set_panel(COLOR_MINE);
    assert(panel_choice() == COLOR_DJI);
    conf_set_int(PATH_LOOK_CONF, "my_color", 0xff0000);
    next_second();
    assert(redrawn == 3 && copies[0].px[1][1][0] == 8 + 46 * 230 / 255 && copies[0].px[1][1][1] == 8);
    conf_set_int(PATH_LOOK_CONF, "my_color", -1);

    /* A copy that cannot be painted is not shown, and DJI gray is DJI's own picture again. */
    lock_fails = 1;
    look_set_panel(COLOR_RED);
    next_second();
    assert(res[0].f.bitmap == &dji[0] && !locked);
    lock_fails = 0;
    look_set_panel(COLOR_CYAN);
    next_second();
    assert(res[3].f.bitmap == &copies[3]);
    look_set_panel(COLOR_DJI);
    next_second();
    for (int i = 0; i < 4; i++) assert(res[i].f.bitmap == &dji[i]);
    assert(panel_rgb() == -1);
    look_set_panel(COLOR_WHITE); /* "Black" */
    next_second();
    assert(!panel_rgb() && res[0].f.bitmap == &copies[0] && copies[0].px[1][1][0] == 8 && copies[0].px[1][1][2] == 6);
    look_set_panel(COLOR_DJI);
    next_second();
    assert(res[0].f.bitmap == &dji[0]);
}

int main(void)
{
    static const char home[] = "/etc/extern_bitmap/background_disconnect_bright.jpg";
    static const char other[] = "/etc/extern_bitmap/screenprotector_2.jpg";

    /* Not armed (crash guard, other firmware): everything is DJI's. */
    conf_set_int(PATH_LOOK_CONF, "picture", PICTURE_AURORA);
    conf_set_int(PATH_LOOK_CONF, "sound", SOUND_WOOD);
    jpeg("bg_aurora.jpg", 1920, 1080, 0xc0);
    assert(!strcmp(request(home), home));
    play("4-Back.wav");
    settle();
    assert(stock_plays == 1 && !notes);

    for (int i = 0; i < 4; i++) {
        res[i].f.bitmap = &dji[i];
        res[i].f.w = 3;
        res[i].f.h = 2;
        for (int n = 0; n < 8; n++) memcpy(dji[i].px[n / 4][n % 4], (uint8_t[]){22, 22, 20, 230}, 4);
        memcpy(dji[i].px[0][0], (uint8_t[]){0, 0, 0, 0}, 4);          /* outside the cut corner */
        memcpy(dji[i].px[1][2], (uint8_t[]){210, 210, 210, 230}, 4);  /* the light rim */
    }
    look_arm();
    colors();
    backgrounds();
    /* Picture */
    assert(!strcmp(request(home), "./bg_aurora.jpg"));
    assert(!strcmp(request("/system/etc/extern_bitmap/background_disconnect_bright.jpg"), "./bg_aurora.jpg"));
    assert(!strcmp(request(other), other));
    jpeg("bg_aurora.jpg", 1280, 720, 0xc0);
    assert(!strcmp(request(home), home));
    jpeg("bg_aurora.jpg", 1920, 1080, 0xc2); /* progressive */
    assert(!strcmp(request(home), home));
    unlink("bg_aurora.jpg");
    assert(!strcmp(request(home), home));
    look_set_picture(PICTURES);
    assert(look_picture() == PICTURE_AURORA);
    conf_set_int(PATH_LOOK_CONF, "picture", 99);
    assert(look_picture() == PICTURE_DJI && !strcmp(request(home), home));
    assert(look_picture_count() == PICTURES - 1);
    jpeg("bg_mine.jpg", 1920, 1080, 0xc0);
    assert(look_picture_count() == PICTURES);

    /* The picture on screen is loaded again after a change, and only then. */
    next_second();
    assert(reloads == 1); /* from Aurora to DJI's */
    reloads = 0;
    look_set_picture(PICTURE_MINE);
    next_second();
    assert(reloads == 1);
    look_set_sound(SOUND_SOFT); /* same file, other key */
    next_second();
    assert(reloads == 1);
    jpeg("bg_mine.jpg", 1920, 1080, 0xc0); /* the PC sent another one */
    next_second();
    assert(reloads == 2);

    /* Sounds: only the clicks and the connected chime are ours */
    static const char *const ours[] = {"15-MoveFocus.wav", "/system/etc/audio/2-ButtonAndSelectBox.wav",
                                       "6-EnterMenu.wav", "4-Back.wav", "7-ExitMenu.wav", "13-Connected.wav"};
    static const char *const djis[] = {"18-WarnLowPower.wav", "19-WarnBatteryOverheat.wav", "20-WarnWeakSignal.wav",
                                       "11-StartRecording.wav", "12-StopRecording.wav", "10-ObstacleAvoid.wav",
                                       "13-Connecting.wav", "23-WarnDeepSleep.wav", "3-Selector.wav", "x"};
    for (int s = SOUND_SOFT; s <= SOUND_TICK; s++) {
        conf_set_int(PATH_LOOK_CONF, "sound", s);
        for (unsigned i = 0; i < sizeof ours / sizeof ours[0]; i++) {
            settle();
            assert(play(ours[i]) == 1);
            settle();
            assert(!stock_plays && notes >= 1 && notes <= NOTES);
        }
    }
    for (int s = SOUND_DJI; s < SOUNDS; s++) {
        conf_set_int(PATH_LOOK_CONF, "sound", s);
        for (unsigned i = 0; i < sizeof djis / sizeof djis[0]; i++) {
            play(djis[i]);
            assert(stock_plays == 1 && !strcmp(stock_sound, djis[i]));
        }
        settle();
        assert(!notes);
    }
    conf_set_int(PATH_LOOK_CONF, "sound", SOUND_OFF);
    play("15-MoveFocus.wav");
    settle();
    assert(!stock_plays && !notes);
    play("13-Connected.wav");
    assert(stock_plays == 1);
    conf_set_int(PATH_LOOK_CONF, "sound", SOUND_CHIME);
    notes = stock_plays = 0;
    buzzer_play(3, "4-Back.wav", 0, 2); /* repeats need DJI's player, which can stop them */
    assert(stock_plays == 1);

    /* DJI's click at its own volume is DJI's; at another one it is the same note, scaled. */
    conf_set_int(PATH_LOOK_CONF, "sound", SOUND_DJI);
    play("4-Back.wav");
    settle();
    assert(stock_plays == 1 && !notes);
    conf_set_int(PATH_LOOK_CONF, "volume", 200);
    play("4-Back.wav");
    settle();
    pthread_mutex_lock(&seen);
    assert(!stock_plays && notes == 1 && played[0].hz == 2730 && played[0].duty == 17 && played[0].ms == 50);
    pthread_mutex_unlock(&seen);
    play("13-Connected.wav");
    assert(stock_plays == 1);

    /* Volume: 100 % changes nothing, more is never quieter, a rest stays a rest */
    for (int d = 1; d <= 50; d++) {
        assert(duty_at(d, 100) == d && duty_at(d, 25) >= 1 && duty_at(d, 200) <= 50);
        for (int v = 1; v < VOLUMES; v++) assert(duty_at(d, k_volumes[v]) >= duty_at(d, k_volumes[v - 1]));
    }
    assert(duty_at(8, 50) == 4 && duty_at(0, 200) == 0);

    /* A warning, or a newer click, ends the tune: at most the note on air finishes. */
    conf_set_int(PATH_LOOK_CONF, "sound", SOUND_CHIME);
    conf_set_int(PATH_LOOK_CONF, "volume", 100);
    settle();
    busy_ms = 40;
    play("13-Connected.wav");
    usleep(10000);
    buzzer_play(0, "18-WarnLowPower.wav", 0, 0);
    usleep(250000);
    assert(stock_plays == 1 && notes == 1);

    /* The lists */
    look_set_volume(0);
    assert(look_volume() == 0 && conf_get_int(PATH_LOOK_CONF, "volume", 0) == 25);
    look_set_volume(VOLUMES);
    assert(look_volume() == 0);
    look_set_sound(-1);
    assert(look_sound_choice() == SOUND_CHIME);
    puts("look ok");
    return 0;
}
