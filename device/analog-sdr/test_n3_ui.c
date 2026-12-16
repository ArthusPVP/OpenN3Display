/* SPDX-License-Identifier: MIT */
/* PC tests for the goggles menu and HUD. argv[1] names the suite. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("line %d: %s\n", __LINE__, #x); } } while (0)

#ifdef _WIN32
/* Windows has no replacing rename(), and text mode would add CRs. */
#include <fcntl.h>
#define O_NOFOLLOW 0
#define O_CLOEXEC _O_BINARY
static int test_rename(const char *from, const char *to) { remove(to); return (rename)(from, to); }
#define rename(a, b) test_rename(a, b)
#endif
#include "n3_conf.h"
#include "n3_menu.h"
#include "n3_hud.h"
#include "n3_channel.h"
/* Every text that is drawn, with its box: the tests look for overlaps and shortened text. */
static void saw_text(int x, int y, int w, int size, const char *s);
#define UI_ON_TEXT saw_text
#include "n3_ui_draw.h"

static const char CONF[] = "ui_test.conf";
static void conf_put(const char *text)
{
    remove(CONF);
    if (!text) return;
    FILE *f = fopen(CONF, "wb");
    fwrite(text, 1, strlen(text), f);
    fclose(f);
}
static const char *conf_text(void)
{
    static char buf[8192];
    FILE *f = fopen(CONF, "rb");
    size_t n = f ? fread(buf, 1, sizeof buf - 1, f) : 0;
    if (f) fclose(f);
    buf[n] = 0;
    return buf;
}
static void suite_conf(void)
{
    conf_put("conf_v=2\nosd=1\nfuture=9\n");
    CHECK(conf_set_int(CONF, "osd", 0));
    CHECK(!strcmp(conf_text(), "conf_v=2\nosd=0\nfuture=9\n"));
    CHECK(conf_set_int(CONF, "dvr_mode", 2)); /* key absent: added at the end */
    CHECK(!strcmp(conf_text(), "conf_v=2\nosd=0\nfuture=9\ndvr_mode=2\n"));
    conf_put("conf_v=2\nosd=1"); /* last line without a line end */
    CHECK(conf_set_int(CONF, "aspect169", 1));
    CHECK(!strcmp(conf_text(), "conf_v=2\nosd=1\naspect169=1\n"));
    CHECK(conf_set_int(CONF, "osd", 12));
    CHECK(!strcmp(conf_text(), "conf_v=2\nosd=12\naspect169=1\n"));
    conf_put("xosd=5\nosdx=6\n"); /* only the whole key counts */
    CHECK(conf_get_int(CONF, "osd", 7) == 7);
    CHECK(conf_set_int(CONF, "osd", 1));
    CHECK(!strcmp(conf_text(), "xosd=5\nosdx=6\nosd=1\n"));
    conf_put(NULL);
    CHECK(conf_get_int(CONF, "osd", 1) == 1);
    CHECK(conf_set_int(CONF, "osd", 0) && !strcmp(conf_text(), "osd=0\n"));
    conf_put("");
    CHECK(conf_set_int(CONF, "osd", 0) && !strcmp(conf_text(), "osd=0\n"));
    conf_put("osd=abc\nband=R\n");
    CHECK(conf_get_int(CONF, "osd", 1) == 1);
    conf_put("osd=0\n");
    CHECK(conf_get_int(CONF, "osd", 1) == 0);
    /* Too big to be ours: the old file stays. */
    static char big[6000];
    memset(big, 'a', sizeof big - 1);
    conf_put(big);
    CHECK(!conf_set_int(CONF, "osd", 0));
    CHECK(!strcmp(conf_text(), big));
    conf_put(NULL);
}

/* ---- menu ---- */
#define S 1000000ULL
#define MS 1000ULL
static const menu_page_t OPEN_PAGES[] = { MP_MAIN, MP_CHANNEL, MP_PICTURE, MP_RECORDINGS, MP_ADVANCED,
                                          MP_ASK_SCAN, MP_ASK_LEAVE };
enum { N_OPEN = sizeof OPEN_PAGES / sizeof OPEN_PAGES[0] };
/* Row of the main page that opens each of them (main itself: 0). */
static const int OPEN_ROW[N_OPEN] = { 0, 1, 3, 4, 5, 2, 6 };

/* Joystick ready, menu closed, tuned to A1 (band 4), time 10 s. */
static n3_menu ready(void)
{
    n3_menu m;
    menu_init(&m, 4, 0, 0);
    menu_stick(&m, 1, 5 * S);
    return m;
}
/* The same with one page open. */
static n3_menu at_page(menu_page_t page)
{
    n3_menu m = ready();
    menu_key(&m, MK_OK, 10 * S);
    for (int i = 0; i < N_OPEN; i++) {
        if (OPEN_PAGES[i] != page || page == MP_MAIN) continue;
        for (int r = 0; r < OPEN_ROW[i]; r++) menu_key(&m, MK_DOWN, 10 * S);
        menu_key(&m, MK_OK, 10 * S);
    }
    if (m.page != page) { failures++; printf("at_page(%d) reached %d\n", page, m.page); }
    return m;
}
static menu_act_t act(n3_menu *m, menu_key_t k, uint64_t now) { return menu_key(m, k, now).act; }

static void menu_opening(void)
{
    n3_menu m = ready();
    CHECK(m.page == MP_CLOSED);
    CHECK(act(&m, MK_BACK, 10 * S) == ACT_NONE && m.page == MP_CLOSED);
    CHECK(act(&m, MK_OK, 10 * S) == ACT_NONE && m.page == MP_MAIN && m.row == 0);
    CHECK(act(&m, MK_OK, 10 * S) == ACT_RECORD && m.page == MP_MAIN); /* opened by hand: no waiting */

    menu_init(&m, 4, 0, 100 * S);
    menu_key(&m, MK_OK, 101 * S);
    CHECK(m.page == MP_LOADING);
    for (int i = 0; i < 10; i++) CHECK(act(&m, MK_OK, 101 * S) == ACT_NONE && m.page == MP_LOADING);
    CHECK(act(&m, MK_DOWN, 101 * S) == ACT_NONE && m.page == MP_LOADING);
    CHECK(act(&m, MK_BACK, 101 * S) == ACT_NONE && m.page == MP_CLOSED);
    menu_stick(&m, 1, 102 * S);
    CHECK(m.page == MP_CLOSED); /* closed stays closed */

    menu_init(&m, 4, 0, 100 * S);
    menu_key(&m, MK_OK, 101 * S);
    menu_stick(&m, 0, 102 * S);
    CHECK(m.page == MP_LOADING);
    menu_stick(&m, 1, 103 * S);
    CHECK(m.page == MP_MAIN && m.row == 0);
    n3_menu early = m;
    CHECK(act(&early, MK_OK, 103 * S + 499000) == ACT_NONE && early.page == MP_MAIN);
    CHECK(act(&m, MK_OK, 103 * S + 500000) == ACT_RECORD);
    /* Pressing OK over and over never gets through; half a second without a press does. */
    CHECK(act(&early, MK_OK, 103 * S + 998000) == ACT_NONE && act(&early, MK_OK, 104 * S + 497000) == ACT_NONE);
    CHECK(act(&early, MK_OK, 104 * S + 997000) == ACT_RECORD);
}

