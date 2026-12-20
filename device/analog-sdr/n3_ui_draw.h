/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The in-flight menu, the HUD and the cards. No files, commands or clock.
 *
 * Positions are in units of a 640x360 layout, but nothing is drawn at that size: ui_draw()
 * lists boxes and texts, and ui_compose() puts them on the finished 1920x1080 picture row by
 * row, so letters and round corners use every pixel of the display. A 640x360 drawing that is
 * enlarged afterwards shows each pixel as a block of 3x3 (user report, 2026-12-15). */
#ifndef N3_UI_DRAW_H
#define N3_UI_DRAW_H
#include <stdio.h>
#include <string.h>
#include "n3_hud.h"
#include "n3_menu.h"
#include "n3_overlay_yuv.h"
#include "n3_ui_font.h"
#include "n3_ui_icons.h"

#ifndef UI_ON_TEXT
#define UI_ON_TEXT(x, y, w, size, s) ((void)0) /* the PC test looks at every text here */
#endif

/* Barlow Medium 10, 12, 13 units, Bold 13 and 17 units high (n3_ui_font.h, in this order) */
enum { UI_LABEL, UI_STATUS, UI_BODY, UI_VALUE, UI_TITLE, UI_FONTS };
#define UI_SCALE 3                                        /* display pixels per unit; the font has it built in */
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
    unsigned searching;                                   /* MHz the receiver looks at now; 0: no search */
    int rec_s, goggles_mv, status_line;                   /* rec_s -1: not recording; mv 0: unknown */
    const char *notice; int notice_bad;                   /* shown with WARN_NOTICE; bad: something failed */
    const char *clip;                                     /* Play clips row */
    const char *value[SET_COUNT];
    unsigned anim_ms;
} ui_view;

/* ---- the list ---- */

typedef struct {
    short x, y, w, h;             /* display pixels; for text y is the top of the tallest letter */
    uint8_t text, size, r;        /* r: corner radius of a box, in units */
    overlay_px color;
    char s[96];
} ui_item;
#define UI_ITEMS 128
#define UI_AREAS 3
typedef struct {
    overlay_rect area[UI_AREAS];  /* in units, topmost first; every item is inside one */
    unsigned areas, count;
    ui_item item[UI_ITEMS];
} ui_list;

static ui_item *ui_add(ui_list *l, int x, int y, int w, int h, uint32_t color)
{
    static ui_item full;
    ui_item *it = l->count < UI_ITEMS ? &l->item[l->count++] : &full;
    *it = (ui_item){ .x = (short)x, .y = (short)y, .w = (short)w, .h = (short)h, .color = overlay_px_of(color) };
    return it;
}

static void ui_area(ui_list *l, int x, int y, int w, int h)
{
    if (l->areas < UI_AREAS)
        l->area[l->areas++] = (overlay_rect){ (unsigned)y, (unsigned)(y + h), (unsigned)x, (unsigned)(x + w) };
}

static void ui_fill(ui_list *l, int x, int y, int w, int h, uint32_t color)
{
    ui_add(l, x * UI_SCALE, y * UI_SCALE, w * UI_SCALE, h * UI_SCALE, color);
}

#define UI_RADIUS 4
static uint8_t ui_corner[UI_RADIUS + 1][UI_RADIUS * UI_SCALE][UI_RADIUS * UI_SCALE]; /* cover 0..16 of the top left corner */

static void ui_rounded(ui_list *l, int x, int y, int w, int h, int r, uint32_t color)
{
    const int px = r * UI_SCALE;
    /* Made on first use. The recorder's thread may do the same: each value is stored once, finished. */
    for (int j = 0; j < px && !ui_corner[r][px - 1][px - 1]; j++)
        for (int i = 0; i < px; i++) {
            int in = 0;
            for (int s = 0; s < 16; s++) { /* 16 points in each pixel, in 1/8 pixels from the centre */
                const int dx = 8 * (px - i) - 2 * (s & 3) - 1, dy = 8 * (px - j) - 2 * (s >> 2) - 1;
                in += dx * dx + dy * dy <= 64 * px * px;
            }
            ui_corner[r][j][i] = (uint8_t)in;
        }
    ui_fill(l, x, y, w, h, color);
    if (l->count <= UI_ITEMS && l->count) l->item[l->count - 1].r = (uint8_t)r;
}

