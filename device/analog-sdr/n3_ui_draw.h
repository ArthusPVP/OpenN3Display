/* SPDX-License-Identifier: MIT */
/* Draws the in-flight menu, the HUD and the no-signal card on the 640x360 canvas.
 * Every pixel it writes is solid. No files, commands or clock. */
#ifndef N3_UI_DRAW_H
#define N3_UI_DRAW_H
#include <stdio.h>
#include <string.h>
#include "n3_hud.h"
#include "n3_menu.h"
#include "n3_overlay_yuv.h"
#include "n3_ui_font.h"

#ifndef UI_ON_TEXT
#define UI_ON_TEXT(x, y, w, size, s) ((void)0) /* the PC test looks at every text here */
#endif

enum { UI_SMALL, UI_TEXT, UI_LARGE };                     /* 12, 16, 21 px */
#define UI_PANEL 0xFF10151Bu
#define UI_CARD  0xFF1A222Cu
#define UI_CELL  0xFF1D242Cu
#define UI_LINE  0xFF2C353Fu
#define UI_FG    0xFFE8EDF2u
#define UI_MUTED 0xFF9FB0BFu
#define UI_PICK  0xFFF2C94Cu
#define UI_DARK  0xFF14181Du
#define UI_RED   0xFFFF6B63u

#define UI_PANEL_X 20
#define UI_PANEL_Y 34
#define UI_PANEL_W 272
#define UI_GRID_W 290
#define UI_PAD 14
#define UI_HEAD_H 32
#define UI_ROW_H 27
#define UI_FOOT_H 24
#define UI_WARN_Y 298
#define UI_WARN_H 22
#define UI_HUD_Y 326
#define UI_HUD_H 24
#define UI_RIGHT 620

typedef struct {
    const n3_menu *menu; const hud_view *hud;
    const char *channel; unsigned mhz; int db;            /* "A1"; mhz 0: unknown */
    int rec_s, goggles_mv, status_line;                   /* rec_s -1: not recording; mv 0: unknown */
    const char *notice; int notice_bad;                   /* shown with WARN_NOTICE; bad: something failed */
    const char *clip, *radio;                             /* Play clips row; "10 MHz" */
    const char *value[SET_COUNT];
    unsigned anim_ms;
} ui_view;

static const uint32_t k_ui_mhz[MENU_BANDS][MENU_CHANNELS] = {   /* R F E B A */
    { 5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917 },
    { 5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880 },
    { 5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945 },
    { 5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866 },
    { 5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725 },
};

/* ---- text ---- */

/* The next character that is in the font, or NULL at the end. UTF-8; others are skipped. */
static const ui_glyph *ui_next(const char **s, int size)
{
    for (const unsigned char *p = (const unsigned char *)*s; *p; p++) {
        int at = -1, len = 1;
        if (*p >= 32 && *p < 127) at = *p - 32;
        else if (p[0] == 0xE2 && p[1] == 0x80 && (p[2] == 0xB9 || p[2] == 0xBA)) {
            at = 95 + (p[2] == 0xBA);
            len = 3;
        }
        if (at < 0) continue;
        *s = (const char *)p + len;
        return &ui_font[size][at];
    }
    return NULL;
}

static int ui_text_width(int size, const char *s)
{
    int w = 0;
    for (const ui_glyph *g; (g = ui_next(&s, size)); ) w += g->adv;
    return w;
}

/* y is the baseline; bg is the colour already there, for smooth edges. */
static void ui_text(uint32_t *canvas, int x, int y, int size, const char *s, uint32_t fg, uint32_t bg)
{
    uint32_t mix[16];
    for (uint32_t i = 0; i < 16; i++) {
        mix[i] = 0xFF000000u;
        for (int b = 0; b < 24; b += 8)
            mix[i] |= ((((fg >> b) & 255) * i + ((bg >> b) & 255) * (15 - i) + 7) / 15) << b;
    }
    UI_ON_TEXT(x, y, ui_text_width(size, s), size, s);
    for (const ui_glyph *g; (g = ui_next(&s, size)); x += g->adv) {
        uint32_t at = g->at;
        for (int gy = y + g->y; gy < y + g->y + g->h; gy++)
            for (int gx = x + g->x; gx < x + g->x + g->w; gx++, at++) {
                uint32_t cover = (ui_font_bits[at / 8] >> (4 * (at % 8))) & 15;
                if (cover && gx >= 0 && gx < (int)CANVAS_W && gy >= 0 && gy < (int)CANVAS_H)
                    canvas[gy * (int)CANVAS_W + gx] = mix[cover];
            }
    }
}