static void menu_no_stick(void)
{
    n3_menu m;
    menu_init(&m, 4, 0, 100 * S);
    menu_key(&m, MK_OK, 160 * S - 1);
    CHECK(m.page == MP_LOADING);
    menu_tick(&m, 160 * S - 1);
    CHECK(m.page == MP_LOADING);
    menu_tick(&m, 160 * S);
    CHECK(m.page == MP_NOSTICK && menu_row_count(MP_NOSTICK) == 1);
    n3_menu impatient = m;
    for (int i = 1; i < 20; i++) CHECK(act(&impatient, MK_OK, 160 * S + (uint64_t)i * 300 * MS) == ACT_NONE);
    CHECK(act(&m, MK_OK, 161 * S) == ACT_RECORD && m.page == MP_NOSTICK);
    CHECK(act(&m, MK_BACK, 161 * S) == ACT_NONE && m.page == MP_CLOSED);
    menu_key(&m, MK_OK, 162 * S);
    CHECK(m.page == MP_NOSTICK); /* opened late: no loading screen first */
    menu_stick(&m, 1, 163 * S);
    CHECK(m.page == MP_MAIN && act(&m, MK_OK, 163 * S + 100000) == ACT_NONE);

    for (int i = 0; i < N_OPEN; i++) {
        m = at_page(OPEN_PAGES[i]);
        menu_stick(&m, 0, 200 * S);
        CHECK(m.page == MP_LOADING);
        CHECK(act(&m, MK_OK, 200 * S) == ACT_NONE && m.page == MP_LOADING);
        menu_stick(&m, 0, 259 * S);
        menu_tick(&m, 260 * S - 1);
        CHECK(m.page == MP_LOADING);
        menu_tick(&m, 260 * S);
        CHECK(m.page == MP_NOSTICK);
    }
    m = ready();
    menu_stick(&m, 0, 200 * S);
    CHECK(m.page == MP_CLOSED);
    CHECK(act(&m, MK_RIGHT, 201 * S) == ACT_NONE && m.page == MP_CLOSED);
}

static void menu_back_and_rows(void)
{
    for (int i = 0; i < N_OPEN; i++) {
        menu_page_t page = OPEN_PAGES[i];
        n3_menu m = at_page(page);
        CHECK(act(&m, MK_BACK, 11 * S) == ACT_NONE);
        if (page == MP_MAIN) CHECK(m.page == MP_CLOSED);
        else CHECK(m.page == MP_MAIN && m.row == OPEN_ROW[i]);

        int n = menu_row_count(page);
        if (!n) continue;
        unsigned down = 0, up = 0;
        m = at_page(page);
        CHECK(m.row == 0);
        for (int r = 0; r < n; r++) { down |= 1u << m.row; CHECK(act(&m, MK_DOWN, 11 * S) == ACT_NONE); }
        CHECK(m.row == 0 && down == (1u << n) - 1);
        for (int r = 0; r < n; r++) { CHECK(act(&m, MK_UP, 11 * S) == ACT_NONE); up |= 1u << m.row; }
        CHECK(m.row == 0 && up == (1u << n) - 1);
    }
    CHECK(menu_row_count(MP_MAIN) == 7 && menu_row_count(MP_PICTURE) == 5);
    CHECK(menu_row_count(MP_RECORDINGS) == 2 && menu_row_count(MP_ADVANCED) == 5);
    /* Left and right do nothing on the main page: no row there has a value to change. */
    n3_menu m = at_page(MP_MAIN);
    for (int r = 0; r < 7; r++) {
        CHECK(act(&m, MK_LEFT, 11 * S) == ACT_NONE && act(&m, MK_RIGHT, 11 * S) == ACT_NONE && m.page == MP_MAIN);
        menu_key(&m, MK_DOWN, 11 * S);
    }
}