static void ui_round(ui_list *l, int x, int y, int w, int h, uint32_t color)
{
    ui_rounded(l, x, y, w, h, 3, color);
}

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

static int ui_text_px(int size, const char *s)
{
    int w = 0;
    for (const ui_glyph *g; (g = ui_next(&s, size)); ) w += g->adv;
    return w;
}

static int ui_text_width(int size, const char *s)
{
    return (ui_text_px(size, s) + UI_SCALE - 1) / UI_SCALE;
}

/* Rows above and below the baseline that any letter of a size reaches, in display pixels. */
static const short ui_up[UI_FONTS] = { 24, 29, 32, 32, 41 }, ui_down[UI_FONTS] = { 7, 8, 9, 9, 11 };

static void ui_text_at(ui_list *l, int px, int y, int size, const char *s, uint32_t color)
{
    ui_item *it = ui_add(l, px, y * UI_SCALE - ui_up[size], ui_text_px(size, s), ui_up[size] + ui_down[size], color);
    it->text = 1;
    it->size = (uint8_t)size;
    snprintf(it->s, sizeof it->s, "%s", s);
    UI_ON_TEXT(px / UI_SCALE, y, ui_text_width(size, s), size, s);
}

/* Width of an icon, in units. */
static int ui_icon_w(int icon)
{
    return icon >= 0 && icon < UI_ICONS ? (ui_icon[icon].w + UI_SCALE - 1) / UI_SCALE : 0;
}

/* An icon, its left edge at x and its middle on row cy (units). One item. */
static void ui_icon_at(ui_list *l, int x, int cy, int icon, uint32_t color)
{
    if (icon < 0 || icon >= UI_ICONS) return;
    const ui_glyph *g = &ui_icon[icon];
    ui_item *it = ui_add(l, x * UI_SCALE, cy * UI_SCALE + g->y, g->w, g->h, color);
    it->text = 2;
    it->s[0] = (char)icon;
}

/* y is the baseline. */
static void ui_text(ui_list *l, int x, int y, int size, const char *s, uint32_t color)
{
    ui_text_at(l, x * UI_SCALE, y, size, s, color);
}

static void ui_text_right(ui_list *l, int right, int y, int size, const char *s, uint32_t color)
{
    ui_text_at(l, right * UI_SCALE - ui_text_px(size, s), y, size, s, color);
}

/* Copies s, shortened with "..." to at most max units. */
static void ui_fit(char *out, size_t cap, int size, const char *s, int max)
{
    snprintf(out, cap, "%s", s);
    for (size_t n = strlen(out); n && ui_text_width(size, out) > max; ) {
        n--;
        snprintf(out + n, cap - n, "...");
    }
}

/* ---- onto the picture ---- */

static inline uint8_t ui_mix(uint8_t under, uint8_t color, int w) /* w 0..256 */
{
    return (uint8_t)(under + (((color - under) * w + 128) >> 8));
}

/* Cover 0..16 of one pixel of a box; dx and dy from its top left corner. */
static inline int ui_box_cover(const ui_item *it, int dx, int dy)
{
    const int r = it->r * UI_SCALE;
    if (dx < 0 || dy < 0 || dx >= it->w || dy >= it->h) return 0;
    if (dx >= it->w - r) dx = it->w - 1 - dx;
    if (dy >= it->h - r) dy = it->h - 1 - dy;
    return dx < r && dy < r ? ui_corner[it->r][dy][dx] : 16;
}

static void ui_box_y(uint8_t *out, const ui_item *it, int dy)
{
    const int r = it->r * UI_SCALE;
    uint8_t *row = out + it->x;
    for (int i = 0; i < r; i++) {
        const int w = 16 * ui_box_cover(it, i, dy);
        row[i] = ui_mix(row[i], it->color.y, w);
        row[it->w - 1 - i] = ui_mix(row[it->w - 1 - i], it->color.y, w);
    }
    memset(row + r, it->color.y, (size_t)(it->w - 2 * r));
}