static void ui_text_right(uint32_t *canvas, int right, int y, int size, const char *s, uint32_t fg, uint32_t bg)
{
    ui_text(canvas, right - ui_text_width(size, s), y, size, s, fg, bg);
}

/* Copies s, shortened with "..." to at most max pixels. */
static void ui_fit(char *out, size_t cap, int size, const char *s, int max)
{
    snprintf(out, cap, "%s", s);
    for (size_t n = strlen(out); n && ui_text_width(size, out) > max; ) {
        n--;
        snprintf(out + n, cap - n, "...");
    }
}

/* ---- boxes ---- */

static void ui_fill(uint32_t *canvas, int x, int y, int w, int h, uint32_t color)
{
    for (int row = y; row < y + h; row++)
        for (int i = 0; i < w; i++) canvas[row * (int)CANVAS_W + x + i] = color;
}

static void ui_round(uint32_t *canvas, int x, int y, int w, int h, uint32_t color)
{
    ui_fill(canvas, x + 2, y, w - 4, 1, color);
    ui_fill(canvas, x + 1, y + 1, w - 2, 1, color);
    ui_fill(canvas, x, y + 2, w, h - 4, color);
    ui_fill(canvas, x + 1, y + h - 2, w - 2, 1, color);
    ui_fill(canvas, x + 2, y + h - 1, w - 4, 1, color);
}

typedef struct { uint32_t *canvas; overlay_rect *out; unsigned n; int clear; } ui_areas;
static void ui_area(ui_areas *a, int x, int y, int w, int h)
{
    for (int row = y; a->clear && row < y + h; row++)
        memset(a->canvas + row * (int)CANVAS_W + x, 0, (size_t)w * sizeof *a->canvas);
    a->out[a->n++] = (overlay_rect){ (unsigned)y, (unsigned)(y + h), (unsigned)x, (unsigned)(x + w) };
}

/* ---- menu panel ---- */

typedef struct { const char *key, *does; } ui_hint;

static void ui_time(char out[16], int s)
{
    snprintf(out, 16, "%02d:%02d", s / 60 % 100, s % 60);
}

/* Panel with title, right-hand note and key hints. Returns the y below the title. */
static int ui_panel(ui_areas *a, int w, int body_h, const char *title, const char *note, const ui_hint *hints)
{
    uint32_t *c = a->canvas;
    const int x = UI_PANEL_X, y = UI_PANEL_Y, h = UI_HEAD_H + body_h + UI_FOOT_H;
    ui_area(a, x, y, w, h);
    ui_round(c, x, y, w, h, UI_PANEL);
    ui_text(c, x + UI_PAD, y + 22, UI_TEXT, title, UI_FG, UI_PANEL);
    ui_text_right(c, x + w - UI_PAD, y + 22, UI_SMALL, note, UI_MUTED, UI_PANEL);
    int hx = x + UI_PAD;
    for (; hints->key; hints++) {
        ui_text(c, hx, y + h - 9, UI_SMALL, hints->key, UI_FG, UI_PANEL);
        hx += ui_text_width(UI_SMALL, hints->key) + 4;
        ui_text(c, hx, y + h - 9, UI_SMALL, hints->does, UI_MUTED, UI_PANEL);
        hx += ui_text_width(UI_SMALL, hints->does) + 12;
    }
    return y + UI_HEAD_H;
}

static void ui_row(uint32_t *c, int y, const char *label, const char *value, int selected)
{
    const uint32_t bg = selected ? UI_PICK : UI_PANEL;
    const int right = UI_PANEL_X + UI_PANEL_W - UI_PAD;
    if (selected) ui_round(c, UI_PANEL_X + 6, y, UI_PANEL_W - 12, UI_ROW_H, bg);
    ui_text(c, UI_PANEL_X + UI_PAD, y + 19, UI_TEXT, label, selected ? UI_DARK : UI_FG, bg);
    char fit[64];
    ui_fit(fit, sizeof fit, UI_TEXT, value, right - (UI_PANEL_X + UI_PAD + ui_text_width(UI_TEXT, label) + 8));
    ui_text_right(c, right, y + 19, UI_TEXT, fit, selected ? UI_DARK : UI_MUTED, bg);
}