static void menu_channel(void)
{
    static const menu_key_t dirs[4] = { MK_UP, MK_DOWN, MK_LEFT, MK_RIGHT };
    for (int d = 0; d < 4; d++) {
        n3_menu m = ready();
        CHECK(act(&m, dirs[d], 10 * S) == ACT_NONE);
        CHECK(m.page == MP_CHANNEL && m.band == 4 && m.ch == 0);
        n3_menu same = m;
        CHECK(act(&same, MK_OK, 11 * S) == ACT_NONE && same.page == MP_CLOSED);
        same = m;
        CHECK(act(&same, MK_BACK, 11 * S) == ACT_NONE && same.page == MP_CLOSED); /* it came from no page */
        menu_tick(&m, 15 * S - 1);
        CHECK(m.page == MP_CHANNEL);
        menu_key(&m, dirs[d], 15 * S - 1);
        menu_tick(&m, 20 * S - 2);
        CHECK(m.page == MP_CHANNEL);
        menu_tick(&m, 20 * S - 1);
        CHECK(m.page == MP_CLOSED);
    }
    n3_menu m = at_page(MP_CHANNEL);
    CHECK(m.band == 4 && m.ch == 0);
    menu_tick(&m, 900 * S);
    CHECK(m.page == MP_CHANNEL); /* opened from the menu: stays */

    uint64_t seen = 0;
    for (int b = 0; b < 5; b++) {
        for (int c = 0; c < 8; c++) { seen |= 1ULL << (m.band * 8 + m.ch); menu_key(&m, MK_RIGHT, 900 * S); }
        menu_key(&m, MK_DOWN, 900 * S);
    }
    CHECK(seen == (1ULL << 40) - 1 && m.band == 4 && m.ch == 0);
    menu_key(&m, MK_LEFT, 900 * S);
    CHECK(m.ch == 7 && m.band == 4);
    menu_key(&m, MK_DOWN, 900 * S);
    CHECK(m.ch == 7 && m.band == 0);
    menu_key(&m, MK_UP, 900 * S);
    CHECK(m.band == 4);

    menu_action a = menu_key(&m, MK_OK, 900 * S);
    CHECK(a.act == ACT_TUNE && a.band == 4 && a.ch == 7 && m.page == MP_CLOSED);
    menu_tuned(&m, 4, 7);
    menu_key(&m, MK_UP, 901 * S);
    CHECK(m.band == 4 && m.ch == 7);

    /* Tuned to a channel that is not in the grid, such as H3. */
    menu_init(&m, -1, 2, 0);
    menu_stick(&m, 1, 0);
    menu_key(&m, MK_LEFT, 1 * S);
    CHECK(m.page == MP_CHANNEL && m.band == 0 && m.ch == 0);
    /* A stray push and OK changes nothing, also without an outlined cell. After a move OK counts. */
    CHECK(act(&m, MK_OK, 1 * S) == ACT_NONE && m.page == MP_CLOSED);
    menu_key(&m, MK_LEFT, 2 * S);
    menu_key(&m, MK_RIGHT, 2 * S);
    a = menu_key(&m, MK_OK, 2 * S);
    CHECK(a.act == ACT_TUNE && a.band == 0 && a.ch == 1);
    /* The PC app changes the channel between the push and OK. */
    m = ready();
    menu_key(&m, MK_LEFT, 10 * S);
    menu_tuned(&m, 0, 4);
    CHECK(act(&m, MK_OK, 11 * S) == ACT_NONE && m.page == MP_CLOSED);

    /* A change of channel while the page is open does not move the cursor under the thumb. */
    m = at_page(MP_CHANNEL);
    menu_key(&m, MK_RIGHT, 11 * S);
    menu_tuned(&m, 0, 4);
    CHECK(m.band == 4 && m.ch == 1 && m.cur_band == 0 && m.cur_ch == 4);
}

static void menu_actions(void)
{
    n3_menu m = at_page(MP_ASK_SCAN);
    CHECK(act(&m, MK_DOWN, 11 * S) == ACT_NONE && act(&m, MK_RIGHT, 11 * S) == ACT_NONE && m.page == MP_ASK_SCAN);
    CHECK(act(&m, MK_OK, 11 * S) == ACT_SCAN && m.page == MP_CLOSED);
    m = at_page(MP_ASK_LEAVE);
    CHECK(act(&m, MK_OK, 11 * S) == ACT_LEAVE && m.page == MP_CLOSED);

    m = at_page(MP_MAIN);
    for (int i = 0; i < 4; i++) menu_key(&m, MK_DOWN, 11 * S);
    CHECK(act(&m, MK_OK, 11 * S) == ACT_CLIPS_LIST && m.page == MP_RECORDINGS);
    menu_key(&m, MK_DOWN, 11 * S);
    menu_action a = menu_key(&m, MK_LEFT, 11 * S);
    CHECK(a.act == ACT_CLIP_STEP && a.delta == -1);
    a = menu_key(&m, MK_RIGHT, 11 * S);
    CHECK(a.act == ACT_CLIP_STEP && a.delta == 1);
    CHECK(act(&m, MK_OK, 11 * S) == ACT_CLIP_PLAY && m.page == MP_RECORDINGS);

    unsigned settings[SET_COUNT] = { 0 };
    int silent = 0;
    static const menu_page_t pages[3] = { MP_PICTURE, MP_RECORDINGS, MP_ADVANCED };
    for (int p = 0; p < 3; p++) {
        m = at_page(pages[p]);
        for (int r = 0; r < menu_row_count(pages[p]); r++) {
            menu_action l = menu_key(&m, MK_LEFT, 11 * S), rt = menu_key(&m, MK_RIGHT, 11 * S),
                        ok = menu_key(&m, MK_OK, 11 * S);
            CHECK(m.page == pages[p] && m.row == r);
            if (ok.act == ACT_SET) {
                settings[ok.set]++;
                CHECK(l.act == ACT_SET && rt.act == ACT_SET && l.set == ok.set && rt.set == ok.set);
                CHECK(l.delta == -1 && rt.delta == 1 && ok.delta == 1);
            } else if (ok.act == ACT_NONE) {
                silent++;
                CHECK(l.act == ACT_NONE && rt.act == ACT_NONE);
            }
            menu_key(&m, MK_DOWN, 11 * S);
        }
    }
    for (int s = 0; s < SET_COUNT; s++) CHECK(settings[s] == 1);
    CHECK(silent == 1); /* Radio width is read only */
}
static void suite_menu(void)
{
    menu_opening();
    menu_no_stick();
    menu_back_and_rows();
    menu_channel();
    menu_actions();
}