/* dy: of the upper of the two rows that share the colour row; -1 when only the lower is inside. */
static void ui_box_uv(uint8_t *out, const ui_item *it, int dy)
{
    const int r = it->r * UI_SCALE, end = it->x + it->w;
    const int inner0 = (it->x + r + 1) & ~1, inner1 = (end - r) & ~1;
    const int solid = 128 * ((dy >= 0) + (dy + 1 < it->h));
    for (int x = it->x & ~1; x < end; x += 2) {
        if (x == inner0 && inner1 > inner0) {
            if (solid == 256)
                for (; x < inner1; x += 2) out[x] = it->color.cb, out[x + 1] = it->color.cr;
            else
                for (; x < inner1; x += 2) {
                    out[x] = ui_mix(out[x], it->color.cb, solid);
                    out[x + 1] = ui_mix(out[x + 1], it->color.cr, solid);
                }
            if (x >= end) break;
        }
        const int dx = x - it->x;
        const int w = 4 * (ui_box_cover(it, dx, dy) + ui_box_cover(it, dx + 1, dy) +
                           ui_box_cover(it, dx, dy + 1) + ui_box_cover(it, dx + 1, dy + 1));
        out[x] = ui_mix(out[x], it->color.cb, w);
        out[x + 1] = ui_mix(out[x + 1], it->color.cr, w);
    }
}

/* Cover 0..15 of one pixel of a letter or an icon. */
static inline int ui_ink(const ui_glyph *g, const uint32_t *bits, int gx, int gy)
{
    if (gx < 0 || gy < 0 || gx >= g->w || gy >= g->h) return 0;
    const uint32_t at = g->at + (uint32_t)(gy * g->w + gx);
    return (int)((bits[at / 8] >> (4 * (at % 8))) & 15);
}

/* Row gy of one glyph, its left edge at display pixel x0. */
static void ui_glyph_row(uint8_t *out, const ui_glyph *g, const uint32_t *bits, int x0, int gy, int chroma,
                         overlay_px color)
{
    const int width = (int)CANVAS_W * UI_SCALE;
    if (gy + chroma < 0 || gy >= g->h) return;
    if (!chroma) {
        uint32_t at = g->at + (uint32_t)(gy * g->w);
        for (int x = x0; x < x0 + g->w; x++, at++) {
            const int ink = (int)((bits[at / 8] >> (4 * (at % 8))) & 15);
            if (!ink || x < 0 || x >= width) continue;
            out[x] = ink == 15 ? color.y : ui_mix(out[x], color.y, 17 * ink);
        }
        return;
    }
    for (int x = x0 & ~1; x < x0 + g->w; x += 2) {
        const int gx = x - x0;
        const int ink = ui_ink(g, bits, gx, gy) + ui_ink(g, bits, gx + 1, gy) + ui_ink(g, bits, gx, gy + 1) +
                        ui_ink(g, bits, gx + 1, gy + 1);
        if (!ink || x < 0 || x >= width) continue;
        out[x] = ui_mix(out[x], color.cb, ink * 256 / 60);
        out[x + 1] = ui_mix(out[x + 1], color.cr, ink * 256 / 60);
    }
}

/* A text item (text 1) or an icon (text 2: its number in s[0], y the icon's top row). */
static void ui_text_row(uint8_t *out, const ui_item *it, int dy, int chroma)
{
    if (it->text == 2) {
        if ((uint8_t)it->s[0] < UI_ICONS)
            ui_glyph_row(out, &ui_icon[(uint8_t)it->s[0]], ui_icon_bits, it->x, dy, chroma, it->color);
        return;
    }
    const char *s = it->s;
    int pen = it->x;
    for (const ui_glyph *g; (g = ui_next(&s, it->size)); pen += g->adv)
        ui_glyph_row(out, g, ui_font_bits, pen + g->x, dy - ui_up[it->size] - g->y, chroma, it->color);
}

