/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The menu colours from Settings > Look and sound, for DJI's menus (n3_look.h) and for ours:
 * "panel" is behind the menus, "color" marks the selected row.
 * Include after n3_conf.h. */
#ifndef N3_ACCENT_H
#define N3_ACCENT_H

#ifndef LOOK_HOME
#define LOOK_HOME "/data/dji/analog/"
#endif
#define PATH_LOOK_CONF LOOK_HOME "look.conf"

enum { COLOR_DJI, COLOR_BLUE, COLOR_CYAN, COLOR_GREEN, COLOR_ORANGE, COLOR_RED, COLOR_PINK, COLOR_PURPLE, COLOR_WHITE,
       COLOR_MINE, COLORS };
static const char *const k_color_names[COLORS] = {
    "DJI yellow", "Blue", "Cyan", "Green", "Orange", "Red", "Pink", "Purple", "White", "My color",
};
/* 0xRRGGBB, all light enough to read on the menus' near-black. My color comes from the PC app. */
static const int k_colors[COLOR_MINE] = {
    0xffcc00, 0x6aa9ff, 0x3fd8e8, 0x4fd68c, 0xff9a3d, 0xff7a70, 0xff8ac4, 0xb79cff, 0xffffff,
};

static int accent_mine(void)
{
    int rgb = conf_get_int(PATH_LOOK_CONF, "my_color", -1);
    return rgb >= 0 && rgb <= 0xffffff ? rgb : -1;
}

static int color_choice(const char *key)
{
    int n = conf_get_int(PATH_LOOK_CONF, key, COLOR_DJI);
    return n < 0 || n >= COLORS || (n == COLOR_MINE && accent_mine() < 0) ? COLOR_DJI : n;
}

static int accent_choice(void) { return color_choice("color"); }
static int accent_rgb(void)
{
    int n = accent_choice();
    return n == COLOR_MINE ? accent_mine() : k_colors[n];
}

/* What to add to a panel, after PANEL_LESS was taken from it: a deep shade, as dark as DJI's gray
 * but clearly coloured. White has no colour to add and gives black. -1 leaves the panel as it is. */
#define PANEL_LESS 16
static int panel_choice(void) { return color_choice("panel"); }
static int panel_rgb(void)
{
    int n = panel_choice(), rgb = n == COLOR_MINE ? accent_mine() : k_colors[n];
    if (n == COLOR_DJI) return -1;
    int r = rgb >> 16, g = rgb >> 8 & 255, b = rgb & 255;
    int low = r < g ? r < b ? r : b : g < b ? g : b, top = (r > g ? r > b ? r : b : g > b ? g : b) - low;
    if (top < 96) top = 96; /* or a gray of one's own would turn into its faint tint */
    return (r - low) * 46 / top << 16 | (g - low) * 46 / top << 8 | (b - low) * 46 / top;
}
#endif