/* ---- HUD ---- */
static hud_state tuned_at(uint64_t t)
{
    hud_state h = { 0 };
    hud_tuned(&h, t);
    return h;
}
static int bars(uint32_t lock, int db)
{
    hud_state h = tuned_at(10 * S);
    return hud_update(&h, lock, db, 0, 0, 10 * S).bars;
}
static void suite_hud(void)
{
    /* A drone that is on can need 8 s to lock (logs of 2026-12-14, -35 to -30 dB): ask later then. */
    hud_state slow = { 0 };
    hud_tuned(&slow, 10 * S);
    CHECK(!hud_update(&slow, 0, -31, 0, 0, 13 * S).card && !hud_update(&slow, 0, -31, 0, 0, 22 * S - 1).card);
    CHECK(hud_update(&slow, 0, -31, 0, 0, 22 * S).card && hud_update(&slow, 0, -77, 0, 0, 13 * S).card);

    static const int db[][2] = { { -44, 4 }, { -45, 4 }, { -46, 3 }, { -50, 3 }, { -55, 3 }, { -60, 2 }, { -62, 2 },
                                 { -65, 1 }, { -68, 1 }, { -69, 0 }, { -70, 0 } };
    for (unsigned i = 0; i < sizeof db / sizeof db[0]; i++) CHECK(bars(100, db[i][0]) == db[i][1]);
    CHECK(bars(19, -30) == 0 && bars(0, -30) == 0 && bars(20, -30) == 4);

    /* weak: 1 s below 60, until 2 s above 80 */
    hud_state h = tuned_at(10 * S);
    CHECK(hud_update(&h, 100, -50, 0, 0, 10 * S).warn == WARN_NONE);
    CHECK(hud_update(&h, 59, -50, 0, 0, 11 * S).warn == WARN_NONE);
    CHECK(hud_update(&h, 59, -50, 0, 0, 11 * S + 999 * MS).warn == WARN_NONE);
    hud_state dip = h;
    CHECK(hud_update(&dip, 60, -50, 0, 0, 11 * S + 999 * MS).warn == WARN_NONE); /* one good frame starts over */
    CHECK(hud_update(&dip, 59, -50, 0, 0, 12 * S + 500 * MS).warn == WARN_NONE);
    CHECK(hud_update(&h, 59, -50, 0, 0, 12 * S).warn == WARN_WEAK);
    CHECK(hud_update(&h, 70, -50, 0, 0, 13 * S).warn == WARN_WEAK);
    CHECK(hud_update(&h, 70, -50, 0, 0, 19 * S).warn == WARN_WEAK);
    CHECK(hud_update(&h, 81, -50, 0, 0, 20 * S).warn == WARN_WEAK);
    CHECK(hud_update(&h, 81, -50, 0, 0, 21 * S + 999 * MS).warn == WARN_WEAK);
    CHECK(hud_update(&h, 81, -50, 0, 0, 22 * S).warn == WARN_NONE);
    CHECK(hud_update(&h, 70, -50, 0, 0, 30 * S).warn == WARN_NONE);

    /* breaking up: poor picture and static in turn, faster than either warning alone needs */
    for (uint64_t half = 100 * MS; half <= 900 * MS; half += 200 * MS) {
        hud_state b = tuned_at(10 * S);
        hud_update(&b, 100, -50, 0, 0, 10 * S);
        int warned = 0;
        for (uint64_t t = 11 * S; t < 14 * S; t += 20 * MS) {
            hud_warn w = hud_update(&b, (t / half) & 1 ? 40 : 0, -50, 0, 0, t).warn;
            if (t >= 12 * S + 20 * MS) warned += w == WARN_WEAK || w == WARN_NO_SIGNAL;
        }
        CHECK(warned == 99);
    }
    /* a strong picture after static is not called weak */
    hud_state back = tuned_at(10 * S);
    for (uint64_t t = 10 * S; t < 15 * S; t += 20 * MS) hud_update(&back, 0, -50, 0, 0, t);
    CHECK(hud_update(&back, 100, -50, 0, 0, 15 * S).warn == WARN_NONE);
    for (uint64_t t = 16 * S; t < 20 * S; t += 20 * MS) hud_update(&back, 0, -50, 0, 0, t);
    CHECK(hud_update(&back, 100, -50, 0, 0, 20 * S).warn == WARN_NONE);
    /* the picture turns grey after 150 ms: the last bars go with it */
    CHECK(hud_update(&back, 100, -40, 149 * MS, 0, 21 * S).bars == 4);
    CHECK(hud_update(&back, 100, -40, 150 * MS, 0, 21 * S).bars == 0);
    CHECK(hud_update(&back, 100, -40, 1150 * MS, 0, 22 * S).warn == WARN_NO_SIGNAL);

    /* no signal: 1 s without lock; a recording message wins */
    CHECK(hud_update(&h, 0, -80, 0, 0, 31 * S).warn == WARN_NONE);
    CHECK(hud_update(&h, 0, -80, 0, 0, 31 * S + 999 * MS).warn == WARN_NONE);
    hud_view v = hud_update(&h, 0, -80, 0, 0, 32 * S);
    CHECK(v.warn == WARN_NO_SIGNAL && !v.card && v.bars == 0);
    CHECK(hud_update(&h, 0, -80, 0, 1, 32 * S).warn == WARN_NOTICE);
    CHECK(hud_update(&h, 100, -40, 0, 1, 33 * S).warn == WARN_NOTICE);
    /* a minute of static after a lock: the static stays visible */
    h = tuned_at(10 * S);
    hud_update(&h, 100, -40, 0, 0, 10 * S);
    hud_update(&h, 0, -80, 0, 0, 11 * S);
    v = hud_update(&h, 0, -80, 0, 0, 71 * S);
    CHECK(!v.card && v.warn == WARN_NO_SIGNAL);

    /* the card: nothing locked for 3 s since tuning, or no frames for 2 s */
    h = tuned_at(10 * S);
    CHECK(!hud_update(&h, 0, -80, 0, 0, 12 * S + 999 * MS).card);
    CHECK(hud_update(&h, 0, -80, 0, 0, 13 * S).card);
    CHECK(!hud_update(&h, 20, -60, 0, 0, 13 * S + 1).card);
    CHECK(!hud_update(&h, 0, -80, 0, 0, 60 * S).card);
    hud_tuned(&h, 61 * S);
    CHECK(!hud_update(&h, 0, -80, 0, 0, 61 * S).card && hud_update(&h, 0, -80, 0, 0, 64 * S).card);
    h = tuned_at(10 * S);
    hud_update(&h, 100, -40, 0, 0, 10 * S);
    CHECK(!hud_update(&h, 100, -40, 2 * S - 1, 0, 20 * S).card);
    v = hud_update(&h, 100, -40, 2 * S, 0, 20 * S);
    CHECK(v.card && v.bars == 0); /* the last lock score is as old as the last frame */
    /* never two messages about the same thing */
    h = tuned_at(10 * S);
    hud_update(&h, 0, -80, 0, 0, 10 * S);
    v = hud_update(&h, 0, -80, 0, 0, 14 * S);
    CHECK(v.card && v.warn == WARN_NONE);
    CHECK(hud_update(&h, 0, -80, 0, 1, 14 * S).warn == WARN_NOTICE);
}