/* Something is on display row y, or on the colour row of rows y and y + 1. */
static int ui_on_row(const ui_list *l, int y, int chroma)
{
    for (unsigned i = 0; i < l->areas; i++)
        if (y + chroma >= (int)l->area[i].first * UI_SCALE && y < (int)l->area[i].end * UI_SCALE) return 1;
    return 0;
}

/* A cubic_overlay: puts the list on such a row. Only reads the list, so several threads may
 * work on different rows. It reads the row too: give it one in ordinary memory, never the
 * display's own, which is not cached (13 instead of 59 fps, bench 2026-12-10). */
static void ui_compose(uint8_t *out, int y, int chroma, const void *context)
{
    const ui_list *l = context;
    if (!ui_on_row(l, y, chroma)) return;
    for (const ui_item *it = l->item, *end = it + l->count; it < end; it++) {
        const int dy = y - it->y;
        if (dy + chroma < 0 || dy >= it->h) continue;
        if (it->text) ui_text_row(out, it, dy, chroma);
        else if (chroma) ui_box_uv(out, it, dy);
        else ui_box_y(out, it, dy);
    }
}

/* ---- menu panel ---- */

typedef struct { const char *key, *does; } ui_hint;

static void ui_time(char out[16], int s)
{
    snprintf(out, 16, "%02d:%02d", s / 60 % 100, s % 60);
}

/* Panel with title, right-hand note and key hints. Returns the y below the title. */
static int ui_panel(ui_list *l, int w, int body_h, const char *title, const char *note, const ui_hint *hints)
{
    const int x = UI_PANEL_X, y = UI_PANEL_Y, h = UI_HEAD_H + body_h + UI_FOOT_H;
    ui_area(l, x, y, w, h);
    ui_round(l, x, y, w, h, UI_PANEL);
    ui_text(l, x + UI_PAD, y + 22, UI_BODY, title, UI_FG);
    ui_text_right(l, x + w - UI_PAD, y + 22, UI_LABEL, note, UI_MUTED);
    int hx = x + UI_PAD;
    for (; hints->key; hints++) {
        ui_text(l, hx, y + h - 9, UI_LABEL, hints->key, UI_FG);
        hx += ui_text_width(UI_LABEL, hints->key) + 4;
        ui_text(l, hx, y + h - 9, UI_LABEL, hints->does, UI_MUTED);
        hx += ui_text_width(UI_LABEL, hints->does) + 12;
    }
    return y + UI_HEAD_H;
}

static void ui_row(ui_list *l, int y, const char *label, const char *value, int selected)
{
    const int right = UI_PANEL_X + UI_PANEL_W - UI_PAD;
    if (selected) ui_round(l, UI_PANEL_X + 6, y, UI_PANEL_W - 12, UI_ROW_H, UI_PICK);
    ui_text(l, UI_PANEL_X + UI_PAD, y + 19, UI_BODY, label, selected ? UI_DARK : UI_FG);
    char fit[64];
    ui_fit(fit, sizeof fit, UI_BODY, value, right - (UI_PANEL_X + UI_PAD + ui_text_width(UI_BODY, label) + 8));
    ui_text_right(l, right, y + 19, UI_BODY, fit, selected ? UI_DARK : UI_MUTED);
}

static const char *ui_record_value(const ui_view *v, char out[32])
{
    char t[16];
    if (v->rec_s < 0) return "Start";
    ui_time(t, v->rec_s);
    snprintf(out, 32, "Stop %s", t);
    return out;
}

