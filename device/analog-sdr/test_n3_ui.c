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
    CHECK(act(&m, MK_OK, 103 * S + 499000) == ACT_NONE && m.page == MP_MAIN);
    CHECK(act(&m, MK_OK, 103 * S + 500000) == ACT_RECORD);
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
    a = menu_key(&m, MK_OK, 1 * S);
    CHECK(a.act == ACT_TUNE && a.band == 0 && a.ch == 0);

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
#define MS 1000ULL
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

int main(int argc, char **argv)
{
    const char *suite = argc > 1 ? argv[1] : "";
    if (!strcmp(suite, "conf")) suite_conf();
    if (!strcmp(suite, "menu")) suite_menu();
    if (!strcmp(suite, "hud")) suite_hud();
    printf("%s: %d checks, %d failed\n", suite, checks, failures);
    return !checks || failures;
}