/* ---- readings ---- */
#define VOL(stamp, mv) "12-14 23:05:" stamp "   992   992 I DUSS7F  : cur_vol:" mv ",soc_warning:0,capacity:87,bat_charge:2\n"
#define OTHER "12-14 23:05:19.000   992   992 I DUSS7F  : something else\n"
static void feed(batt_state *b, const char *s, uint64_t now) { batt_feed(b, s, strlen(s), now); }
static void suite_readings(void)
{
    batt_state b = { 0 };
    CHECK(batt_mv(&b, 10 * S) == 0);
    feed(&b, VOL("16.217", "8058") OTHER, 10 * S);
    CHECK(batt_mv(&b, 10 * S) == 0); /* may be hours old: wait for a newer line */
    feed(&b, VOL("16.217", "8058") OTHER, 15 * S);
    CHECK(batt_mv(&b, 15 * S) == 0);
    feed(&b, VOL("16.217", "8058") OTHER VOL("18.256", "7945") OTHER, 20 * S);
    CHECK(batt_mv(&b, 20 * S) == 7945);
    feed(&b, VOL("18.256", "7945"), 100 * S);
    CHECK(batt_mv(&b, 140 * S - 1) == 7945 && batt_mv(&b, 140 * S) == 0); /* the log stopped growing */
    feed(&b, VOL("20.297", "7940"), 150 * S);
    CHECK(batt_mv(&b, 150 * S) == 7940);
    feed(&b, "", 151 * S);
    feed(&b, OTHER, 152 * S);
    CHECK(batt_mv(&b, 152 * S) == 7940 && batt_mv(&b, 270 * S) == 0);

    /* values that can't be a goggles battery, and lines that were cut */
    static const char *const bad[] = { VOL("30.000", "4999"), VOL("30.000", "10001"), VOL("30.000", "0"),
                                       VOL("30.000", "x"), "  I DUSS7F  : cur_vol:7900,soc\n", "cur_vol:7900",
                                       "12-14 23:05:30.000   992 I DUSS7F  : cur_vol:79" };
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        b = (batt_state){ 0 };
        feed(&b, VOL("16.217", "8058"), 10 * S);
        feed(&b, bad[i], 15 * S);
        CHECK(batt_mv(&b, 15 * S) == 0);
    }
    b = (batt_state){ 0 };
    feed(&b, VOL("16.217", "8058"), 10 * S);
    feed(&b, VOL("18.256", "7945") "12-14 23:05:20.000   992 I DUSS7F  : cur_vol:79", 15 * S);
    CHECK(batt_mv(&b, 15 * S) == 7945); /* the last line is still being written: use the one before */

    char name[4] = "";
    tuned_channel c = { 9, 9 };
    CHECK(status_tuned("link=1\ntuned_band=0\ntuned_ch=1\nfps=60\n", name, &c));
    CHECK(!strcmp(name, "A1") && c.band == 4 && c.ch == 0);
    CHECK(status_tuned("tuned_band=4\ntuned_ch=5\n", name, &c) && !strcmp(name, "R5") && c.band == 0 && c.ch == 4);
    CHECK(status_tuned("tuned_band=3\ntuned_ch=8\n", name, &c) && !strcmp(name, "F8") && c.band == 1 && c.ch == 7);
    CHECK(status_tuned("tuned_band=9\ntuned_ch=3\n", name, &c) && !strcmp(name, "H3") && c.band == -1 && c.ch == 2);
    static const char *const no[] = { "", "link=1\n", "tuned_band=0\n", "tuned_band=11\ntuned_ch=1\n",
                                      "tuned_band=0\ntuned_ch=0\n", "tuned_band=0\ntuned_ch=9\n", "tuned_band=\ntuned_ch=1\n" };
    for (unsigned i = 0; i < sizeof no / sizeof no[0]; i++) {
        strcpy(name, "B2");
        c = (tuned_channel){ 3, 1 };
        CHECK(!status_tuned(no[i], name, &c) && !strcmp(name, "B2") && c.band == 3 && c.ch == 1);
    }

    CHECK(scan_found("A 1 5865 0x1234 45.10 -40 1\nA 2 5845 0x1230 3.10 -80 0\n"));
    CHECK(scan_found("A 1 5865 0x1234 3.10 -80 0\nA 2 5845 0x1230 45.10 -40 1"));
    CHECK(!scan_found("A 1 5865 0x1234 3.10 -80 0\nR 1 5658 0x1230 3.11 -81 0\n"));
    CHECK(!scan_found(""));
}