static void ui_main_page(ui_list *l, const ui_view *v, const char *note)
{
    static const char *labels[MAIN_ROWS] = { "Record", "Channel", "Find my channel", "Picture", "Recordings",
                                             "Advanced", "Leave Analog" };
    static const ui_hint hints[] = { { "OK", "select" }, { "Back", "close" }, { 0 } };
    char rec[32], ch[32];
    int y = ui_panel(l, UI_PANEL_W, MAIN_ROWS * UI_ROW_H + 8, "Analog", note, hints);
    snprintf(ch, sizeof ch, "%s ›", v->channel);
    for (int i = 0; i < MAIN_ROWS; i++, y += UI_ROW_H) {
        if (i == MAIN_LEAVE) {
            ui_fill(l, UI_PANEL_X + UI_PAD, y + 3, UI_PANEL_W - 2 * UI_PAD, 1, UI_LINE);
            y += 8;
        }
        const char *value = i == MAIN_RECORD ? ui_record_value(v, rec) : i == MAIN_CHANNEL ? ch
                          : i == MAIN_SCAN ? "Scan" : i == MAIN_LEAVE ? "" : "›";
        ui_row(l, y, labels[i], value, i == v->menu->row);
    }
}

static void ui_settings_page(ui_list *l, const ui_view *v)
{
    static const char *labels[] = {
        [SET_ASPECT] = "Shape", [SET_SATURATION] = "Colour", [SET_BW] = "Black and white",
        [SET_STANDARD] = "Video system", [SET_STATUS_LINE] = "Status line", [SET_FORMAT] = "Format",
        [SET_DECODER] = "Decoder", [SET_AUTOLEVEL] = "Auto level", [SET_ANTENNA] = "Antenna",
        [SET_VSIGN] = "NTSC V-sign", [ROW_CLIPS] = "Play clips", [SET_RF_BW] = "Bandwidth",
        [SET_BRIGHTNESS] = "Brightness", [SET_CONTRAST] = "Contrast", [SET_SHARPNESS] = "Sharpness",
        [SET_GAMMA] = "Gamma", [SET_DESPIKE] = "Streak filter", [SET_MONO_COMB] = "Mono comb filter",
        [SET_CHROMA_SMOOTH] = "Chroma smooth", [SET_WEAK_ADAPT] = "Weak-signal adapt",
    };
    static const ui_hint change[] = { { "‹ ›", "change" }, { "Back", "menu" }, { 0 } };
    static const ui_hint clips[] = { { "‹ ›", "pick" }, { "OK", "play" }, { "Back", "menu" }, { 0 } };
    const menu_page_t page = v->menu->page;
    const int rows = menu_row_count(page), picked = menu_row_kind(page, v->menu->row);
    /* A page longer than the panel shows MENU_PAGE_ROWS rows round the selection, and where it is: "9/10". */
    const int first = menu_first_row(rows, v->menu->row), shown = rows < MENU_PAGE_ROWS ? rows : MENU_PAGE_ROWS;
    char where[24] = "";
    if (shown < rows) snprintf(where, sizeof where, "%d/%d", v->menu->row + 1, rows);
    int y = ui_panel(l, UI_PANEL_W, shown * UI_ROW_H,
                     page == MP_PICTURE ? "Picture" : page == MP_RECORDINGS ? "Recordings" : "Advanced", where,
                     picked == ROW_CLIPS ? clips : change);
    for (int i = first; i < first + shown; i++, y += UI_ROW_H) {
        const int kind = menu_row_kind(page, i), selected = i == v->menu->row;
        const char *value = kind == ROW_CLIPS ? v->clip : v->value[kind];
        char arrows[64];
        if (selected && kind < SET_COUNT) {
            snprintf(arrows, sizeof arrows, "‹ %s ›", value);
            value = arrows;
        }
        ui_row(l, y, labels[kind], value, selected);
    }
}