static const char *ui_record_value(const ui_view *v, char out[32])
{
    char t[16];
    if (v->rec_s < 0) return "Start";
    ui_time(t, v->rec_s);
    snprintf(out, 32, "Stop %s", t);
    return out;
}

static void ui_main_page(ui_areas *a, const ui_view *v, const char *note)
{
    static const char *labels[MAIN_ROWS] = { "Record", "Channel", "Find my channel", "Picture", "Recordings",
                                             "Advanced", "Leave Analog" };
    static const ui_hint hints[] = { { "OK", "select" }, { "Back", "close" }, { 0 } };
    char rec[32], ch[32];
    int y = ui_panel(a, UI_PANEL_W, MAIN_ROWS * UI_ROW_H + 8, "Analog", note, hints);
    snprintf(ch, sizeof ch, "%s ›", v->channel);
    for (int i = 0; i < MAIN_ROWS; i++, y += UI_ROW_H) {
        if (i == MAIN_LEAVE) {
            ui_fill(a->canvas, UI_PANEL_X + UI_PAD, y + 3, UI_PANEL_W - 2 * UI_PAD, 1, UI_LINE);
            y += 8;
        }
        const char *value = i == MAIN_RECORD ? ui_record_value(v, rec) : i == MAIN_CHANNEL ? ch
                          : i == MAIN_SCAN ? "Scan" : i == MAIN_LEAVE ? "" : "›";
        ui_row(a->canvas, y, labels[i], value, i == v->menu->row);
    }
}

static void ui_settings_page(ui_areas *a, const ui_view *v)
{
    static const char *labels[] = {
        [SET_ASPECT] = "Shape", [SET_SATURATION] = "Colour", [SET_BW] = "Black and white",
        [SET_STANDARD] = "Video system", [SET_STATUS_LINE] = "Status line", [SET_FORMAT] = "Format",
        [SET_DECODER] = "Decoder", [SET_AUTOLEVEL] = "Auto level", [SET_ANTENNA] = "Antenna",
        [SET_VSIGN] = "NTSC V-sign", [ROW_CLIPS] = "Play clips", [ROW_RADIO_WIDTH] = "Radio width",
    };
    static const ui_hint change[] = { { "‹ ›", "change" }, { "Back", "menu" }, { 0 } };
    static const ui_hint clips[] = { { "‹ ›", "pick" }, { "OK", "play" }, { "Back", "menu" }, { 0 } };
    static const ui_hint fixed[] = { { "Back", "menu" }, { 0 } };
    const menu_page_t page = v->menu->page;
    const int rows = menu_row_count(page), picked = menu_row_kind(page, v->menu->row);
    const ui_hint *hints = picked == ROW_RADIO_WIDTH ? fixed : picked == ROW_CLIPS ? clips : change;
    int y = ui_panel(a, UI_PANEL_W, rows * UI_ROW_H,
                     page == MP_PICTURE ? "Picture" : page == MP_RECORDINGS ? "Recordings" : "Advanced", "", hints);
    for (int i = 0; i < rows; i++, y += UI_ROW_H) {
        const int kind = menu_row_kind(page, i), selected = i == v->menu->row;
        const char *value = kind == ROW_CLIPS ? v->clip : kind == ROW_RADIO_WIDTH ? v->radio : v->value[kind];
        char arrows[64];
        if (selected && kind < SET_COUNT) {
            snprintf(arrows, sizeof arrows, "‹ %s ›", value);
            value = arrows;
        }
        ui_row(a->canvas, y, labels[kind], value, selected);
    }
}