/* ---- which channel is on ---- */
static ui_readings on(const char *name, unsigned seq)
{
    ui_readings r = { .seq = seq, .have = 1, .scans = 7 };
    snprintf(r.name, sizeof r.name, "%s", name);
    return r;
}
static chan_event poll_at(chan_state *c, const char *name, unsigned *seq, int live, uint64_t now)
{
    ui_readings r = on(name, ++*seq);
    return chan_poll(c, &r, live, now);
}
static void suite_channel(void)
{
    unsigned seq = 0;
    chan_state c = { .scans = 7 };
    chan_own(&c, "A1", 5865, 100 * S);
    CHECK(!strcmp(c.name, "A1") && c.mhz == 5865);
    /* our own change is on its way: the old channel in the file means nothing yet */
    CHECK(poll_at(&c, "R5", &seq, 1, 101 * S) == CHAN_SAME && poll_at(&c, "R5", &seq, 1, 102 * S) == CHAN_SAME);
    CHECK(poll_at(&c, "A1", &seq, 1, 103 * S) == CHAN_SAME);
    /* arrived: from here on another channel comes from the PC app, after two reads */
    CHECK(poll_at(&c, "R2", &seq, 1, 104 * S) == CHAN_SAME);
    ui_readings same = on("R2", seq);
    CHECK(chan_poll(&c, &same, 1, 104 * S) == CHAN_SAME); /* the same read again is not a second one */
    CHECK(poll_at(&c, "R2", &seq, 1, 105 * S) == CHAN_OTHER);
    /* a single odd read changes nothing */
    chan_own(&c, "R2", 5695, 106 * S);
    poll_at(&c, "R2", &seq, 1, 107 * S);
    CHECK(poll_at(&c, "A2", &seq, 1, 108 * S) == CHAN_SAME && poll_at(&c, "R2", &seq, 1, 109 * S) == CHAN_SAME);
    CHECK(poll_at(&c, "A2", &seq, 1, 110 * S) == CHAN_SAME);
    /* the receiver refused our change: its channel counts after 10 s */
    chan_own(&c, "E4", 5645, 200 * S);
    CHECK(poll_at(&c, "R2", &seq, 1, 209 * S) == CHAN_SAME && poll_at(&c, "R2", &seq, 1, 210 * S) == CHAN_SAME);
    CHECK(poll_at(&c, "R2", &seq, 1, 211 * S) == CHAN_OTHER);
    /* no picture, or no status file: nothing is taken over */
    chan_own(&c, "A1", 5865, 300 * S);
    for (int i = 0; i < 5; i++) CHECK(poll_at(&c, "R5", &seq, 0, (320 + (uint64_t)i) * S) == CHAN_SAME);
    ui_readings none = { .seq = ++seq, .scans = 7 };
    CHECK(chan_poll(&c, &none, 1, 330 * S) == CHAN_SAME);

    /* a scan with a result: the receiver's pick is taken over */
    chan_own(&c, "A1", 5865, 400 * S);
    ui_readings r = on("A1", ++seq);
    chan_poll(&c, &r, 1, 401 * S);
    chan_scan(&c, &r, 402 * S);
    r = on("A1", ++seq);
    CHECK(chan_poll(&c, &r, 0, 405 * S) == CHAN_SAME); /* still searching */
    r = on("F4", ++seq); r.scans = 8; r.scan_hit = 1;
    CHECK(chan_poll(&c, &r, 0, 410 * S) == CHAN_SAME); /* no picture yet */
    r.seq = ++seq;
    CHECK(chan_poll(&c, &r, 1, 411 * S) == CHAN_SAME);
    r.seq = ++seq;
    CHECK(chan_poll(&c, &r, 1, 412 * S) == CHAN_OTHER);

    /* a scan without one: back to the old channel, also one outside the grid */
    chan_own(&c, "H3", 5732, 500 * S);
    r = on("H3", ++seq); r.scans = 8;
    chan_poll(&c, &r, 1, 501 * S);
    chan_scan(&c, &r, 502 * S);
    r = on("B7", ++seq); r.scans = 9; r.scan_hit = 0;
    CHECK(chan_poll(&c, &r, 0, 509 * S) == CHAN_SAME);
    CHECK(chan_poll(&c, &r, 1, 510 * S) == CHAN_BACK);
    CHECK(!strcmp(c.name, "H3") && c.mhz == 5732);
    r.seq = ++seq; CHECK(chan_poll(&c, &r, 1, 511 * S) == CHAN_SAME); /* once, and B7 is not taken over */
    r.seq = ++seq; CHECK(chan_poll(&c, &r, 1, 512 * S) == CHAN_SAME);
    r = on("H3", ++seq); r.scans = 9;
    CHECK(chan_poll(&c, &r, 1, 513 * S) == CHAN_SAME);

    /* a scan that never reports: give up after a minute */
    chan_scan(&c, &r, 600 * S);
    r.seq = ++seq;
    CHECK(chan_poll(&c, &r, 1, 659 * S) == CHAN_SAME && chan_poll(&c, &r, 1, 660 * S) == CHAN_SCAN_FAILED);
    CHECK(chan_poll(&c, &r, 1, 661 * S) == CHAN_SAME);
    /* its report comes after all, without a result: its channel is not taken over either */
    r = on("B7", ++seq); r.scans = 10; r.scan_hit = 0;
    CHECK(chan_poll(&c, &r, 0, 670 * S) == CHAN_SAME && chan_poll(&c, &r, 1, 671 * S) == CHAN_BACK);
    for (uint64_t t = 672; t < 680; t++) { r.seq = ++seq; CHECK(chan_poll(&c, &r, 1, t * S) == CHAN_SAME); }
    CHECK(!strcmp(c.name, "H3"));
    /* it reports, but no picture follows: tuning must become possible again */
    chan_scan(&c, &r, 700 * S);
    r.seq = ++seq; r.scans = 11; r.scan_hit = 1;
    CHECK(chan_poll(&c, &r, 0, 759 * S) == CHAN_SAME && chan_poll(&c, &r, 0, 760 * S) == CHAN_SCAN_FAILED);
    CHECK(!c.scan_since);
}

/* ---- drawing ---- */
static struct { int x, y, w, size; char s[64]; } texts[64];
static int n_texts;
static void saw_text(int x, int y, int w, int size, const char *s)
{
    if (n_texts == 64) return;
    texts[n_texts].x = x; texts[n_texts].y = y; texts[n_texts].w = w; texts[n_texts].size = size;
    snprintf(texts[n_texts++].s, sizeof texts[0].s, "%s", s);
}
static int drew(const char *s)
{
    for (int i = 0; i < n_texts; i++) if (!strcmp(texts[i].s, s)) return 1;
    return 0;
}
static int drew_part(const char *s)
{
    for (int i = 0; i < n_texts; i++) if (strstr(texts[i].s, s)) return 1;
    return 0;
}
static int touched(const uint32_t *c, int x0, int y0, int x1, int y1)
{
    for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) if (c[y * 640 + x]) return 1;
    return 0;
}

#define NOTICE40 "MP4 could not start, recording AVI now.."
static uint32_t canvas[640 * 360], second[640 * 360];
static n3_menu g_m;
static hud_view g_hud;
static ui_view view(menu_page_t page)
{
    g_m = ready();
    if (page == MP_LOADING || page == MP_NOSTICK) {
        menu_stick(&g_m, 0, 10 * S);
        menu_key(&g_m, MK_OK, page == MP_LOADING ? 11 * S : 71 * S);
    } else if (page != MP_CLOSED) {
        g_m = at_page(page);
    }
    g_hud = (hud_view){ 3, WARN_NONE, 0 };
    return (ui_view){ .menu = &g_m, .hud = &g_hud, .channel = "A1", .mhz = 5865, .db = -44, .rec_s = -1,
                      .goggles_mv = 7945, .status_line = 1, .clip = "DJI_0005.MP4", .radio = "10 MHz",
                      .value = { "16:9", "120 %", "Off", "NTSC", "Off", "MP4 + HUD", "Quality", "Off", "Dual", "+1" } };
}