static void ui_channel_page(ui_list *l, const ui_view *v)
{
    const n3_menu *m = v->menu;
    char note[32], name[32], keep[32];
    snprintf(note, sizeof note, "Now on %s", v->channel);
    snprintf(keep, sizeof keep, "keep %s", v->channel);
    const ui_hint hints[] = { { "OK", "switch to it" }, { "Back", keep }, { 0 } };
    int y = ui_panel(l, UI_GRID_W, MENU_BANDS * UI_ROW_H + 28, "Channel", note, hints);
    for (int b = 0; b < MENU_BANDS; b++, y += UI_ROW_H) {
        const char band[2] = { "RFEBA"[b], 0 };
        ui_text(l, UI_PANEL_X + UI_PAD, y + 18, UI_BODY, band, UI_MUTED);
        for (int ch = 0; ch < MENU_CHANNELS; ch++) {
            const int x = UI_PANEL_X + UI_PAD + 20 + ch * 31, cursor = b == m->band && ch == m->ch;
            const int tuned = b == m->cur_band && ch == m->cur_ch;
            const char digit[2] = { (char)('1' + ch), 0 };
            ui_round(l, x, y, 28, 24, cursor || tuned ? UI_PICK : UI_CELL);
            if (tuned && !cursor) ui_rounded(l, x + 1, y + 1, 26, 22, 2, UI_CELL);
            ui_text(l, x + (28 - ui_text_width(UI_BODY, digit)) / 2, y + 18, UI_BODY, digit,
                    cursor ? UI_DARK : tuned ? UI_PICK : UI_FG);
        }
    }
    snprintf(name, sizeof name, "%c%d  %u MHz", "RFEBA"[m->band], m->ch + 1, (unsigned)k_ui_mhz[m->band][m->ch]);
    ui_text(l, UI_PANEL_X + UI_PAD, y + 21, UI_TITLE, name, UI_FG);
}

/* Loading, no joystick and the two questions: a title and a few lines. */
static void ui_text_page(ui_list *l, const ui_view *v, const char *note)
{
    static const ui_hint close[] = { { "Back", "close" }, { 0 } };
    static const ui_hint pick[] = { { "OK", "select" }, { "Back", "close" }, { 0 } };
    static const ui_hint scan[] = { { "OK", "search" }, { "Back", "no" }, { 0 } };
    static const ui_hint leave[] = { { "OK", "leave" }, { "Back", "no" }, { 0 } };
    const menu_page_t page = v->menu->page;
    const int x = UI_PANEL_X + UI_PAD, w = UI_PANEL_W - 2 * UI_PAD;
    if (page == MP_LOADING) {
        const int y = ui_panel(l, UI_PANEL_W, 70, "Analog", note, close), part = 80, way = w - part;
        int at = (int)(v->anim_ms / 8 % (unsigned)(2 * way));
        if (at > way) at = 2 * way - at;
        ui_text(l, x, y + 19, UI_BODY, "Loading menu", UI_FG);
        ui_fill(l, x, y + 34, w, 5, UI_LINE);
        ui_fill(l, x + at, y + 34, part, 5, UI_PICK);
        ui_text(l, x, y + 60, UI_LABEL, "Your video keeps running", UI_MUTED);
        return;
    }
    const int nostick = page == MP_NOSTICK, row = nostick ? UI_ROW_H + 4 : 0;
    const int y = ui_panel(l, UI_PANEL_W, row + 52,
                           nostick ? "Analog" : page == MP_ASK_SCAN ? "Find my channel?" : "Leave Analog?",
                           nostick ? note : "", nostick ? pick : page == MP_ASK_SCAN ? scan : leave);
    char rec[32];
    if (nostick) ui_row(l, y, "Record", ui_record_value(v, rec), 1);
    static const char *text[3][2] = {
        { "The joystick is not available.", "Change channels in the PC app." },
        { "The picture goes away while", "the goggles search." },
        { "The picture goes away and the", "normal DJI screen returns." },
    };
    const char **lines = text[nostick ? 0 : page == MP_ASK_SCAN ? 1 : 2];
    ui_text(l, x, y + row + 18, UI_BODY, lines[0], UI_MUTED);
    ui_text(l, x, y + row + 38, UI_BODY, lines[1], UI_MUTED);
}

/* ---- HUD ---- */