static void ui_channel_page(ui_areas *a, const ui_view *v)
{
    const n3_menu *m = v->menu;
    uint32_t *c = a->canvas;
    char note[32], name[32], keep[32];
    snprintf(note, sizeof note, "Now on %s", v->channel);
    snprintf(keep, sizeof keep, "keep %s", v->channel);
    const ui_hint hints[] = { { "OK", "switch to it" }, { "Back", keep }, { 0 } };
    int y = ui_panel(a, UI_GRID_W, MENU_BANDS * UI_ROW_H + 28, "Channel", note, hints);
    for (int b = 0; b < MENU_BANDS; b++, y += UI_ROW_H) {
        const char band[2] = { "RFEBA"[b], 0 };
        ui_text(c, UI_PANEL_X + UI_PAD, y + 18, UI_TEXT, band, UI_MUTED, UI_PANEL);
        for (int ch = 0; ch < MENU_CHANNELS; ch++) {
            const int x = UI_PANEL_X + UI_PAD + 20 + ch * 31, cursor = b == m->band && ch == m->ch;
            const int tuned = b == m->cur_band && ch == m->cur_ch;
            const char digit[2] = { (char)('1' + ch), 0 };
            const uint32_t bg = cursor ? UI_PICK : UI_CELL;
            ui_round(c, x, y, 28, 24, cursor || tuned ? UI_PICK : UI_CELL);
            if (tuned && !cursor) ui_round(c, x + 1, y + 1, 26, 22, UI_CELL);
            ui_text(c, x + (28 - ui_text_width(UI_TEXT, digit)) / 2, y + 18, UI_TEXT, digit,
                    cursor ? UI_DARK : tuned ? UI_PICK : UI_FG, bg);
        }
    }
    snprintf(name, sizeof name, "%c%d  %u MHz", "RFEBA"[m->band], m->ch + 1, (unsigned)k_ui_mhz[m->band][m->ch]);
    ui_text(c, UI_PANEL_X + UI_PAD, y + 21, UI_LARGE, name, UI_FG, UI_PANEL);
}

/* Loading, no joystick and the two questions: a title and a few lines. */
static void ui_text_page(ui_areas *a, const ui_view *v, const char *note)
{
    static const ui_hint close[] = { { "Back", "close" }, { 0 } };
    static const ui_hint pick[] = { { "OK", "select" }, { "Back", "close" }, { 0 } };
    static const ui_hint scan[] = { { "OK", "search" }, { "Back", "no" }, { 0 } };
    static const ui_hint leave[] = { { "OK", "leave" }, { "Back", "no" }, { 0 } };
    const menu_page_t page = v->menu->page;
    uint32_t *c = a->canvas;
    const int x = UI_PANEL_X + UI_PAD, w = UI_PANEL_W - 2 * UI_PAD;
    if (page == MP_LOADING) {
        const int y = ui_panel(a, UI_PANEL_W, 70, "Analog", note, close), part = 80, way = w - part;
        int at = (int)(v->anim_ms / 8 % (unsigned)(2 * way));
        if (at > way) at = 2 * way - at;
        ui_text(c, x, y + 19, UI_TEXT, "Loading menu", UI_FG, UI_PANEL);
        ui_fill(c, x, y + 34, w, 5, UI_LINE);
        ui_fill(c, x + at, y + 34, part, 5, UI_PICK);
        ui_text(c, x, y + 60, UI_SMALL, "Your video keeps running", UI_MUTED, UI_PANEL);
        return;
    }
    const int nostick = page == MP_NOSTICK, row = nostick ? UI_ROW_H + 4 : 0;
    const int y = ui_panel(a, UI_PANEL_W, row + 52,
                           nostick ? "Analog" : page == MP_ASK_SCAN ? "Find my channel?" : "Leave Analog?",
                           nostick ? note : "", nostick ? pick : page == MP_ASK_SCAN ? scan : leave);
    char rec[32];
    if (nostick) ui_row(c, y, "Record", ui_record_value(v, rec), 1);
    static const char *text[3][2] = {
        { "The joystick is not available.", "Change channels in the PC app." },
        { "The picture goes away while", "the goggles search." },
        { "The picture goes away and the", "normal DJI screen returns." },
    };
    const char **lines = text[nostick ? 0 : page == MP_ASK_SCAN ? 1 : 2];
    ui_text(c, x, y + row + 18, UI_TEXT, lines[0], UI_MUTED, UI_PANEL);
    ui_text(c, x, y + row + 38, UI_TEXT, lines[1], UI_MUTED, UI_PANEL);
}