static unsigned draw_checked(const ui_view *v, overlay_rect r[3])
{
    /* Into garbage: whatever the last frame left must not show. */
    for (int i = 0; i < 640 * 360; i++) canvas[i] = 0xFF123456u, second[i] = 0xFFABCDEFu;
    n_texts = 0;
    unsigned n = ui_draw(canvas, v, 1, r);
    const int drawn = n_texts;
    overlay_rect again[3] = { { 0 } };
    CHECK(ui_draw(second, v, 1, again) == n && !memcmp(r, again, n * sizeof *r));
    n_texts = drawn;
    CHECK(n <= 3);
    int bad_alpha = 0, outside = 0, differs = 0;
    for (unsigned y = 0; y < 360; y++)
        for (unsigned x = 0; x < 640; x++) {
            int in = 0;
            for (unsigned i = 0; i < n; i++)
                in |= y >= r[i].first && y < r[i].end && x >= r[i].left && x < r[i].right;
            uint32_t p = canvas[y * 640 + x];
            if (in) {
                bad_alpha += p && p >> 24 != 0xFF;
                differs += p != second[y * 640 + x];
                canvas[y * 640 + x] = p;
            } else {
                outside += p != 0xFF123456u;
                canvas[y * 640 + x] = 0; /* not shown on the goggles */
            }
        }
    CHECK(!bad_alpha && !outside && !differs);
    for (unsigned i = 0; i < n; i++) {
        CHECK(r[i].first < r[i].end && r[i].left < r[i].right && r[i].end <= 360 && r[i].right <= 640);
        if (i) CHECK(r[i].first >= r[i - 1].first);
        for (unsigned j = 0; j < i; j++) /* areas never overlap: each is blended on its own */
            CHECK(r[i].first >= r[j].end || r[j].first >= r[i].end || r[i].left >= r[j].right || r[j].left >= r[i].right);
    }
    for (int i = 0; i < drawn; i++) {
        static const int above[3] = { 10, 13, 17 }, below[3] = { 3, 4, 5 };
        int top = texts[i].y - above[texts[i].size], end = texts[i].y + below[texts[i].size], in = 0;
        for (unsigned k = 0; k < n; k++)
            in |= top >= (int)r[k].first && end <= (int)r[k].end && texts[i].x >= (int)r[k].left &&
                  texts[i].x + texts[i].w <= (int)r[k].right;
        if (!in) { failures++; printf("text outside: %s\n", texts[i].s); }
        for (int j = 0; j < i; j++) {
            int jt = texts[j].y - above[texts[j].size], je = texts[j].y + below[texts[j].size];
            if (texts[i].x < texts[j].x + texts[j].w && texts[j].x < texts[i].x + texts[i].w && top < je && jt < end) {
                failures++;
                printf("texts overlap: '%s' and '%s'\n", texts[i].s, texts[j].s);
            }
        }
    }
    return n;
}

static void draw_pages(void)
{
    overlay_rect r[3] = { { 0 } };
    static const int widest[] = { MP_LOADING, MP_NOSTICK, MP_MAIN, MP_CHANNEL, MP_PICTURE, MP_RECORDINGS,
                                  MP_ADVANCED, MP_ASK_SCAN, MP_ASK_LEAVE };
    for (unsigned p = 0; p < sizeof widest / sizeof widest[0]; p++) {
        ui_view v = view((menu_page_t)widest[p]);
        int rows = menu_row_count(g_m.page);
        for (int row = 0; row < (rows ? rows : 1); row++) {
            g_m.row = row;
            v.rec_s = row & 1 ? 5999 : -1;
            unsigned n = draw_checked(&v, r);
            CHECK(n == 2);
            CHECK(r[0].left == 20 && r[0].right <= 310 && r[0].first >= 34 && r[0].end <= 322);
            CHECK(r[1].first == 326 && r[1].end == 350);
            CHECK(!drew_part("...")); /* nothing of ours needs shortening */
        }
        CHECK(drew("Back"));
    }

    ui_view v = view(MP_MAIN);
    draw_checked(&v, r);
    CHECK(drew("Analog") && drew("A1  -44 dB") && drew("Record") && drew("Start") && drew("Leave Analog"));
    v.rec_s = 134;
    draw_checked(&v, r);
    CHECK(drew("Stop 02:14") && drew("02:14"));
    memcpy(second, canvas, sizeof canvas);
    g_m.row = 1;
    draw_checked(&v, r);
    CHECK(memcmp(second, canvas, sizeof canvas)); /* the selected row can be seen */

    v = view(MP_LOADING);
    draw_checked(&v, r);
    CHECK(drew("Loading menu") && !drew_part("%"));
    static uint32_t bar[640 * 360];
    memcpy(bar, canvas, sizeof canvas);
    v.anim_ms = 400;
    draw_checked(&v, r);
    CHECK(memcmp(bar, canvas, sizeof canvas)); /* the bar moves */
    for (v.anim_ms = 0; v.anim_ms < 6000; v.anim_ms += 37) ui_draw(canvas, &v, 1, r); /* and stays in the panel */
    v.anim_ms = 0xFFFFFFFFu;
    draw_checked(&v, r);

    v = view(MP_NOSTICK);
    draw_checked(&v, r);
    CHECK(drew("Record") && drew("The joystick is not available.") && drew("Change channels in the PC app."));
    CHECK(!drew("Channel"));

    v = view(MP_CHANNEL);
    for (int c = 0; c < 40; c++) {
        g_m.band = c / 8; g_m.ch = c % 8;
        draw_checked(&v, r);
    }
    g_m.band = 0; g_m.ch = 4;
    draw_checked(&v, r);
    CHECK(drew("R5  5806 MHz") && drew("Now on A1"));
    /* Band H: shown by name, no cell outlined. */
    memcpy(second, canvas, sizeof canvas);
    g_m.cur_band = -1;
    v.channel = "H3";
    draw_checked(&v, r);
    CHECK(drew("Now on H3") && memcmp(second, canvas, sizeof canvas));

    v = view(MP_RECORDINGS);
    g_m.row = 1;
    v.clip = "Stop recording first";
    draw_checked(&v, r);
    CHECK(drew_part("Stop recording first") && !drew_part("..."));
}