static void ui_card(ui_list *l, const ui_view *v)
{
    const int w = 300, h = 124, x = ((int)CANVAS_W - w) / 2, y = ((int)CANVAS_H - h) / 2, tx = x + 18;
    char line[64];
    ui_area(l, x, y, w, h);
    ui_round(l, x, y, w, h, UI_CARD);
    snprintf(line, sizeof line, "No signal on %s", v->channel);
    ui_text(l, tx, y + 34, UI_TITLE, line, UI_FG);
    ui_text(l, tx, y + 60, UI_BODY, v->mhz ? "Is your drone on, and set to" : "Is your drone on?", UI_MUTED);
    if (v->mhz) {
        snprintf(line, sizeof line, "%s, %u MHz?", v->channel, v->mhz);
        ui_text(l, tx, y + 80, UI_BODY, line, UI_MUTED);
    }
    ui_text(l, tx, y + 108, UI_BODY, "OK", UI_FG);
    ui_text(l, tx + ui_text_width(UI_BODY, "OK") + 8, y + 108, UI_BODY, "menu or scan", UI_MUTED);
}

/* Centred in what the panel leaves free. */
static void ui_warning(ui_list *l, const char *s, uint32_t fg, uint32_t bg, int panel_right)
{
    const int lo = panel_right ? panel_right + 10 : 20, pad = 12, max = UI_RIGHT - lo - 2 * pad;
    const int size = ui_text_width(UI_BODY, s) <= max ? UI_BODY : UI_LABEL;
    char fit[96];
    ui_fit(fit, sizeof fit, size, s, max);
    int w = ui_text_width(size, fit) + 2 * pad;
    w += w & 1;
    const int x = (lo + UI_RIGHT - w) / 2;
    ui_area(l, x, UI_WARN_Y, w, UI_WARN_H);
    ui_round(l, x, UI_WARN_Y, w, UI_WARN_H, bg);
    ui_text(l, x + pad, UI_WARN_Y + (size == UI_BODY ? 17 : 15), size, fit, fg);
}

static void ui_corners(ui_list *l, const ui_view *v)
{
    const int y = UI_HUD_Y, base = y + 18, gap = 10;
    char mhz[16] = "", rec[16] = "", volts[16] = "";
    int chan_w = 0, rec_w = 0, volt_w = 0;
    const int show_volts = v->status_line && v->goggles_mv > 0;
    if (v->status_line) {
        if (v->mhz) snprintf(mhz, sizeof mhz, "%u", v->mhz);
        chan_w = 9 + 19 + 8 + ui_text_width(UI_BODY, v->channel) + (v->mhz ? 7 : 0) + ui_text_width(UI_LABEL, mhz) + 10;
    }
    if (v->rec_s >= 0) {
        ui_time(rec, v->rec_s);
        rec_w = 10 + 8 + 6 + ui_text_width(UI_BODY, rec) + 10;
    }
    if (show_volts) {
        snprintf(volts, sizeof volts, "%d.%d V", v->goggles_mv / 1000, v->goggles_mv / 100 % 10);
        volt_w = 10 + ui_text_width(UI_LABEL, "Goggles") + 7 + ui_text_width(UI_BODY, volts) + 10;
    }
    if (!chan_w && !rec_w && !volt_w) return;
    const int rec_x = UI_PANEL_X + (chan_w ? chan_w + gap : 0);
    const int right = volt_w ? UI_RIGHT : rec_w ? rec_x + rec_w : UI_PANEL_X + chan_w;
    ui_area(l, UI_PANEL_X, y, right - UI_PANEL_X, UI_HUD_H);
    if (chan_w) {
        int x = UI_PANEL_X;
        ui_round(l, x, y, chan_w, UI_HUD_H, UI_PANEL);
        x += 9;
        for (int i = 0; i < 4; i++)
            ui_fill(l, x + i * 5, base - 4 - 3 * i, 4, 4 + 3 * i,
                    i >= v->hud->bars ? 0xFF3A444Fu : v->hud->bars == 1 ? UI_PICK : UI_FG);
        x += 19 + 8;
        ui_text(l, x, base, UI_BODY, v->channel, UI_FG);
        if (v->mhz) ui_text(l, x + ui_text_width(UI_BODY, v->channel) + 7, base, UI_LABEL, mhz, UI_MUTED);
    }
    if (rec_w) {
        ui_round(l, rec_x, y, rec_w, UI_HUD_H, UI_PANEL);
        ui_rounded(l, rec_x + 10, y + 8, 8, 8, 4, UI_RED);
        ui_text(l, rec_x + 24, base, UI_BODY, rec, UI_FG);
    }
    if (volt_w) {
        const int x = UI_RIGHT - volt_w;
        ui_round(l, x, y, volt_w, UI_HUD_H, UI_PANEL);
        ui_text(l, x + 10, base, UI_LABEL, "Goggles", UI_MUTED);
        ui_text_right(l, UI_RIGHT - 10, base, UI_BODY, volts, UI_FG);
    }
}