/* ---- HUD ---- */

static void ui_card(ui_areas *a, const ui_view *v)
{
    uint32_t *c = a->canvas;
    const int w = 300, h = 124, x = ((int)CANVAS_W - w) / 2, y = ((int)CANVAS_H - h) / 2, tx = x + 18;
    char line[64];
    ui_area(a, x, y, w, h);
    ui_round(c, x, y, w, h, UI_CARD);
    snprintf(line, sizeof line, "No signal on %s", v->channel);
    ui_text(c, tx, y + 34, UI_LARGE, line, UI_FG, UI_CARD);
    ui_text(c, tx, y + 60, UI_TEXT, v->mhz ? "Is your drone on, and set to" : "Is your drone on?", UI_MUTED, UI_CARD);
    if (v->mhz) {
        snprintf(line, sizeof line, "%s, %u MHz?", v->channel, v->mhz);
        ui_text(c, tx, y + 80, UI_TEXT, line, UI_MUTED, UI_CARD);
    }
    ui_text(c, tx, y + 108, UI_TEXT, "OK", UI_FG, UI_CARD);
    ui_text(c, tx + ui_text_width(UI_TEXT, "OK") + 8, y + 108, UI_TEXT, "menu or scan", UI_MUTED, UI_CARD);
}

/* Centred in what the panel leaves free. */
static void ui_warning(ui_areas *a, const char *s, uint32_t fg, uint32_t bg, int panel_right)
{
    const int lo = panel_right ? panel_right + 10 : 20, pad = 12, max = UI_RIGHT - lo - 2 * pad;
    const int size = ui_text_width(UI_TEXT, s) <= max ? UI_TEXT : UI_SMALL;
    char fit[96];
    ui_fit(fit, sizeof fit, size, s, max);
    int w = ui_text_width(size, fit) + 2 * pad;
    w += w & 1;
    const int x = (lo + UI_RIGHT - w) / 2;
    ui_area(a, x, UI_WARN_Y, w, UI_WARN_H);
    ui_round(a->canvas, x, UI_WARN_Y, w, UI_WARN_H, bg);
    ui_text(a->canvas, x + pad, UI_WARN_Y + (size == UI_TEXT ? 17 : 15), size, fit, fg, bg);
}

static void ui_corners(ui_areas *a, const ui_view *v)
{
    uint32_t *c = a->canvas;
    const int y = UI_HUD_Y, base = y + 18, gap = 10;
    char mhz[16] = "", rec[16] = "", volts[16] = "";
    int chan_w = 0, rec_w = 0, volt_w = 0;
    const int show_volts = v->status_line && v->goggles_mv > 0;
    if (v->status_line) {
        if (v->mhz) snprintf(mhz, sizeof mhz, "%u", v->mhz);
        chan_w = 9 + 19 + 8 + ui_text_width(UI_TEXT, v->channel) + (v->mhz ? 7 : 0) + ui_text_width(UI_SMALL, mhz) + 10;
    }
    if (v->rec_s >= 0) {
        ui_time(rec, v->rec_s);
        rec_w = 10 + 8 + 6 + ui_text_width(UI_TEXT, rec) + 10;
    }
    if (show_volts) {
        snprintf(volts, sizeof volts, "%d.%d V", v->goggles_mv / 1000, v->goggles_mv / 100 % 10);
        volt_w = 10 + ui_text_width(UI_SMALL, "Goggles") + 7 + ui_text_width(UI_TEXT, volts) + 10;
    }
    if (!chan_w && !rec_w && !volt_w) return;
    const int rec_x = UI_PANEL_X + (chan_w ? chan_w + gap : 0);
    const int right = volt_w ? UI_RIGHT : rec_w ? rec_x + rec_w : UI_PANEL_X + chan_w;
    ui_area(a, UI_PANEL_X, y, right - UI_PANEL_X, UI_HUD_H);
    if (chan_w) {
        int x = UI_PANEL_X;
        ui_round(c, x, y, chan_w, UI_HUD_H, UI_PANEL);
        x += 9;
        for (int i = 0; i < 4; i++)
            ui_fill(c, x + i * 5, base - 4 - 3 * i, 4, 4 + 3 * i,
                    i >= v->hud->bars ? 0xFF3A444Fu : v->hud->bars == 1 ? UI_PICK : UI_FG);
        x += 19 + 8;
        ui_text(c, x, base, UI_TEXT, v->channel, UI_FG, UI_PANEL);
        if (v->mhz) ui_text(c, x + ui_text_width(UI_TEXT, v->channel) + 7, base, UI_SMALL, mhz, UI_MUTED, UI_PANEL);
    }
    if (rec_w) {
        ui_round(c, rec_x, y, rec_w, UI_HUD_H, UI_PANEL);
        ui_round(c, rec_x + 10, y + 8, 8, 8, UI_RED);
        ui_text(c, rec_x + 24, base, UI_TEXT, rec, UI_FG, UI_PANEL);
    }
    if (volt_w) {
        const int x = UI_RIGHT - volt_w;
        ui_round(c, x, y, volt_w, UI_HUD_H, UI_PANEL);
        ui_text(c, x + 10, base, UI_SMALL, "Goggles", UI_MUTED, UI_PANEL);
        ui_text_right(c, UI_RIGHT - 10, base, UI_TEXT, volts, UI_FG, UI_PANEL);
    }
}