static void draw_hud(void)
{
    overlay_rect r[3] = { { 0 } };
    ui_view v = view(MP_CLOSED);
    CHECK(draw_checked(&v, r) == 1 && r[0].first == 326);
    CHECK(drew("A1") && drew("5865") && drew("Goggles") && drew("7.9 V") && !drew_part(":"));
    CHECK(!touched(canvas, 0, 0, 640, 326));
    v.goggles_mv = 7950;
    draw_checked(&v, r);
    CHECK(drew("7.9 V")); /* never shown higher than it is */
    v.goggles_mv = 8058;
    draw_checked(&v, r);
    CHECK(drew("8.0 V"));
    v.goggles_mv = 0;
    draw_checked(&v, r);
    CHECK(!drew("Goggles") && !touched(canvas, 320, 0, 640, 360));

    for (int b = 0; b <= 4; b++) { /* every number of bars looks different */
        static uint32_t seen[5][640 * 360];
        g_hud.bars = b;
        draw_checked(&v, r);
        memcpy(seen[b], canvas, sizeof canvas);
        for (int o = 0; o < b; o++) CHECK(memcmp(seen[o], seen[b], sizeof canvas));
    }

    v = view(MP_CLOSED);
    v.status_line = 0;
    CHECK(draw_checked(&v, r) == 0);
    v.rec_s = 0;
    CHECK(draw_checked(&v, r) == 1 && drew("00:00") && !drew("A1") && !drew("Goggles"));
    g_hud.warn = WARN_WEAK;
    CHECK(draw_checked(&v, r) == 2 && drew("Weak signal") && drew("00:00"));

    v = view(MP_CLOSED);
    g_hud.warn = WARN_NO_SIGNAL;
    CHECK(draw_checked(&v, r) == 2 && drew("No signal") && r[0].first == 298 && r[0].end == 320);
    CHECK(r[0].left + r[0].right == 640); /* centred */
    g_hud.warn = WARN_NOTICE;
    v.notice = "Saved DJI_0005";
    CHECK(draw_checked(&v, r) == 2 && drew("Saved DJI_0005") && !drew("No signal"));

    /* with the menu open: to the right of the panel, and short enough */
    static const menu_page_t pages[] = { MP_MAIN, MP_CHANNEL, MP_LOADING };
    for (int i = 0; i < 3; i++) {
        v = view(pages[i]);
        g_hud.warn = WARN_NOTICE;
        v.notice = NOTICE40;
        CHECK(sizeof NOTICE40 == 41);
        CHECK(draw_checked(&v, r) == 3 && drew(NOTICE40));
        CHECK(r[1].first == 298 && r[1].left > r[0].right && r[1].right <= 620);
    }
    v = view(MP_CHANNEL);
    g_hud.warn = WARN_NOTICE;
    v.notice = "A notice so long that it can not fit next to the open menu in any way at all";
    draw_checked(&v, r);
    CHECK(drew_part("...") && drew_part("A notice so"));
}

static void draw_card(void)
{
    overlay_rect r[3] = { { 0 } };
    ui_view v = view(MP_CLOSED);
    g_hud.card = 1;
    g_hud.bars = 0;
    CHECK(draw_checked(&v, r) == 2);
    CHECK(drew("No signal on A1") && drew("A1, 5865 MHz?") && touched(canvas, 300, 170, 340, 190));
    CHECK(r[0].left + r[0].right == 640 && r[0].end <= 298);
    v.channel = "H3";
    v.mhz = 0;
    draw_checked(&v, r);
    CHECK(drew("No signal on H3") && !drew_part("MHz"));
    /* The menu is more important than the card; the label takes over. */
    v = view(MP_MAIN);
    g_hud.card = 1;
    CHECK(draw_checked(&v, r) == 3 && drew("No signal") && !drew("No signal on A1"));
}

static void draw_on_picture(void)
{
    /* Without clearing, the picture stays in the rounded corners and everywhere else. */
    ui_view v = view(MP_MAIN);
    overlay_rect r[3] = { { 0 } };
    for (int i = 0; i < 640 * 360; i++) canvas[i] = 0xFF123456u;
    ui_draw(canvas, &v, 0, r);
    int zero = 0;
    for (int i = 0; i < 640 * 360; i++) zero += !canvas[i];
    CHECK(!zero && canvas[r[0].first * 640 + r[0].left] == 0xFF123456u);
}

static void draw_font(void)
{
    CHECK(ui_text_width(UI_TEXT, "") == 0 && ui_text_width(UI_TEXT, "AB") > ui_text_width(UI_TEXT, "A"));
    CHECK(ui_text_width(UI_LARGE, "A1") > ui_text_width(UI_TEXT, "A1"));
    CHECK(ui_text_width(UI_TEXT, "‹") > 0);
    /* characters that are not in the font are skipped, not drawn as something else */
    CHECK(ui_text_width(UI_TEXT, "Aé\x01") == ui_text_width(UI_TEXT, "A"));
    memset(canvas, 0, sizeof canvas);
    ui_text(canvas, 630, 5, UI_LARGE, "WWW", UI_FG, UI_PANEL); /* over two edges: no crash */
    ui_text(canvas, -8, 362, UI_LARGE, "WWW", UI_FG, UI_PANEL);
    CHECK(canvas[0] == 0);
}
static const char *line_of(ui_view v)
{
    static char out[96];
    ui_line(&v, out, sizeof out);
    return out;
}
static void draw_line(void)
{
    n3_menu m = { 0 };
    hud_view h = { 4, WARN_NONE, 0 };
    ui_view v = { .menu = &m, .hud = &h, .channel = "A1", .mhz = 5865, .db = -44, .rec_s = -1, .status_line = 1 };
    CHECK(!strcmp(line_of(v), "A1 5865 | -44 dB"));
    v.rec_s = 134;
    CHECK(!strcmp(line_of(v), "A1 5865 | -44 dB | REC 02:14"));
    h.warn = WARN_WEAK;
    CHECK(!strcmp(line_of(v), "A1 5865 | -44 dB | REC 02:14 | Weak signal"));
    v.status_line = 0;
    CHECK(!strcmp(line_of(v), "REC 02:14 | Weak signal"));
    v.rec_s = -1;
    h.warn = WARN_NO_SIGNAL;
    CHECK(!strcmp(line_of(v), "No signal"));
    h.warn = WARN_NOTICE;
    v.notice = "Saved DJI_0005.MP4";
    CHECK(!strcmp(line_of(v), "Saved DJI_0005.MP4"));
    h.warn = WARN_NONE;
    CHECK(!strcmp(line_of(v), ""));
}
static void suite_draw(void)
{
    draw_line();
    draw_font();
    draw_pages();
    draw_hud();
    draw_card();
    draw_on_picture();
}

int main(int argc, char **argv)
{
    const char *suite = argc > 1 ? argv[1] : "";
    if (!strcmp(suite, "conf")) suite_conf();
    if (!strcmp(suite, "menu")) suite_menu();
    if (!strcmp(suite, "hud")) suite_hud();
    if (!strcmp(suite, "draw")) suite_draw();
    if (!strcmp(suite, "readings")) suite_readings();
    if (!strcmp(suite, "channel")) suite_channel();
    printf("%s: %d checks, %d failed\n", suite, checks, failures);
    return !checks || failures;
}