/* While the receiver searches. */
static void ui_search_card(ui_list *l, const ui_view *v)
{
    const int w = 300, h = 88, x = ((int)CANVAS_W - w) / 2, y = ((int)CANVAS_H - h) / 2;
    char line[32];
    ui_area(l, x, y, w, h);
    ui_round(l, x, y, w, h, UI_CARD);
    ui_text(l, x + 18, y + 36, UI_TITLE, "Finding your channel", UI_FG);
    snprintf(line, sizeof line, "Checking %u MHz", v->searching);
    ui_text(l, x + 18, y + 64, UI_BODY, line, UI_MUTED);
}

static void ui_draw(ui_list *l, const ui_view *v)
{
    const menu_page_t page = v->menu->page;
    char note[32];
    l->areas = l->count = 0;
    snprintf(note, sizeof note, "%s  %d dB", v->channel, v->db);
    switch (page) {
    case MP_CLOSED:
        if (v->searching) ui_search_card(l, v);
        else if (v->hud->card) ui_card(l, v);
        break;
    case MP_MAIN: ui_main_page(l, v, note); break;
    case MP_CHANNEL: ui_channel_page(l, v); break;
    case MP_PICTURE: case MP_RECORDINGS: case MP_ADVANCED: ui_settings_page(l, v); break;
    default: ui_text_page(l, v, note); break;
    }
    const int panel_right = page == MP_CLOSED ? 0 : (int)l->area[0].right;
    hud_warn warn = v->hud->warn;
    if (warn == WARN_NONE && v->hud->card && page != MP_CLOSED) warn = WARN_NO_SIGNAL;
    if (warn == WARN_NOTICE && v->notice)
        ui_warning(l, v->notice, v->notice_bad ? UI_DARK : UI_FG, v->notice_bad ? UI_RED : UI_PANEL, panel_right);
    else if (warn == WARN_NO_SIGNAL) ui_warning(l, "No signal", UI_DARK, UI_RED, panel_right);
    else if (warn == WARN_WEAK) ui_warning(l, "Weak signal", UI_DARK, UI_PICK, panel_right);
    ui_corners(l, v);
}

static void ui_banner_at(ui_list *l, int y, const char *s, uint32_t color)
{
    char fit[96];
    ui_fit(fit, sizeof fit, UI_LABEL, s, UI_RIGHT - UI_PANEL_X - 24);
    const int w = ui_text_width(UI_LABEL, fit) + 24;
    ui_area(l, UI_PANEL_X, y, w, UI_HUD_H);
    ui_round(l, UI_PANEL_X, y, w, UI_HUD_H, UI_PANEL);
    ui_text(l, UI_PANEL_X + 12, y + 16, UI_LABEL, fit, color);
}

/* One line at the bottom left, for the start-up and test pictures and for playback. */
static void ui_banner(ui_list *l, const char *s)
{
    l->areas = l->count = 0;
    ui_banner_at(l, UI_HUD_Y, s, UI_FG);
}

/* One more line on top of a banner; at most UI_AREAS lines in all. The areas stay topmost first. */
static void ui_banner_above(ui_list *l, const char *s, uint32_t color)
{
    if (!l->areas || l->areas >= UI_AREAS) return;
    ui_banner_at(l, (int)l->area[0].first - UI_HUD_H - 4, s, color);
    const overlay_rect top = l->area[l->areas - 1];
    memmove(l->area + 1, l->area, (l->areas - 1) * sizeof *l->area);
    l->area[0] = top;
}
#endif