/* The HUD as one line of text, for the Quality decoder's direct path, which has no canvas. */
static void ui_line(const ui_view *v, char *out, size_t cap)
{
    char part[4][64] = { "", "", "", "" };
    if (v->status_line) {
        if (v->mhz) snprintf(part[0], sizeof part[0], "%s %u", v->channel, v->mhz);
        else snprintf(part[0], sizeof part[0], "%s", v->channel);
        snprintf(part[1], sizeof part[1], "%d dB", v->db);
    }
    if (v->rec_s >= 0) {
        char t[16];
        ui_time(t, v->rec_s);
        snprintf(part[2], sizeof part[2], "REC %s", t);
    }
    const hud_warn warn = v->hud->warn;
    snprintf(part[3], sizeof part[3], "%s", warn == WARN_NOTICE && v->notice ? v->notice
             : warn == WARN_NO_SIGNAL ? "No signal" : warn == WARN_WEAK ? "Weak signal" : "");
    out[0] = 0;
    for (size_t i = 0, n = 0; i < 4 && n < cap; i++)
        if (part[i][0]) n += (size_t)snprintf(out + n, cap - n, "%s%s", n ? " | " : "", part[i]);
}

/* Draws everything and returns the areas in use, topmost first. clear: the canvas is an
 * overlay, so what is not drawn inside an area becomes transparent. Without it the canvas
 * already holds the picture, which stays. */
static unsigned ui_draw(uint32_t *canvas, const ui_view *v, int clear, overlay_rect out[3])
{
    ui_areas a = { canvas, out, 0, clear };
    const menu_page_t page = v->menu->page;
    char note[32];
    snprintf(note, sizeof note, "%s  %d dB", v->channel, v->db);
    switch (page) {
    case MP_CLOSED: if (v->hud->card) ui_card(&a, v); break;
    case MP_MAIN: ui_main_page(&a, v, note); break;
    case MP_CHANNEL: ui_channel_page(&a, v); break;
    case MP_PICTURE: case MP_RECORDINGS: case MP_ADVANCED: ui_settings_page(&a, v); break;
    default: ui_text_page(&a, v, note); break;
    }
    const int panel_right = page == MP_CLOSED ? 0 : (int)out[0].right;
    hud_warn warn = v->hud->warn;
    if (warn == WARN_NONE && v->hud->card && page != MP_CLOSED) warn = WARN_NO_SIGNAL;
    if (warn == WARN_NOTICE && v->notice)
        ui_warning(&a, v->notice, v->notice_bad ? UI_DARK : UI_FG, v->notice_bad ? UI_RED : UI_PANEL, panel_right);
    else if (warn == WARN_NO_SIGNAL) ui_warning(&a, "No signal", UI_DARK, UI_RED, panel_right);
    else if (warn == WARN_WEAK) ui_warning(&a, "Weak signal", UI_DARK, UI_PICK, panel_right);
    ui_corners(&a, v);
    return a.n;
}
#endif
