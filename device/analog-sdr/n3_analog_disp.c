/* SPDX-License-Identifier: MIT */
/*
 * n3_analog_disp.c ? zero-/vendor-write VIDEO0 NV12 renderer + 5D controls.
 * Scale native ARGB SHM3 directly into 1080p ION, including OSD and menu.
 *
 * MIT License â€” OpenN3Display Contributors.
 */
#define _GNU_SOURCE
#include <arm_neon.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <linux/input.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define DISP_W            1920
#define DISP_H            1080
#define DISP_STRIDE       ((DISP_W + 255) & ~255)
#define CANVAS_W          640u
#define CANVAS_H          360u
#define SDR_SHM3_MAGIC    0x53484d33u   /* "3MHS" (AnalG3N v10 SHM v3) */
#define SHM3_MAX_W        640u
#define SHM3_MAX_H        576u
#define SHM3_NSLOTS       3u
#define SHM3_OVL_W        640u
#define SHM3_OVL_H        16u
#define SHM3_FMT_UI       8u
#define SHM3_FMT_YUV     16u
#define SHM3_FMT_FIELD    1u
#define SHM3_FMT_PARITY   2u
#define PLANE_VIDEO0      4
#define ACQUIRE_MODE_DISP 6
#define DUSS_FMT_NV12     2u
#define FRM_DESC_SZ       0x330u

#define DEFAULT_SHM_PATH  "/data/local/tmp/odji/sdr-shm.bin"
#define DEFAULT_CMD_PATH  "/data/local/tmp/odji/analog.cmd"
#define PATH_DISP_STOP    "/data/local/tmp/odji/disp_stop"
#define ANALOG_CONF_PATH  "/data/dji/analog/analog.conf"
#define ANALOG_CONF_VERSION 2 /* 2: HYBRID default, rf_bw no longer saved */
/* Bench opt-in for the experimental 20 MHz (bw=5) row; s2_sdr_daemon checks the same file. */
#define BW5_ACTIVE_PATH "/data/local/tmp/odji/bw5_active" /* written by the daemon */

#define PUT_U32(p, off, val) (*(uint32_t *)((uint8_t *)(p) + (off)) = (uint32_t)(val))
#define PUT_PTR(p, off, val) (*(void **)((uint8_t *)(p) + (off)) = (void *)(val))

/* Standard 5.8 GHz FPV bands (R, F, E, B, A) x 8 channels */
static const char k_band_names[5] = { 'R', 'F', 'E', 'B', 'A' };
static const uint16_t k_band_freqs[5][8] = {
    { 5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917 }, /* R (Raceband) */
    { 5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880 }, /* F (FatShark) */
    { 5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945 }, /* E (Boscam E) */
    { 5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866 }, /* B (Boscam B) */
    { 5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725 }, /* A (Boscam A) */
};

typedef struct {
    volatile uint32_t gen;
    uint32_t w, h, stride;
    uint32_t frame_h;
    uint32_t fmt;
    volatile uint32_t rows_ready;
    uint32_t reserved0;
    uint64_t ts_us;
    uint32_t reserved[6];
} sdr_shm3_slot_t;

typedef struct {
    uint32_t magic, version, hdr_size, nslots;
    uint32_t max_w, max_h, ovl_w, ovl_h;
    volatile uint32_t pub_seq;
    volatile uint32_t commit_seq;
    volatile uint32_t active_slot;
    volatile uint32_t build_slot;
    uint32_t mode;
    uint32_t freq_mhz;
    int32_t  signal_db;
    uint32_t ant_sel;
    uint32_t hsync_score;
    uint32_t flags;
    uint32_t hud_meta;
    uint32_t present_mode;
    uint32_t scaler_mode;
    volatile uint32_t ovl_gen;
    uint64_t frame_ts_us;
    uint32_t reserved[8];
    sdr_shm3_slot_t slot[SHM3_NSLOTS];
    uint32_t reserved2[48];
    uint32_t ovl[SHM3_OVL_W * SHM3_OVL_H];
    uint32_t pixels[SHM3_NSLOTS][SHM3_MAX_W * SHM3_MAX_H];
} sdr_shm3_t;

_Static_assert(sizeof(sdr_shm3_slot_t) == 64, "sdr_shm3_slot_t != 64 B");
_Static_assert(__builtin_offsetof(sdr_shm3_t, slot) == 0x80, "sdr_shm3_t.slot offset");
_Static_assert(__builtin_offsetof(sdr_shm3_t, ovl) == 0x200, "sdr_shm3_t.ovl offset");
_Static_assert(__builtin_offsetof(sdr_shm3_t, pixels) == 0xa200, "sdr_shm3_t.pixels offset");

typedef struct {
    const char *name;
    void *attach;
    void *detach;
    void *priv;
} duss_hal_dev_desc_t;

typedef struct {
    uint8_t  enable;
    uint8_t  glb_alpha_en;
    uint8_t  pre_blend;
    uint8_t  pad0;
    uint32_t glb_alpha_val;
    uint8_t alg, order, pad1[2];
    uint32_t pos;
    int32_t  hoffset;
    int32_t  voffset;
} duss_disp_blend_t;
_Static_assert(sizeof(duss_disp_blend_t) == 0x18, "VIDEO0 blend ABI");

typedef int (*fn_hal_init_t)(duss_hal_dev_desc_t *);
typedef int (*fn_dev_open_t)(const char *, void *, void **);
typedef int (*fn_dev_start_t)(void *, void *);
typedef int (*fn_mem_alloc_t)(void *, void **, size_t, uint32_t, uint32_t, uint32_t);
typedef int (*fn_mem_map_t)(void *, void **);
typedef int (*fn_disp_open_t)(void *, void **, uint32_t);
typedef int (*fn_disp_acquire_t)(void *, uint32_t, int8_t *);
typedef int (*fn_disp_blend_t)(void *, int8_t, duss_disp_blend_t *);
typedef int (*fn_disp_push_t)(void *, int8_t, void *);

static volatile sig_atomic_t g_stop = 0;

static void on_sig(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void *must_sym(void *h, const char *name)
{
    void *p = dlsym(h, name);
    if (!p) fprintf(stderr, "missing symbol: %s\n", name);
    return p;
}

static inline uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
}

/* 5x7 crisp bitmap font for on-goggles OSD */
static void glyph_5x7(char ch, uint8_t r[7])
{
    static const uint8_t sp[7] = {0,0,0,0,0,0,0};
    memcpy(r, sp, 7);
    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
    switch (ch) {
    case '0': { static const uint8_t g[7]={0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}; memcpy(r,g,7); break; }
    case '1': { static const uint8_t g[7]={0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}; memcpy(r,g,7); break; }
    case '2': { static const uint8_t g[7]={0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}; memcpy(r,g,7); break; }
    case '3': { static const uint8_t g[7]={0x1E,0x01,0x01,0x0E,0x01,0x01,0x1E}; memcpy(r,g,7); break; }
    case '4': { static const uint8_t g[7]={0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}; memcpy(r,g,7); break; }
    case '5': { static const uint8_t g[7]={0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}; memcpy(r,g,7); break; }
    case '6': { static const uint8_t g[7]={0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}; memcpy(r,g,7); break; }
    case '7': { static const uint8_t g[7]={0x1F,0x01,0x02,0x04,0x08,0x08,0x08}; memcpy(r,g,7); break; }
    case '8': { static const uint8_t g[7]={0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}; memcpy(r,g,7); break; }
    case '9': { static const uint8_t g[7]={0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}; memcpy(r,g,7); break; }
    case 'A': { static const uint8_t g[7]={0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}; memcpy(r,g,7); break; }
    case 'B': { static const uint8_t g[7]={0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}; memcpy(r,g,7); break; }
    case 'C': { static const uint8_t g[7]={0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}; memcpy(r,g,7); break; }
    case 'D': { static const uint8_t g[7]={0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}; memcpy(r,g,7); break; }
    case 'E': { static const uint8_t g[7]={0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}; memcpy(r,g,7); break; }
    case 'F': { static const uint8_t g[7]={0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}; memcpy(r,g,7); break; }
    case 'G': { static const uint8_t g[7]={0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}; memcpy(r,g,7); break; }
    case 'H': { static const uint8_t g[7]={0x11,0x11,0x11,0x1F,0x11,0x11,0x11}; memcpy(r,g,7); break; }
    case 'I': { static const uint8_t g[7]={0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}; memcpy(r,g,7); break; }
    case 'J': { static const uint8_t g[7]={0x07,0x02,0x02,0x02,0x12,0x12,0x0C}; memcpy(r,g,7); break; }
    case 'K': { static const uint8_t g[7]={0x11,0x12,0x14,0x18,0x14,0x12,0x11}; memcpy(r,g,7); break; }
    case 'L': { static const uint8_t g[7]={0x10,0x10,0x10,0x10,0x10,0x10,0x1F}; memcpy(r,g,7); break; }
    case 'M': { static const uint8_t g[7]={0x11,0x1B,0x15,0x15,0x11,0x11,0x11}; memcpy(r,g,7); break; }
    case 'N': { static const uint8_t g[7]={0x11,0x19,0x15,0x13,0x11,0x11,0x11}; memcpy(r,g,7); break; }
    case 'O': { static const uint8_t g[7]={0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}; memcpy(r,g,7); break; }
    case 'P': { static const uint8_t g[7]={0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}; memcpy(r,g,7); break; }
    case 'Q': { static const uint8_t g[7]={0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}; memcpy(r,g,7); break; }
    case 'R': { static const uint8_t g[7]={0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}; memcpy(r,g,7); break; }
    case 'S': { static const uint8_t g[7]={0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}; memcpy(r,g,7); break; }
    case 'T': { static const uint8_t g[7]={0x1F,0x04,0x04,0x04,0x04,0x04,0x04}; memcpy(r,g,7); break; }
    case 'U': { static const uint8_t g[7]={0x11,0x11,0x11,0x11,0x11,0x11,0x0E}; memcpy(r,g,7); break; }
    case 'V': { static const uint8_t g[7]={0x11,0x11,0x11,0x11,0x11,0x0A,0x04}; memcpy(r,g,7); break; }
    case 'W': { static const uint8_t g[7]={0x11,0x11,0x11,0x15,0x15,0x1B,0x11}; memcpy(r,g,7); break; }
    case 'X': { static const uint8_t g[7]={0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}; memcpy(r,g,7); break; }
    case 'Y': { static const uint8_t g[7]={0x11,0x11,0x0A,0x04,0x04,0x04,0x04}; memcpy(r,g,7); break; }
    case 'Z': { static const uint8_t g[7]={0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}; memcpy(r,g,7); break; }
    case '%': { static const uint8_t g[7]={0x18,0x19,0x02,0x04,0x08,0x13,0x03}; memcpy(r,g,7); break; }
    case '.': { static const uint8_t g[7]={0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}; memcpy(r,g,7); break; }
    case '-': { static const uint8_t g[7]={0x00,0x00,0x00,0x1F,0x00,0x00,0x00}; memcpy(r,g,7); break; }
    case ':': { static const uint8_t g[7]={0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00}; memcpy(r,g,7); break; }
    case '|': { static const uint8_t g[7]={0x04,0x04,0x04,0x04,0x04,0x04,0x04}; memcpy(r,g,7); break; }
    case '/': { static const uint8_t g[7]={0x01,0x02,0x02,0x04,0x08,0x08,0x10}; memcpy(r,g,7); break; }
    case '(': { static const uint8_t g[7]={0x02,0x04,0x08,0x08,0x08,0x04,0x02}; memcpy(r,g,7); break; }
    case ')': { static const uint8_t g[7]={0x08,0x04,0x02,0x02,0x02,0x04,0x08}; memcpy(r,g,7); break; }
    case '<': { static const uint8_t g[7]={0x02,0x04,0x08,0x10,0x08,0x04,0x02}; memcpy(r,g,7); break; }
    case '>': { static const uint8_t g[7]={0x08,0x04,0x02,0x01,0x02,0x04,0x08}; memcpy(r,g,7); break; }
    case '[': { static const uint8_t g[7]={0x0E,0x08,0x08,0x08,0x08,0x08,0x0E}; memcpy(r,g,7); break; }
    case ']': { static const uint8_t g[7]={0x0E,0x02,0x02,0x02,0x02,0x02,0x0E}; memcpy(r,g,7); break; }
    default: break;
    }
}

static void draw_text(uint32_t *canvas, int x0, int y0, const char *text, uint32_t fg)
{
    int cx = x0;
    for (const char *p = text; *p && cx + 5 < (int)CANVAS_W; p++) {
        uint8_t g[7];
        glyph_5x7(*p, g);
        for (int gy = 0; gy < 7; gy++) {
            int py = y0 + gy;
            if (py < 0 || py >= (int)CANVAS_H) continue;
            uint32_t *row = canvas + (uint32_t)py * CANVAS_W;
            for (int gx = 0; gx < 5; gx++) {
                if (g[gy] & (0x10u >> gx)) {
                    row[cx + gx] = fg;
                }
            }
        }
        cx += 6;
    }
}

static void draw_box(uint32_t *canvas, int x0, int y0, int w, int h, uint32_t fill, uint32_t border)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    int x1 = x0 + w; if (x1 > (int)CANVAS_W) x1 = (int)CANVAS_W;
    int y1 = y0 + h; if (y1 > (int)CANVAS_H) y1 = (int)CANVAS_H;
    for (int y = y0; y < y1; y++) {
        uint32_t *row = canvas + (uint32_t)y * CANVAS_W;
        for (int x = x0; x < x1; x++) {
            int on_edge = (y == y0 || y == y1 - 1 || x == x0 || x == x1 - 1);
            row[x] = on_edge ? border : fill;
        }
    }
}

/* Draw compact bottom-left OSD pill onto cached 640x360 scratch (never overlaps Betaflight top OSD!) */
static void draw_osd_banner(uint32_t *canvas, const char *text)
{
    int len = (int)strlen(text);
    int pad_x = 8, pad_y = 4;
    int bw = len * 6 + pad_x * 2;
    int bh = 7 + pad_y * 2;
    int x0 = 10, y0 = (int)CANVAS_H - bh - 8;
    if (x0 + bw >= (int)CANVAS_W) bw = (int)CANVAS_W - x0 - 4;
    draw_box(canvas, x0, y0, bw, bh, 0xFF0D1117u, 0xFF262C36u);
    draw_text(canvas, x0 + pad_x, y0 + pad_y, text, 0xFFF0F6FCu);
}

static const char *k_band_full[5] = {
    "R (RACEBAND)", "F (FATSHARK)", "E (BOSCAM E)", "B (BOSCAM B)", "A (BOSCAM A)"
};
static const char *k_std_names[3] = { "AUTO", "NTSC", "PAL" };
static const char *k_ant_names[4] = { "AUTO", "ANT2", "ANT3", "DUAL" };
static const char *k_ant_cmds[4]  = { "set-antenna auto\n", "set-antenna ant2\n", "set-antenna ant3\n", "set-antenna dual\n" };

/* Centered DJI-styled Analog Quick Menu (18 rows — works with 5D Center + Back GPIO keys!) */
#define MENU_ROWS 18
#define FORMAT_ROW 13
#define PLAY_ROW 14
static int dvr_mode;
static char replay_label[48]="DVR CLIPS   [OK TO BROWSE]";
#define REC_ROW 2
#define PRESET_ROW 5
#define BW_ROW 6
#define AUTOLEVEL_ROW 7
#define SATURATION_ROW 11
#define OSD_ROW 12
#define SCAN_ROW 15
#define EXIT_ROW 16
#define CLOSE_ROW 17
#define MENU_TOP 30
#define MENU_HEIGHT 300
#define SATURATION_MIN 30
#define SATURATION_MAX 120
#define SATURATION_STEP 10
static void draw_quick_menu(uint32_t *canvas, int cursor, int band_idx, int ch_idx,
                            int std_mode, int fast_bw, int preset, int rf_bw5,
                            int auto_level, int ant_mode, int vsign_pos,
                            int aspect_16_9, int show_osd, int saturation,
                            int dvr_rec, unsigned dvr_sec)
{
    int mw = 340, mh = MENU_HEIGHT;
    int mx = ((int)CANVAS_W - mw) / 2;
    int my = MENU_TOP;
    draw_box(canvas, mx, my, mw, mh, 0xFF0D1117u, 0xFFF2C94Cu);
    draw_box(canvas, mx + 1, my + 1, mw - 2, 20, 0xFF161B22u, 0xFF262C36u);
    draw_text(canvas, mx + 12, my + 7, "ANALOG SETTINGS  (V10 COMB)", 0xFFF2C94Cu);

    char lines[MENU_ROWS][48];
    snprintf(lines[0],  sizeof lines[0],  "BAND        < %s >", k_band_full[band_idx]);
    snprintf(lines[1],  sizeof lines[1],  "CHANNEL     < CH %d (%u MHZ) >",
             ch_idx + 1, k_band_freqs[band_idx][ch_idx]);
    if (dvr_rec) {
        snprintf(lines[REC_ROW], sizeof lines[REC_ROW], "RECORD DVR  < REC %02u:%02u [STOP] >",
                 (dvr_sec / 60u) % 100u, dvr_sec % 60u);
    } else {
        snprintf(lines[REC_ROW], sizeof lines[REC_ROW], "RECORD DVR  < IDLE [START OK] >");
    }
    snprintf(lines[3],  sizeof lines[3],  "STANDARD    < %s >", k_std_names[std_mode]);
    snprintf(lines[4],  sizeof lines[4],  "VIDEO MODE  < %s >", fast_bw ? "FAST B/W (7.68M)" : "QUALITY COLOR");
    snprintf(lines[PRESET_ROW], sizeof lines[PRESET_ROW], "DECODER     < %s >", preset ? "HYBRID (YUV)" : "QUALITY (ARGB)");
    snprintf(lines[BW_ROW], sizeof lines[BW_ROW], "RF BW         %s", rf_bw5 ? "20 MHZ EXPERIMENTAL" : "10 MHZ");
    snprintf(lines[AUTOLEVEL_ROW], sizeof lines[AUTOLEVEL_ROW], "AUTO LEVEL  < %s >", auto_level ? "ON (P2/P98)" : "OFF");
    snprintf(lines[8],  sizeof lines[8],  "ANTENNA     < %s >", k_ant_names[ant_mode]);
    snprintf(lines[9],  sizeof lines[9],  "NTSC V-SIGN < %s >", vsign_pos ? "+1 (SMPTE)" : "-1");
    snprintf(lines[10], sizeof lines[10], "ASPECT      < %s >", aspect_16_9 ? "16:9 FULL" : "4:3 FPV");
    snprintf(lines[SATURATION_ROW], sizeof lines[SATURATION_ROW], "SATURATION  < %d%% >", saturation);
    snprintf(lines[OSD_ROW], sizeof lines[OSD_ROW], "OSD BANNER  < %s >", show_osd ? "ON" : "OFF");
    snprintf(lines[FORMAT_ROW], sizeof lines[FORMAT_ROW], "DVR FORMAT  < %s >",
             dvr_mode == 1 ? "AVI" : dvr_mode == 2 ? "MP4 + HUD / AVI" : "MP4 CLEAN / AVI");
    snprintf(lines[PLAY_ROW], sizeof lines[PLAY_ROW], "%s", replay_label);
    snprintf(lines[SCAN_ROW], sizeof lines[SCAN_ROW], "AUTO SCAN   [PRESS OK]");
    snprintf(lines[EXIT_ROW], sizeof lines[EXIT_ROW], "EXIT TO O4  [PRESS OK]");
    snprintf(lines[CLOSE_ROW], sizeof lines[CLOSE_ROW], "CLOSE MENU  [PRESS OK]");

    for (int r = 0; r < MENU_ROWS; r++) {
        int ry = my + 24 + r * 14;
        uint32_t fg = (r == REC_ROW && dvr_rec) ? 0xFFFF6B6Bu : 0xFF9CA3AFu;
        if (r == cursor) {
            draw_box(canvas, mx + 8, ry - 2, mw - 16, 14, 0xFF1F2937u, 0xFFF2C94Cu);
            draw_text(canvas, mx + 14, ry + 2, ">", 0xFFF2C94Cu);
            draw_text(canvas, mx + 24, ry + 2, lines[r], (r == REC_ROW && dvr_rec) ? 0xFFFF9090u : 0xFFFFFFFFu);
        } else {
            draw_text(canvas, mx + 24, ry + 2, lines[r], fg);
        }
    }
    draw_text(canvas, mx + 12, my + mh - 13, "BACK:NEXT  OK:CHANGE/SELECT  HOLD BACK:EXIT", 0xFF6B7280u);
}

/* Downsample/resample arbitrary native SHM3 frame (640 x src_h, e.g. 480 NTSC / 576 PAL / 240 FIELD / 360 UI)
 * into our 640x360 cached work canvas + blend top 640x16 overlay, for the menu, UI and pillarboxed paths. */
static void resample_shm3_to_640x360(const uint32_t *src, uint32_t src_w, uint32_t src_h, uint32_t stride,
                                     const uint32_t *ovl, int aspect_16_9, uint32_t is_ui, uint32_t *dst)
{
    if (src_w == 0 || src_h == 0) return;
    if (stride < src_w) stride = src_w;
    if (src_w == CANVAS_W && src_h == CANVAS_H && stride == CANVAS_W) {
        memcpy(dst, src, CANVAS_W * CANVAS_H * 4);
    } else if (is_ui || aspect_16_9) {
        for (uint32_t y = 0; y < CANVAS_H; y++) {
            uint32_t sy = (y * src_h) / CANVAS_H;
            const uint32_t *srow = src + sy * stride;
            uint32_t *drow = dst + y * CANVAS_W;
            if (src_w == CANVAS_W) {
                memcpy(drow, srow, CANVAS_W * 4);
            } else {
                for (uint32_t x = 0; x < CANVAS_W; x++) {
                    drow[x] = srow[(x * src_w) / CANVAS_W];
                }
            }
        }
    } else {
        /* 4:3 centered (480x360 inside 640x360 with 80px black pillars) */
        for (uint32_t y = 0; y < CANVAS_H; y++) {
            uint32_t sy = (y * src_h) / CANVAS_H;
            const uint32_t *srow = src + sy * stride;
            uint32_t *drow = dst + y * CANVAS_W;
            memset(drow, 0, 80 * 4);
            for (uint32_t x = 0; x < 480; x++) {
                drow[80 + x] = srow[(x * src_w) / 480u];
            }
            memset(drow + 560, 0, 80 * 4);
        }
    }
    /* Composite daemon's 640x16 top overlay (only non-zero alpha pixels) */
    if (ovl) {
        for (uint32_t y = 0; y < SHM3_OVL_H; y++) {
            const uint32_t *orow = ovl + y * SHM3_OVL_W;
            uint32_t *drow = dst + y * CANVAS_W;
            for (uint32_t x = 0; x < SHM3_OVL_W; x++) {
                uint32_t p = orow[x];
                if (p >> 24) drow[x] = p;
            }
        }
    }
}

/* BT.601 studio range. SHM3 ARGB words are B,G,R,A in memory.
 * Negative chroma wraps in unsigned lanes until the bias is added. */
static inline uint8x16_t matrix_row(uint8x16_t a, uint8x16_t b, uint8x16_t c,
                                    int ca, int cb, int cc, unsigned offset)
{
    uint8x16_t wa = vdupq_n_u8(ca), wb = vdupq_n_u8(__builtin_abs(cb)), wc = vdupq_n_u8(__builtin_abs(cc));
    uint16x8_t lo = vmull_u8(vget_low_u8(a), vget_low_u8(wa));
    uint16x8_t hi = vmull_high_u8(a, wa);
    if (cb < 0) {
        lo = vmlsl_u8(lo, vget_low_u8(b), vget_low_u8(wb));
        hi = vmlsl_high_u8(hi, b, wb);
        lo = vmlsl_u8(lo, vget_low_u8(c), vget_low_u8(wc));
        hi = vmlsl_high_u8(hi, c, wc);
    } else {
        lo = vmlal_u8(lo, vget_low_u8(b), vget_low_u8(wb));
        hi = vmlal_high_u8(hi, b, wb);
        lo = vmlal_u8(lo, vget_low_u8(c), vget_low_u8(wc));
        hi = vmlal_high_u8(hi, c, wc);
    }
    return vaddq_u8(vrshrn_high_n_u16(vrshrn_n_u16(lo, 8), hi, 8), vdupq_n_u8(offset));
}

typedef struct {
    uint8_t y[DISP_W], uv[DISP_W];
} nv_row;

/* Two source pixels expand to six Y samples and three UV pairs.
 * Average across the middle pair, then vertically between display rows. */
static void expand_nv12(const uint32_t *src, nv_row *out)
{
    for (unsigned x = 0; x < CANVAS_W; x += 16) {
        uint8x16x4_t p = vld4q_u8((const uint8_t *)(src + x));
        uint8x16_t b = p.val[0], g = p.val[1], r = p.val[2];
        uint8x16_t luma = matrix_row(r,g,b, 66,129,25,16);
        uint8x16_t u = matrix_row(b,r,g, 112,-38,-74,128);
        uint8x16_t v = matrix_row(r,g,b, 112,-94,-18,128);
        vst3q_u8(out->y + 3*x, ((uint8x16x3_t){{luma, luma, luma}}));
        uint8x16_t left = vzip1q_u8(vuzp1q_u8(u,u), vuzp1q_u8(v,v));
        uint8x16_t right = vzip1q_u8(vuzp2q_u8(u,u), vuzp2q_u8(v,v));
        uint8x16_t mid = vrhaddq_u8(left, right);
        vst3q_u16((uint16_t *)(out->uv + 3*x), ((uint16x8x3_t){{
            vreinterpretq_u16_u8(left), vreinterpretq_u16_u8(mid), vreinterpretq_u16_u8(right)}}));
    }
}

static void render_rows(const uint32_t *src, unsigned height, unsigned stride,
                        const uint32_t *overlay, const char *osd, uint8_t *dst, unsigned first, unsigned end)
{
    nv_row rows[2] __attribute__((aligned(64)));
    uint32_t tmp[CANVAS_W];
    uint32_t pill[CANVAS_W * 15];
    unsigned bw = 0;
    if (osd && *osd) {
        bw = 16 + 6 * strlen(osd);
        if (bw > CANVAS_W - 14) bw = CANVAS_W - 14;
        draw_box(pill, 10, 0, bw, 15, 0xff0d1117u, 0xff262c36u);
        draw_text(pill, 18, 4, osd, 0xfff0f6fcu);
    }
    uint8_t *uv = dst + DISP_STRIDE * (DISP_H + first / 2);
    unsigned last = UINT32_MAX, last_layer = UINT32_MAX, idx = 0;
    for (unsigned y = first; y < end; ++y) {
        unsigned sy = y * height / DISP_H, cy = y / 3;
        int top = overlay && cy < SHM3_OVL_H;
        int bottom = bw && cy >= CANVAS_H - 23 && cy < CANVAS_H - 8;
        unsigned layer = top || bottom ? cy : CANVAS_H;
        int changed = sy != last || layer != last_layer;
        if (changed) {
            idx ^= 1;
            const uint32_t *row = src + sy * stride;
            if (top || bottom) {
                memcpy(tmp, row, sizeof tmp);
                if (top) {
                    const uint32_t *o = overlay + cy * CANVAS_W;
                    for (unsigned x = 0; x < CANVAS_W; x++) if (o[x] >> 24) tmp[x] = o[x];
                } else {
                    memcpy(tmp + 10, pill + (cy - (CANVAS_H - 23)) * CANVAS_W + 10, bw * 4);
                }
                row = tmp;
            }
            expand_nv12(row, &rows[idx]);
            last = sy;
            last_layer = layer;
        }
        memcpy(dst + y * DISP_STRIDE, rows[idx].y, DISP_W);
        if (y & 1) {
            if (changed) {
                #pragma clang loop unroll_count(4)
                for (unsigned x = 0; x < DISP_W; x += 16)
                    vst1q_u8(uv+x, vrhaddq_u8(vld1q_u8(rows[0].uv+x), vld1q_u8(rows[1].uv+x)));
            } else memcpy(uv, rows[idx].uv, DISP_W);
            uv += DISP_STRIDE;
        }
    }
}

#include "n3_scale_yuv.h"

static cubic_geometry yuv_geom[2];
static cubic_rows yuv_cache, yuv_cache_bot[2];

#include "n3_overlay_yuv.h"

typedef struct {
    uint32_t gen, slot, w, h, stride, fmt;
    int aspect, done_y;
} yuv_stage_t;

/* Dispatch half the rows to a persistent helper below the decoder's RT
 * priority. Each half starts on a UV boundary and writes disjoint bytes. */
typedef struct {
    const uint32_t *src;
    unsigned height, stride;
    const char *osd;
    uint8_t *dst;
    int busy;
    int yuv;
    int par;
    int y0, y1;
    const yuv_overlay *overlay;
    pthread_mutex_t lock;
    pthread_cond_t changed;
} render_job_t;
#define RENDER_HELPER_NICE (-10)
static render_job_t jobs[2] = {
    { .lock = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER },
    { .lock = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER }
};
static int parallel_count;
/* Set in the MP4 worker process (n3_avc.h) before it starts its helpers: they keep
 * the priority and cores they inherit from it instead of the live renderer's. */
static int render_background;

static void *render_lower(void *arg)
{
    int idx = (int)(intptr_t)arg;
    render_job_t *j = &jobs[idx];
    cpu_set_t cores;
    if (render_background)
        goto ready;
    CPU_ZERO(&cores);
    CPU_SET(idx == 0 ? 2 : 1, &cores);
    if (sched_setaffinity(0, sizeof cores, &cores))
        fprintf(stderr, "NV12 helper %d using inherited CPU affinity\n", idx);
    {
        /* Not SCHED_FIFO. Cores 1-2 carry s2_sdr_daemon's FIFO 30 CVBS threads
         * (USB reaper FIFO 45 on core 0), and RT throttling (950 ms per 1000 ms)
         * counts every RT task on a core: with the quick menu open this helper
         * (FIFO 20, inherited from the core-3 display thread) took 610 ms/s of
         * CPU 2 next to the demod's 331 ms and tripped it, which pauses the demod
         * as well (kmsg, 2026-12-14). A strongly favoured CFS task still runs ahead
         * of ordinary work, stays outside the RT budget, and the FIFO demod
         * preempts it exactly as before. */
        struct sched_param sp = { .sched_priority = 0 };
        int rc = sched_setscheduler(0, SCHED_OTHER, &sp);
        if (rc == 0) rc = setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), RENDER_HELPER_NICE);
        fprintf(stderr, "NV12 helper %d: core %d SCHED_OTHER nice %d (rc=%d)\n",
                idx, idx == 0 ? 2 : 1, RENDER_HELPER_NICE, rc);
    }
ready:
    pthread_mutex_lock(&j->lock);
    for (;;) {
        while (!j->busy) pthread_cond_wait(&j->changed, &j->lock);
        pthread_mutex_unlock(&j->lock);
        if (j->yuv) {
            cubic_cache_reset(&yuv_cache_bot[idx]);
            cubic_render_rows(&yuv_geom[j->par], &yuv_cache_bot[idx], (const uint8_t *)j->src,
                              (int)j->stride, j->dst, DISP_STRIDE, j->y0, j->y1,
                              j->overlay ? compose_yuv_row : NULL, j->overlay);
        } else {
            render_rows(j->src, j->height, j->stride, NULL, j->osd, j->dst, DISP_H/2, DISP_H);
        }
        pthread_mutex_lock(&j->lock);
        j->busy = 0;
        pthread_cond_signal(&j->changed);
    }
}

static int render_helpers_start(void)
{
    pthread_t t;
    parallel_count = 0;
    for (int i = 0; i < 2; ++i) {
        if (pthread_create(&t, NULL, render_lower, (void *)(intptr_t)i)) break;
        pthread_detach(t);
        parallel_count++;
    }
    return parallel_count;
}

static void render_nv12(const uint32_t *src, unsigned height, unsigned stride,
                        const uint32_t *overlay, const char *osd, uint8_t *dst)
{
    if (parallel_count < 1) {
        render_rows(src, height, stride, overlay, osd, dst, 0, DISP_H);
        return;
    }
    render_job_t *j = &jobs[0];
    pthread_mutex_lock(&j->lock);
    j->src = src;
    j->height = height;
    j->stride = stride;
    j->osd = osd;
    j->dst = dst;
    j->yuv = 0;
    j->busy = 1;
    pthread_cond_signal(&j->changed);
    pthread_mutex_unlock(&j->lock);
    render_rows(src, height, stride, overlay, NULL, dst, 0, DISP_H/2);
    pthread_mutex_lock(&j->lock);
    while (j->busy) pthread_cond_wait(&j->changed, &j->lock);
    pthread_mutex_unlock(&j->lock);
}

/* Output rows that may be pre-staged: everything above the first row the commit
 * composes an overlay onto. That is the bottom OSD band (1010..1056), or the quick
 * menu while it is open. Rows staged under the menu had to be scaled a second time
 * with it, on one thread: scale_us 12.1 ms against 1.4 ms with it closed, 16.0 of
 * the 16.7 ms frame in all (bench, 2026-12-14). */
#define PRESTAGE_ROWS 1010
#define PRESTAGE_ROWS_MENU ((MENU_TOP * 3) & ~1)

/* Pre-stage ready YUV rows of shm->build_slot onto pending ION buffer while s2_sdr_daemon decodes. */
static uint64_t try_prestage_yuv(const sdr_shm3_t *shm, int aspect_16_9, int max_rows,
                                 uint8_t *dst, yuv_stage_t *st)
{
    if (!shm || shm->magic != SDR_SHM3_MAGIC || !dst) return 0;
    uint32_t b = __atomic_load_n(&shm->build_slot, __ATOMIC_ACQUIRE) % SHM3_NSLOTS;
    uint32_t a = __atomic_load_n(&shm->active_slot, __ATOMIC_ACQUIRE) % SHM3_NSLOTS;
    if (b == a) return 0;
    const sdr_shm3_slot_t *sl = &shm->slot[b];
    uint32_t gen = __atomic_load_n(&sl->gen, __ATOMIC_ACQUIRE);
    if (gen == 0u || !(sl->fmt & SHM3_FMT_YUV) || (sl->fmt & SHM3_FMT_UI)) return 0;
    if (sl->w != CANVAS_W || sl->h < 2u || sl->h > SHM3_MAX_H || sl->stride < sl->w || sl->stride > SHM3_MAX_W)
        return 0;

    int par = !!(sl->fmt & SHM3_FMT_PARITY);
    cubic_geometry *g = &yuv_geom[par];
    cubic_setup(g, (int)sl->h, aspect_16_9, !!(sl->fmt & SHM3_FMT_FIELD), par);

    if (st->gen != gen || st->slot != b || st->w != sl->w || st->h != sl->h ||
        st->stride != sl->stride || st->fmt != sl->fmt || st->aspect != aspect_16_9) {
        cubic_cache_reset(&yuv_cache);
        st->gen = gen; st->slot = b; st->w = sl->w; st->h = sl->h;
        st->stride = sl->stride; st->fmt = sl->fmt; st->aspect = aspect_16_9;
        st->done_y = 0;
    }

    int rr = (int)__atomic_load_n(&sl->rows_ready, __ATOMIC_ACQUIRE);
    int upto = cubic_out_rows_ready(g, rr);
    if (upto > max_rows) upto = max_rows;
    if (upto <= st->done_y) return 0;

    uint64_t t0 = now_us();
    cubic_render_rows(g, &yuv_cache, (const uint8_t *)shm->pixels[b], (int)(2u * sl->stride),
                      dst, DISP_STRIDE, st->done_y, upto, NULL, NULL);
    uint64_t dt = now_us() - t0;
    if (__atomic_load_n(&sl->gen, __ATOMIC_ACQUIRE) != gen) {
        cubic_cache_reset(&yuv_cache);
        st->gen = 0; st->done_y = 0;
        return dt;
    }
    st->done_y = upto;
    return dt;
}

static void render_yuv_finish(const uint32_t *src, unsigned height, unsigned stride, unsigned fmt,
                              int aspect, uint8_t *dst, const yuv_overlay *overlay,
                              int y_from, int fresh_cache)
{
    int par = !!(fmt & SHM3_FMT_PARITY);
    cubic_geometry *g = &yuv_geom[par];
    cubic_setup(g, (int)height, aspect, !!(fmt & SHM3_FMT_FIELD), par);
    if (fresh_cache) cubic_cache_reset(&yuv_cache);
    const int pitch = (int)(2u * stride);
    cubic_overlay ov_fn = overlay->count ? compose_yuv_row : NULL;
    /* Convert the changed canvas pixels once, here, before any helper reads them. */
    if (ov_fn) overlay_yuv_prepare(overlay);

    if (y_from < DISP_H) {
        int rem = DISP_H - y_from;
        if (parallel_count == 2 && rem >= 180) {
            /* Split tail across Core 3 (~42% hot cache) + Core 2 (~29%) + Core 1 (~29%). */
            int mid1 = (y_from + (rem * 42) / 100) & ~1;
            int mid2 = (y_from + (rem * 71) / 100) & ~1;
            if (mid1 <= y_from) mid1 = (y_from + 2) & ~1;
            if (mid2 <= mid1) mid2 = (mid1 + 2) & ~1;
            if (mid2 >= DISP_H) mid2 = DISP_H - 2;
            const yuv_overlay *ovp = ov_fn ? overlay : NULL;
            pthread_mutex_lock(&jobs[0].lock);
            jobs[0].src = src; jobs[0].stride = (unsigned)pitch; jobs[0].dst = dst;
            jobs[0].par = par; jobs[0].y0 = mid1; jobs[0].y1 = mid2;
            jobs[0].overlay = ovp; jobs[0].yuv = 1; jobs[0].busy = 1;
            pthread_cond_signal(&jobs[0].changed);
            pthread_mutex_unlock(&jobs[0].lock);
            pthread_mutex_lock(&jobs[1].lock);
            jobs[1].src = src; jobs[1].stride = (unsigned)pitch; jobs[1].dst = dst;
            jobs[1].par = par; jobs[1].y0 = mid2; jobs[1].y1 = DISP_H;
            jobs[1].overlay = ovp; jobs[1].yuv = 1; jobs[1].busy = 1;
            pthread_cond_signal(&jobs[1].changed);
            pthread_mutex_unlock(&jobs[1].lock);
            cubic_render_rows(g, &yuv_cache, (const uint8_t *)src, pitch, dst, DISP_STRIDE,
                              y_from, mid1, ov_fn, overlay);
            for (int i = 0; i < 2; ++i) {
                pthread_mutex_lock(&jobs[i].lock);
                while (jobs[i].busy) pthread_cond_wait(&jobs[i].changed, &jobs[i].lock);
                pthread_mutex_unlock(&jobs[i].lock);
            }
        } else if (parallel_count >= 1 && rem >= 120) {
            /* Core 3 keeps a hot L1 cache and skips bottom OSD composition; give it ~62% of tail rows. */
            int mid = (y_from + (rem * 62) / 100) & ~1;
            if (mid <= y_from) mid = (y_from + 2) & ~1;
            if (mid >= DISP_H) mid = DISP_H - 2;
            render_job_t *j = &jobs[0];
            pthread_mutex_lock(&j->lock);
            j->src = src; j->stride = (unsigned)pitch; j->dst = dst;
            j->par = par; j->y0 = mid; j->y1 = DISP_H;
            j->overlay = ov_fn ? overlay : NULL; j->yuv = 1; j->busy = 1;
            pthread_cond_signal(&j->changed);
            pthread_mutex_unlock(&j->lock);
            cubic_render_rows(g, &yuv_cache, (const uint8_t *)src, pitch, dst, DISP_STRIDE,
                              y_from, mid, ov_fn, overlay);
            pthread_mutex_lock(&j->lock);
            while (j->busy) pthread_cond_wait(&j->changed, &j->lock);
            pthread_mutex_unlock(&j->lock);
        } else {
            cubic_render_rows(g, &yuv_cache, (const uint8_t *)src, pitch, dst, DISP_STRIDE,
                              y_from, DISP_H, ov_fn, overlay);
        }
    }

    if (ov_fn && y_from > 0) {
        for (unsigned ri = 0; ri < overlay->count; ++ri) {
            int oy0 = ((int)overlay->rect[ri].first * 3) & ~1;
            int oy1 = ((int)overlay->rect[ri].end * 3 + 1) & ~1;
            if (oy0 < 0) oy0 = 0;
            if (oy1 > y_from) oy1 = y_from;
            if (oy0 < oy1) {
                cubic_render_rows(g, &yuv_cache, (const uint8_t *)src, pitch, dst, DISP_STRIDE,
                                  oy0, oy1, ov_fn, overlay);
            }
        }
    }
}

#define NBUFS 4
static void *desc[NBUFS];
static uint32_t submitted[NBUFS], recycled;

/* VIDEO0 may discard queued frames. A returned descriptor also retires
 * earlier submissions. Never overwrite an ION surface still in scanout. */
static int recycle_frame(void *inst, int8_t plane, void *fb, void *user)
{
    (void)inst; (void)plane; (void)user;
    for (int i = 0; i < NBUFS; ++i) {
        if (fb != desc[i]) continue;
        uint32_t seq = __atomic_load_n(&submitted[i], __ATOMIC_ACQUIRE);
        uint32_t old = __atomic_load_n(&recycled, __ATOMIC_RELAXED);
        while ((int32_t)(seq - old) > 0 &&
               !__atomic_compare_exchange_n(&recycled, &old, seq, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {}
        break;
    }
    return 0;
}

static int next_surface(uint32_t frames)
{
    int slot = frames % NBUFS;
    uint32_t seq = __atomic_load_n(&submitted[slot], __ATOMIC_RELAXED);
    for (int i = 0; i < 250 && !g_stop; ++i) {
        if ((int32_t)(seq - __atomic_load_n(&recycled, __ATOMIC_ACQUIRE)) <= 0) {
            __atomic_store_n(&submitted[slot], frames+1, __ATOMIC_RELEASE);
            return slot;
        }
        usleep(1000);
    }
    if (g_stop) _exit(0);
    fprintf(stderr, "VIDEO0 frame recycle timeout at frame %u\n", frames);
    _exit(1);
}

/* Draw SMPTE color bars + animated moving bar for --synth-test */
static void render_synth_frame(uint32_t *canvas, uint32_t frame)
{
    static const uint32_t bars[7] = {
        0xFFC0C0C0u, 0xFFC0C000u, 0xFF00C0C0u, 0xFF00C000u,
        0xFFC000C0u, 0xFFC00000u, 0xFF0000C0u
    };
    uint32_t sweep_x = (frame * 6) % CANVAS_W;
    for (uint32_t y = 0; y < CANVAS_H; y++) {
        uint32_t *row = canvas + y * CANVAS_W;
        for (uint32_t x = 0; x < CANVAS_W; x++) {
            uint32_t c = bars[(x * 7) / CANVAS_W];
            if (y >= 260 && y < 310) {
                int dist = (int)x - (int)sweep_x;
                if (dist < 0) dist = -dist;
                c = (dist < 18) ? 0xFFFFFFFFu : 0xFF101824u;
            } else if (y >= 310) {
                uint32_t g = (x * 255) / CANVAS_W;
                c = 0xFF000000u | (g << 16) | (g << 8) | g;
            }
            row[x] = c;
        }
    }
}

/* 5D Joystick / Back button control via /dev/input/event0..3 */
typedef struct {
    int fds[4];
    int band_idx;
    int ch_idx;
    int std_mode;     /* 0=AUTO, 1=NTSC, 2=PAL */
    int fast_bw;      /* 0=QUALITY COLOR, 1=FAST B/W */
    int preset;       /* 0=QUALITY, 1=HYBRID */
    int auto_level;   /* 0=OFF, 1=OpenGoggles p2/p98 */
    int ant_mode;     /* 0=AUTO, 1=ANT2, 2=ANT3, 3=DUAL */
    int vsign_pos;    /* 1=+1 (SMPTE 170M default), 0=-1 */
    int aspect_16_9;  /* 0=4:3, 1=16:9 */
    int menu_open;
    int menu_cursor;
    int show_osd;
    int saturation;
    uint64_t back_down_us;
    uint64_t last_back_tap_us;
    uint64_t reopen_at;   /* next retry for missing input devices */
    const char *cmd_path;
} input_ctl_t;

/* event0 is gpio_keys (OK/Back). event1..3 (ext_touch, ext_key, omc_keys:
 * the 5D joystick) are uinput devices that dji_glasses recreates on every
 * start, so a guarded session gains them only after the UI attaches.
 * Open whatever is missing; input_poll retries once a second. */
static void input_open_missing(input_ctl_t *ic, int log)
{
    for (int i = 0; i < 4; i++) {
        if (ic->fds[i] >= 0)
            continue;
        char path[32];
        snprintf(path, sizeof path, "/dev/input/event%d", i);
        ic->fds[i] = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (log && ic->fds[i] >= 0)
            fprintf(stderr, "n3_analog_disp: input event%d opened\n", i);
    }
}

static void send_analog_cmd(const char *cmd_path, const char *line)
{
    int fd = open(cmd_path, O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd >= 0) {
        size_t n = strlen(line);
        (void)write(fd, line, n);
        close(fd);
    }
}

#include "n3_dvr.h"

static void send_tune(const input_ctl_t *ic)
{
    char cmd[96];
    uint16_t f = k_band_freqs[ic->band_idx][ic->ch_idx];
    snprintf(cmd, sizeof cmd, "set-mode analog band %c ch %d freq %u\n",
             k_band_names[ic->band_idx], ic->ch_idx + 1, f);
    send_analog_cmd(ic->cmd_path, cmd);
    fprintf(stderr, "n3_analog_disp: 5D tune -> %c%d (%u MHz)\n",
            k_band_names[ic->band_idx], ic->ch_idx + 1, f);
}

static void input_init(input_ctl_t *ic, const char *cmd_path, int band_idx, int ch_idx, int show_osd)
{
    ic->band_idx = band_idx;
    ic->ch_idx = ch_idx;
    ic->std_mode = 0;     /* AUTO */
    ic->fast_bw = 0;      /* QUALITY COLOR */
    ic->preset = 1;       /* HYBRID (YUV) default: full-height live picture and MP4 (audit P1-2) */
    ic->auto_level = 0;   /* OFF default */
    ic->ant_mode = 0;     /* Ignore legacy ant= entries. Manual selection lasts one session. */
    ic->vsign_pos = 1;    /* +1 (SMPTE 170M) */
    ic->aspect_16_9 = 1;  /* 16:9 FULL */
    ic->menu_open = 0;
    ic->menu_cursor = 0;
    ic->show_osd = show_osd;
    ic->saturation = 60;
    ic->back_down_us = 0;
    ic->last_back_tap_us = 0;
    ic->cmd_path = cmd_path;
    for (int i = 0; i < 4; i++)
        ic->fds[i] = -1;
    input_open_missing(ic, 0);
    ic->reopen_at = now_us() + 1000000ULL;
}

static void save_analog_conf(const input_ctl_t *ic)
{
    const char *tmp = ANALOG_CONF_PATH ".tmp";
    FILE *fp = fopen(tmp, "w");
    if (!fp) return;
    fprintf(fp,
            "conf_v=%d\nband=%c\nch=%d\nstd=%d\nfast_bw=%d\npreset=%d\nauto_level=%d\n"
            "vsign=%d\naspect169=%d\nosd=%d\nsaturation=%d\ndvr_mode=%d\n",
            ANALOG_CONF_VERSION, k_band_names[ic->band_idx], ic->ch_idx + 1, ic->std_mode,
            ic->fast_bw, ic->preset, ic->auto_level,
            ic->vsign_pos, ic->aspect_16_9, ic->show_osd, ic->saturation, dvr_mode);
    fclose(fp);
    (void)rename(tmp, ANALOG_CONF_PATH);
}

static void load_and_apply_analog_conf(input_ctl_t *ic, int cli_band_set, int cli_ch_set)
{
    send_analog_cmd(ic->cmd_path, "renderer-yuv 1\n");
    FILE *fp = fopen(ANALOG_CONF_PATH, "r");
    const int have_conf = fp != NULL;
    int conf_v = 0, saved_preset = -1;
    char line[64];
    while (fp && fgets(line, sizeof line, fp)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line;
        const char *v = eq + 1;
        if (strcmp(k, "band") == 0 && !cli_band_set) {
            char b = v[0];
            if (b >= 'a' && b <= 'z') b = (char)(b - 'a' + 'A');
            for (int i = 0; i < 5; i++) if (k_band_names[i] == b) { ic->band_idx = i; break; }
        } else if (strcmp(k, "ch") == 0 && !cli_ch_set) {
            int c = atoi(v);
            if (c >= 1 && c <= 8) ic->ch_idx = c - 1;
        } else if (strcmp(k, "std") == 0) {
            int x = atoi(v);
            if (x >= 0 && x <= 2) ic->std_mode = x;
        } else if (strcmp(k, "fast_bw") == 0) {
            ic->fast_bw = atoi(v) ? 1 : 0;
        } else if (strcmp(k, "conf_v") == 0) {
            conf_v = atoi(v);
        } else if (strcmp(k, "preset") == 0) {
            saved_preset = atoi(v) ? 1 : 0;
        } else if (strcmp(k, "rf_bw") == 0) {
            /* Never replayed: a bw change on a live radio is a site=5 trigger and
             * 20 MHz is experimental (audit P0-5). Each session starts at 10 MHz. */
        } else if (strcmp(k, "auto_level") == 0) {
            ic->auto_level = atoi(v) ? 1 : 0;
        } else if (strcmp(k, "vsign") == 0) {
            ic->vsign_pos = atoi(v) ? 1 : 0;
        } else if (strcmp(k, "aspect169") == 0) {
            ic->aspect_16_9 = atoi(v) ? 1 : 0;
        } else if (strcmp(k, "osd") == 0) {
            ic->show_osd = atoi(v) ? 1 : 0;
        } else if (strcmp(k, "dvr_mode") == 0) {
            if (atoi(v) >= 0 && atoi(v) <= 2) dvr_mode = atoi(v);
        } else if (strcmp(k, "saturation") == 0) {
            int value = atoi(v);
            if (value >= SATURATION_MIN && value <= SATURATION_MAX && value % SATURATION_STEP == 0)
                ic->saturation = value;
        }
    }
    if (fp) fclose(fp);
    /* Confs written before conf_v=2 saved the old QUALITY default, not a choice:
     * move them to HYBRID once; the next save records conf_v=2. */
    if (saved_preset >= 0 && conf_v >= ANALOG_CONF_VERSION) ic->preset = saved_preset;
    /* Always push the decoder preferences (defaults when there is no conf), so the
     * daemon and this renderer agree from the first frame. Never set-bw here. */
    char cmd[256];
    snprintf(cmd, sizeof cmd,
             "set-standard %d\n%sset-preset %d\nset-auto-level %d\n"
             "%sset-ntsc-vflip %d\n%sset-sat %d\n",
             ic->std_mode,
             ic->fast_bw ? "set-vmode fast\n" : "set-vmode quality\n",
             ic->preset, ic->auto_level,
             k_ant_cmds[ic->ant_mode],
             ic->vsign_pos,
             ic->aspect_16_9 ? "set-aspect 16:9\n" : "set-aspect 4:3\n", ic->saturation);
    send_analog_cmd(ic->cmd_path, cmd);
    fprintf(stderr, "n3_analog_disp: %s %s (std=%d fast=%d preset=%d ant=%s vsign=%d)\n",
            !have_conf ? "defaults, no" : (conf_v >= ANALOG_CONF_VERSION ? "loaded" : "migrated"), ANALOG_CONF_PATH,
            ic->std_mode, ic->fast_bw, ic->preset, k_ant_names[ic->ant_mode], ic->vsign_pos);
}

static void apply_menu_change(input_ctl_t *ic, int delta)
{
    char cmd[64];
    if (ic->menu_cursor == 0) {
        ic->band_idx = (ic->band_idx + 5 + delta) % 5;
        send_tune(ic);
    } else if (ic->menu_cursor == 1) {
        ic->ch_idx = (ic->ch_idx + 8 + delta) % 8;
        send_tune(ic);
    } else if (ic->menu_cursor == REC_ROW) {
        record_control(ic, !worker && !avi_active, dvr_mode);
        return;
    } else if (ic->menu_cursor == FORMAT_ROW) {
        if (!worker && !avi_active) dvr_mode = (dvr_mode + 3 + delta) % 3;
    } else if (ic->menu_cursor == PLAY_ROW) {
        /* SD scans and clip opens run on the DVR service thread (n3_dvr.h). */
        if (worker || avi_active || svc_busy()) return;
        if (!clip_count) { dvr_browse(); return; }
        if (!delta) { start_replay(ic); return; }
        selected = (selected + clip_count + delta) % clip_count;
        replay_label_update();
        return;
    } else if (ic->menu_cursor == 3) {
        ic->std_mode = (ic->std_mode + 3 + delta) % 3;
        snprintf(cmd, sizeof cmd, "set-standard %d\n", ic->std_mode);
        send_analog_cmd(ic->cmd_path, cmd);
    } else if (ic->menu_cursor == 4) {
        ic->fast_bw = !ic->fast_bw;
        send_analog_cmd(ic->cmd_path, ic->fast_bw ? "set-vmode fast\n" : "set-vmode quality\n");
    } else if (ic->menu_cursor == PRESET_ROW) {
        ic->preset = !ic->preset;
        snprintf(cmd, sizeof cmd, "set-preset %d\n", ic->preset);
        send_analog_cmd(ic->cmd_path, cmd);
    } else if (ic->menu_cursor == BW_ROW) {
        /* Read-only: the bandwidth is chosen when Analog starts (bench flag bw5_experimental).
         * A live switch can stall the radio (site=5), so nothing is sent from here. */
        return;
    } else if (ic->menu_cursor == AUTOLEVEL_ROW) {
        ic->auto_level = !ic->auto_level;
        snprintf(cmd, sizeof cmd, "set-auto-level %d\n", ic->auto_level);
        send_analog_cmd(ic->cmd_path, cmd);
    } else if (ic->menu_cursor == 8) {
        ic->ant_mode = (ic->ant_mode + 4 + delta) % 4;
        send_analog_cmd(ic->cmd_path, k_ant_cmds[ic->ant_mode]);
    } else if (ic->menu_cursor == 9) {
        ic->vsign_pos = !ic->vsign_pos;
        snprintf(cmd, sizeof cmd, "set-ntsc-vflip %d\n", ic->vsign_pos);
        send_analog_cmd(ic->cmd_path, cmd);
    } else if (ic->menu_cursor == 10) {
        ic->aspect_16_9 = !ic->aspect_16_9;
        send_analog_cmd(ic->cmd_path, ic->aspect_16_9 ? "set-aspect 16:9\n" : "set-aspect 4:3\n");
    } else if (ic->menu_cursor == SATURATION_ROW) {
        ic->saturation += delta * SATURATION_STEP;
        if (ic->saturation > SATURATION_MAX) ic->saturation = SATURATION_MIN;
        if (ic->saturation < SATURATION_MIN) ic->saturation = SATURATION_MAX;
        snprintf(cmd, sizeof cmd, "set-sat %d\n", ic->saturation);
        send_analog_cmd(ic->cmd_path, cmd);
    } else if (ic->menu_cursor == OSD_ROW) {
        ic->show_osd = !ic->show_osd;
    }
    save_analog_conf(ic);
}

static void input_poll(input_ctl_t *ic)
{
    if (!guard_alive() || access(PATH_DISP_STOP, F_OK) == 0) {
        g_stop = 1;
        return;
    }
    struct input_event ev;
    uint64_t now = now_us();
    static int guard_inputs;
    if (guard_on && !guard_inputs) {
        /* The UI just attached: its event1..3 are new devices. */
        guard_inputs = 1;
        for (int i = 1; i < 4; i++) {
            if (ic->fds[i] >= 0)
                close(ic->fds[i]);
            ic->fds[i] = -1;
        }
        ic->reopen_at = 0;
    }
    if (now >= ic->reopen_at) {
        input_open_missing(ic, 1);
        ic->reopen_at = now + 1000000ULL;
    }
    if (ic->back_down_us > 0 && (now - ic->back_down_us) >= 1200000ULL) {
        fprintf(stderr, "n3_analog_disp: Back held >=1.2s -> exiting Analog to O4\n");
        g_stop = 1;
        return;
    }
    for (int i = 0; i < 4; i++) {
        if (ic->fds[i] < 0) continue;
        ssize_t got;
        while ((got = read(ic->fds[i], &ev, sizeof ev)) == (ssize_t)sizeof ev) {
            if (ev.type != EV_KEY) continue;
            if (ev.value == 1) fprintf(stderr,"Analog input event%d key=%u menu=%d row=%d\n",
                                       i,ev.code,ic->menu_open,ic->menu_cursor);
            if (playing && ev.value == 1) {
                end_replay();
                if (ev.code == KEY_BACK) ic->back_down_us = now;
                continue;
            }
            if (ev.code == KEY_BACK || ev.code == KEY_ESC) {
                if (ev.value == 1) {
                    ic->back_down_us = now;
                    if (ic->menu_open) {
                        /* Short tap Back moves to the next menu row (works with N3's 2 hardware GPIO keys!) */
                        ic->menu_cursor = (ic->menu_cursor + 1) % MENU_ROWS;
                        continue;
                    }
                    if (ic->last_back_tap_us > 0 && (now - ic->last_back_tap_us) < 450000ULL) {
                        fprintf(stderr, "n3_analog_disp: Back double-tap -> exiting Analog to O4\n");
                        g_stop = 1;
                        return;
                    }
                    ic->last_back_tap_us = now;
                } else if (ev.value == 0) {
                    ic->back_down_us = 0;
                }
                continue;
            }
            if (ev.value != 1) continue; /* key press only */

            if (ic->menu_open) {
                if (ev.code == KEY_UP) {
                    ic->menu_cursor = (ic->menu_cursor + MENU_ROWS - 1) % MENU_ROWS;
                } else if (ev.code == KEY_DOWN) {
                    ic->menu_cursor = (ic->menu_cursor + 1) % MENU_ROWS;
                } else if (ev.code == KEY_LEFT || ev.code == KEY_RIGHT) {
                    apply_menu_change(ic, (ev.code == KEY_RIGHT) ? 1 : -1);
                } else if (ev.code == KEY_ENTER || ev.code == KEY_OK) {
                    if (ic->menu_cursor == PLAY_ROW) {
                        apply_menu_change(ic, 0);
                    } else if (ic->menu_cursor < SCAN_ROW) {
                        apply_menu_change(ic, 1);
                    } else if (ic->menu_cursor == SCAN_ROW) {
                        send_analog_cmd(ic->cmd_path, "search common\n");
                        ic->menu_open = 0;
                    } else if (ic->menu_cursor == EXIT_ROW) {
                        fprintf(stderr, "n3_analog_disp: menu Exit to O4 selected\n");
                        g_stop = 1;
                        return;
                    } else {
                        ic->menu_open = 0;
                    }
                }
                continue;
            }

            /* Direct quick-controls when menu is closed */
            if (ev.code == KEY_ENTER || ev.code == KEY_OK) {
                ic->menu_open = 1;
                if (!svc_busy()) {
                    clip_count = 0;
                    strcpy(replay_label, "DVR CLIPS   [OK TO BROWSE]");
                }
            } else if (ev.code == KEY_RIGHT) {
                ic->ch_idx = (ic->ch_idx + 1) % 8;
                send_tune(ic);
            } else if (ev.code == KEY_LEFT) {
                ic->ch_idx = (ic->ch_idx + 7) % 8;
                send_tune(ic);
            } else if (ev.code == KEY_UP) {
                ic->band_idx = (ic->band_idx + 1) % 5;
                send_tune(ic);
            } else if (ev.code == KEY_DOWN) {
                ic->band_idx = (ic->band_idx + 4) % 5;
                send_tune(ic);
            }
        }
        /* A removed device (dji_glasses stopped or restarted) reads ENODEV. */
        if (got < 0 && errno == ENODEV) {
            close(ic->fds[i]);
            ic->fds[i] = -1;
        }
    }
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--avc-test"))
        _exit(avc_run(1, 1, 0, 1));
    if (argc == 5 && !strcmp(argv[1], "--avc"))
        _exit(avc_run(0, atoi(argv[2]), atoi(argv[3]), atoi(argv[4])));
    const char *shm_path = DEFAULT_SHM_PATH;
    const char *cmd_path = DEFAULT_CMD_PATH;
    int synth_test = 0;
    int duration_sec = 0;
    int no_osd = 0;
    int init_band = 0; /* R */
    int init_ch = 4;   /* ch 5 (0-based) */
    int cli_band_set = 0;
    int cli_ch_set = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--shm") == 0 && i + 1 < argc) {
            shm_path = argv[++i];
        } else if (strcmp(argv[i], "--cmd") == 0 && i + 1 < argc) {
            cmd_path = argv[++i];
        } else if (strcmp(argv[i], "--band") == 0 && i + 1 < argc) {
            char b = argv[++i][0];
            if (b >= 'a' && b <= 'z') b = (char)(b - 'a' + 'A');
            for (int k = 0; k < 5; k++) {
                if (k_band_names[k] == b) { init_band = k; cli_band_set = 1; break; }
            }
        } else if (strcmp(argv[i], "--ch") == 0 && i + 1 < argc) {
            int c = atoi(argv[++i]);
            if (c >= 1 && c <= 8) { init_ch = c - 1; cli_ch_set = 1; }
        } else if (strcmp(argv[i], "--synth-test") == 0) {
            synth_test = 1;
        } else if (strcmp(argv[i], "--no-osd") == 0) {
            no_osd = 1;
        } else if (strcmp(argv[i], "--duration") == 0 && i + 1 < argc) {
            duration_sec = atoi(argv[++i]);
        }
    }

    /* Pin display thread to Core 3 (isolated from USB Core 0 & CVBS decode Cores 1-2) + SCHED_FIFO prio 20 */
    {
        cpu_set_t cpuset;
        CPU_ZERO(&cpuset);
        CPU_SET(3, &cpuset);
        int aff_rc = sched_setaffinity(0, sizeof cpuset, &cpuset);
        int rt_rc = display_thread_sched(1);
        fprintf(stderr, "n3_analog_disp: RT pin core=3 (aff=%d fifo20=%d)\n", aff_rc, rt_rc);
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    void *h_hal = dlopen("libduml_hal.so", RTLD_NOW | RTLD_GLOBAL);
    if (!h_hal) {
        fprintf(stderr, "dlopen libduml_hal.so failed: %s\n", dlerror());
        return 1;
    }

    fn_hal_init_t     hal_init     = (fn_hal_init_t)must_sym(h_hal, "duss_hal_initialize");
    fn_dev_open_t     dev_open     = (fn_dev_open_t)must_sym(h_hal, "duss_hal_device_open");
    fn_dev_start_t    dev_start    = (fn_dev_start_t)must_sym(h_hal, "duss_hal_device_start");
    fn_mem_alloc_t    mem_alloc    = (fn_mem_alloc_t)must_sym(h_hal, "duss_hal_mem_alloc");
    fn_mem_map_t      mem_map      = (fn_mem_map_t)must_sym(h_hal, "duss_hal_mem_map");
    fn_disp_open_t    disp_open    = (fn_disp_open_t)must_sym(h_hal, "duss_hal_display_open");
    fn_disp_acquire_t disp_acquire = (fn_disp_acquire_t)must_sym(h_hal, "duss_hal_display_aquire_plane");
    fn_disp_blend_t   disp_blend   = (fn_disp_blend_t)must_sym(h_hal, "duss_hal_display_plane_blending_set");
    fn_disp_push_t    disp_push    = (fn_disp_push_t)must_sym(h_hal, "duss_hal_display_push_frame");
    void *attach_ion  = must_sym(h_hal, "duss_hal_attach_ion_mem");
    void *detach_ion  = must_sym(h_hal, "duss_hal_detach_ion_mem");
    void *attach_disp = must_sym(h_hal, "duss_hal_attach_disp");
    void *detach_disp = must_sym(h_hal, "duss_hal_detach_disp");
    if (!hal_init || !dev_open || !dev_start || !mem_alloc || !mem_map ||
        !disp_open || !disp_acquire || !disp_blend || !disp_push) {
        return 1;
    }

    static duss_hal_dev_desc_t devs[3];
    devs[0] = (duss_hal_dev_desc_t){ "/dev/ion0", attach_ion, detach_ion, NULL };
    devs[1] = (duss_hal_dev_desc_t){ "/dev/dji_display", attach_disp, detach_disp, NULL };
    devs[2] = (duss_hal_dev_desc_t){ NULL, NULL, NULL, NULL };

    int rc = hal_init(devs);
    if (rc != 0) { fprintf(stderr, "hal_init ret=%d\n", rc); _exit(1); }

    uint32_t zero = 0;
    void *ion = NULL, *disp_dev = NULL, *disp_inst = NULL;
    if (dev_open("/dev/ion0", &zero, &ion) != 0 || dev_start(ion, &zero) != 0) {
        fprintf(stderr, "ion open/start failed\n");
        _exit(1);
    }
    if (dev_open("/dev/dji_display", &zero, &disp_dev) != 0 || disp_open(disp_dev, &disp_inst, 0) != 0) {
        fprintf(stderr, "disp open failed\n");
        _exit(1);
    }

    int8_t plane = PLANE_VIDEO0;
    rc = disp_acquire(disp_inst, ACQUIRE_MODE_DISP, &plane);
    if (rc != 0 || plane != PLANE_VIDEO0) { fprintf(stderr, "VIDEO0 acquire plane=%d ret=%d\n", plane, rc); _exit(1); }

    duss_disp_blend_t bl;
    memset(&bl, 0, sizeof bl);
    bl.enable = 1;
    bl.glb_alpha_en = 1;
    bl.glb_alpha_val = 255;
    bl.order = 0;
    rc = disp_blend(disp_inst, plane, &bl);
    if (rc != 0) { fprintf(stderr, "disp_blend ret=%d\n", rc); _exit(1); }

    int (*reg_cb)(void *, int8_t, void *, void *) =
        must_sym(h_hal, "duss_hal_display_register_frame_cycle_callback");
    if (!reg_cb || reg_cb(disp_inst, plane, (void *)recycle_frame, NULL)) {
        fprintf(stderr, "VIDEO0 recycle callback registration failed\n");
        _exit(1);
    }
    void *ion_mem[NBUFS] = {0}, *ion_va[NBUFS] = {0};
    const size_t buf_bytes = DISP_STRIDE * ((DISP_H + 15) & ~15) * 3 / 2 + 4096u;
    for (int i = 0; i < NBUFS; i++) {
        if (mem_alloc(ion, &ion_mem[i], buf_bytes, 0x80, 0, 0) != 0 ||
            mem_map(ion_mem[i], &ion_va[i]) != 0) {
            fprintf(stderr, "VIDEO0 NV12 ION alloc/map [%d] failed\n", i);
            _exit(1);
        }
        desc[i] = calloc(1, FRM_DESC_SZ);
        if (!desc[i]) {
            fprintf(stderr, "calloc(FRM_DESC_SZ) [%d] failed\n", i);
            _exit(1);
        }
        PUT_PTR(desc[i], 0x20, ion_mem[i]);
        PUT_U32(desc[i], 0x28, DUSS_FMT_NV12);
        PUT_U32(desc[i], 0x38, DISP_W);
        PUT_U32(desc[i], 0x3c, DISP_H);
        PUT_U32(desc[i], 0x40, DISP_STRIDE);
        PUT_U32(desc[i], 0x4c, DISP_H);
        PUT_U32(desc[i], 0x50, (uint32_t)(DISP_STRIDE * DISP_H));
        PUT_U32(desc[i], 0x5c, DISP_STRIDE);
        PUT_U32(desc[i], 0x60, DISP_STRIDE * DISP_H);
        PUT_U32(desc[i], 0x68, DISP_H / 2);
        PUT_U32(desc[i], 0x6c, DISP_STRIDE * DISP_H / 2);
        PUT_U32(desc[i], 0xb0, 2);
    }

    fprintf(stderr, "n3_analog_disp: plane=%d 1920x1080 NV12 ready (mode=%s)\n",
            plane, synth_test ? "synth-test" : shm_path);

    input_ctl_t ic = {0};
    input_init(&ic, cmd_path, init_band, init_ch, !no_osd);
    if (!synth_test) {
        load_and_apply_analog_conf(&ic, cli_band_set, cli_ch_set);
    }

    uint32_t *work_canvas = malloc(CANVAS_W * CANVAS_H * 4);
    if (!work_canvas) {
        fprintf(stderr, "malloc(work_canvas) failed\n");
        _exit(1);
    }
    if (!render_helpers_start()) fprintf(stderr, "NV12 using single-thread fallback\n");
    uint64_t t_start = now_us();
    uint64_t t_report = t_start;
    uint32_t frames = 0;
    double cur_fps = 0.0;
    uint64_t blit_us = 0, scale_us = 0, prestage_us = 0;

    if (synth_test) {
        while (!g_stop) {
            input_poll(&ic);
            render_synth_frame(work_canvas, frames);
            if (!no_osd) {
                char osd[96];
                snprintf(osd, sizeof osd, "N3 ANALOG SYNTH TEST | %.1f FPS | HOLD BACK TO EXIT", cur_fps);
                draw_osd_banner(work_canvas, osd);
            }
            int slot = next_surface(frames);
            render_nv12(work_canvas, CANVAS_H, CANVAS_W, NULL, NULL, ion_va[slot]);
            if (disp_push(disp_inst, plane, desc[slot])) {
                fprintf(stderr, "VIDEO0 synth push failed\n");
                _exit(1);
            }
            frames++;
            uint64_t now = now_us();
            if (duration_sec > 0 && (now - t_start) >= (uint64_t)duration_sec * 1000000ULL) break;
            if (now - t_report >= 1000000ULL) {
                cur_fps = (double)frames * 1e6 / (double)(now - t_start);
                fprintf(stderr, "synth: frames=%u fps=%.1f\n", frames, cur_fps);
                t_report = now;
            }
            usleep(14000);
        }
        free(work_canvas);
        _exit(0);
    }

    /* Live SHM mode */
    int fd = -1;
    uint64_t t_wait_osd = 0;
    uint32_t surf_seq = 0;
    int wait_phase = 0; /* 0 = waiting for shm_path, 1 = waiting for SHM3 size */
    struct stat st;
    while (!g_stop) {
        input_poll(&ic);
        if (wait_phase == 0) {
            fd = open(shm_path, O_RDONLY);
            if (fd >= 0) {
                wait_phase = 1;
            }
        }
        if (wait_phase == 1) {
            if (fstat(fd, &st) == 0 && (size_t)st.st_size >= sizeof(sdr_shm3_t)) break;
        }
        uint64_t now = now_us();
        if (duration_sec > 0 && (now - t_start) >= (uint64_t)duration_sec * 1000000ULL) {
            fprintf(stderr, "n3_analog_disp: timed out waiting for %s\n", shm_path);
            _exit(0);
        }
        if ((now - t_start) >= 1000000ULL && (now - t_wait_osd) >= 500000ULL) {
            t_wait_osd = now;
            memset(work_canvas, 0, CANVAS_W * CANVAS_H * sizeof(uint32_t));
            char msg[96];
            const char *stage = (wait_phase == 0) ? "LOCKING SPARROW2 RX..." : "STARTING SDR STREAM...";
            snprintf(msg, sizeof msg, "N3 ANALOG %c%d (%u MHZ) | %s (HOLD BACK 1.2s TO EXIT)",
                     k_band_names[ic.band_idx], ic.ch_idx + 1, k_band_freqs[ic.band_idx][ic.ch_idx], stage);
            draw_osd_banner(work_canvas, msg);
            int slot = next_surface(surf_seq++);
            render_nv12(work_canvas, CANVAS_H, CANVAS_W, NULL, NULL, ion_va[slot]);
            (void)disp_push(disp_inst, plane, desc[slot]);
        }
        usleep(50000);
    }
    if (g_stop || fd < 0) _exit(0);
    sdr_shm3_t *shm = mmap(NULL, sizeof(sdr_shm3_t), PROT_READ, MAP_SHARED, fd, 0);
    if (shm == MAP_FAILED) {
        fprintf(stderr, "mmap %s failed: %s\n", shm_path, strerror(errno));
        _exit(1);
    }
    fprintf(stderr, "n3_analog_disp: mapped SHM3 %s (magic=0x%08x commit=%u)\n",
            shm_path, shm->magic, shm->commit_seq);
    struct stat mapped_st;
    if (fstat(fd, &mapped_st) != 0) memset(&mapped_st, 0, sizeof mapped_st);
    /* A stream that stops committing (radio reset, daemon restart) must not leave the
     * last field frozen on VIDEO0 as if it were live: after STALE_FRAME_US without a
     * new frame, show NO SIGNAL (with the quick menu, which stays usable), and check
     * whether the daemon re-created the SHM file under a new inode (audit P0-9). */
    const uint64_t STALE_FRAME_US = 150000ULL;
    uint64_t last_frame_us = now_us(), last_stale_draw_us = 0, last_inode_check_us = 0;

    uint32_t last_commit = 0;
    uint32_t last_report_frames = 0;
    int pending_slot = -1;
    yuv_stage_t staged;
    memset(&staged, 0, sizeof staged);
    while (!g_stop) {
        avi_active = !!(shm->hud_meta & (1u << 10));
        avi_error = !!(shm->hud_meta & (1u << 28));
        int was_playing = playing;
        input_poll(&ic);
        if (g_stop) break;
        if (was_playing && !playing) {
            t_report = now_us();
            last_report_frames = frames;
            blit_us = scale_us = prestage_us = 0;
            staged.gen = 0;
        }
        dvr_poll(&ic);
        if (playing) {
            if (duration_sec > 0 && now_us() - t_start >= (uint64_t)duration_sec * 1000000ULL) break;
            if (now_us() < next_frame) { usleep(5000); continue; }
            unsigned delay = 0;
            if (!replay_frame(&player,work_canvas,&delay)) {
                end_replay();
                staged.gen = 0;
                t_report = now_us();
                last_report_frames = frames;
                blit_us = scale_us = prestage_us = 0;
                continue;
            }
            next_frame += delay;
            if (pending_slot < 0) pending_slot = next_surface(surf_seq++);
            render_nv12(work_canvas,CANVAS_H,CANVAS_W,NULL,"DVR PLAYBACK | ANY KEY: LIVE",ion_va[pending_slot]);
            if (disp_push(disp_inst,plane,desc[pending_slot])) break;
            pending_slot = -1;
            staged.gen = 0;
            continue;
        }
        if (pending_slot < 0) pending_slot = next_surface(surf_seq++);
        uint32_t cur_commit = __atomic_load_n(&shm->commit_seq, __ATOMIC_ACQUIRE);
        if (cur_commit == last_commit) {
            uint32_t cur_pub = __atomic_load_n(&shm->pub_seq, __ATOMIC_ACQUIRE);
            prestage_us += try_prestage_yuv(shm, ic.aspect_16_9,
                                            ic.menu_open ? PRESTAGE_ROWS_MENU : PRESTAGE_ROWS,
                                            ion_va[pending_slot], &staged);
            cur_commit = __atomic_load_n(&shm->commit_seq, __ATOMIC_ACQUIRE);
            if (cur_commit == last_commit &&
                __atomic_load_n(&shm->pub_seq, __ATOMIC_ACQUIRE) == cur_pub) {
                struct timespec ts = { 0, 40000000 }; /* 40 ms */
                syscall(SYS_futex, (uint32_t *)&shm->pub_seq, FUTEX_WAIT, cur_pub, &ts, NULL, 0);
                uint64_t now = now_us();
                if (duration_sec > 0 && (now - t_start) >= (uint64_t)duration_sec * 1000000ULL) break;
                if (now - last_inode_check_us >= 500000ULL) {
                    last_inode_check_us = now;
                    struct stat path_st;
                    if (stat(shm_path, &path_st) == 0 && (path_st.st_ino != mapped_st.st_ino ||
                                                          path_st.st_dev != mapped_st.st_dev) &&
                        (size_t)path_st.st_size >= sizeof(sdr_shm3_t)) {
                        int nfd = open(shm_path, O_RDONLY | O_CLOEXEC);
                        sdr_shm3_t *nshm = nfd >= 0 ? mmap(NULL, sizeof(sdr_shm3_t), PROT_READ, MAP_SHARED, nfd, 0)
                                                    : MAP_FAILED;
                        if (nshm != MAP_FAILED && fstat(nfd, &mapped_st) == 0) {
                            munmap(shm, sizeof(sdr_shm3_t));
                            close(fd);
                            shm = nshm;
                            fd = nfd;
                            last_commit = 0;
                            staged.gen = 0; staged.done_y = 0;
                            fprintf(stderr, "n3_analog_disp: SHM3 re-created; re-mapped %s\n", shm_path);
                            continue;
                        }
                        if (nshm != MAP_FAILED) munmap(nshm, sizeof(sdr_shm3_t));
                        if (nfd >= 0) close(nfd);
                    }
                }
                if (now - last_frame_us >= STALE_FRAME_US && now - last_stale_draw_us >= 100000ULL) {
                    last_stale_draw_us = now;
                    staged.gen = 0; staged.done_y = 0;
                    for (unsigned i = 0; i < CANVAS_W * CANVAS_H; i++) work_canvas[i] = 0xff101010u;
                    char msg[96];
                    snprintf(msg, sizeof msg, "NO SIGNAL | %c%d %u MHZ | RECOVERING STREAM... | OK:MENU",
                             k_band_names[ic.band_idx], ic.ch_idx + 1, k_band_freqs[ic.band_idx][ic.ch_idx]);
                    draw_osd_banner(work_canvas, msg);
                    if (ic.menu_open)
                        draw_quick_menu(work_canvas, ic.menu_cursor, ic.band_idx, ic.ch_idx,
                                        ic.std_mode, ic.fast_bw, ic.preset, access(BW5_ACTIVE_PATH, F_OK) == 0,
                                        ic.auto_level, ic.ant_mode, ic.vsign_pos,
                                        ic.aspect_16_9, ic.show_osd, ic.saturation,
                                        worker || avi_active, 0);
                    render_nv12(work_canvas, CANVAS_H, CANVAS_W, NULL, NULL, ion_va[pending_slot]);
                    if (disp_push(disp_inst, plane, desc[pending_slot])) break;
                    pending_slot = -1;
                }
                continue;
            }
            if (cur_commit == last_commit) continue;
        }
        last_commit = cur_commit;
        if (shm->magic != SDR_SHM3_MAGIC) { staged.gen = 0; staged.done_y = 0; continue; }
        last_frame_us = now_us();
        uint32_t sidx = __atomic_load_n(&shm->active_slot, __ATOMIC_ACQUIRE) % SHM3_NSLOTS;
        const sdr_shm3_slot_t *sl = &shm->slot[sidx];
        uint32_t sgen = __atomic_load_n(&sl->gen, __ATOMIC_ACQUIRE);
        uint32_t sw = sl->w, sh = sl->h, sstride = sl->stride, sfmt = sl->fmt;
        if (sw == 0 || sh == 0 || sw > SHM3_MAX_W || sh > SHM3_MAX_H ||
            sstride < sw || sstride > SHM3_MAX_W ||
            (uint64_t)sh * (uint64_t)sstride > (uint64_t)SHM3_MAX_W * (uint64_t)SHM3_MAX_H) {
            staged.gen = 0; staged.done_y = 0;
            continue;
        }

        char osd[96];
        osd[0] = '\0';
        if (ic.show_osd) {
            snprintf(osd, sizeof osd, "N3 %c%d %uMHZ | RSSI %dDB | %.1f FPS | %s %s | OK:MENU",
                     k_band_names[ic.band_idx], ic.ch_idx + 1,
                     shm->freq_mhz, shm->signal_db, cur_fps,
                     ic.fast_bw ? "BW" : "CLR", k_ant_names[ic.ant_mode]);
        }

        int dvr_rec = (shm->hud_meta & (1u << 10)) ? 1 : 0;
        unsigned dvr_sec = (shm->hud_meta >> 11) & 0x1fffu;
        if (worker) {
            dvr_rec = 1;
            dvr_sec = (unsigned)((now_us()-started)/1000000);
            snprintf(osd, sizeof osd, "REC MP4 %02u:%02u | %uMHZ | OK:MENU", dvr_sec/60,dvr_sec%60,shm->freq_mhz);
        }
        /* Recording stopped, rolled over or failed: always shown, OSD on or off. */
        const char *notice = dvr_notice_text();
        if (notice)
            snprintf(osd, sizeof osd, "%s", notice);
        int banner = ic.show_osd || worker || notice;
        int slot = pending_slot;
        pending_slot = -1;
        uint64_t start_blit = now_us();
        if (sfmt & SHM3_FMT_YUV) {
            if (sw != CANVAS_W) _exit(1);
            int staged_ok = (staged.gen != 0u && staged.gen == sgen && staged.slot == sidx &&
                             staged.w == sw && staged.h == sh && staged.stride == sstride &&
                             staged.fmt == sfmt && staged.aspect == ic.aspect_16_9);
            int y_from = staged_ok ? staged.done_y : 0;
            yuv_overlay overlay = {.canvas = work_canvas};
            if (ic.menu_open) {
                memset(work_canvas + MENU_TOP * CANVAS_W, 0, MENU_HEIGHT * CANVAS_W * sizeof *work_canvas);
                draw_quick_menu(work_canvas, ic.menu_cursor, ic.band_idx, ic.ch_idx,
                                ic.std_mode, ic.fast_bw, ic.preset, access(BW5_ACTIVE_PATH, F_OK) == 0,
                                ic.auto_level, ic.ant_mode, ic.vsign_pos,
                                ic.aspect_16_9, ic.show_osd, ic.saturation,
                                dvr_rec, dvr_sec);
                overlay.rect[overlay.count++] = (overlay_rect){MENU_TOP, MENU_TOP + MENU_HEIGHT, 150, 490};
            }
            if (banner) {
                memset(work_canvas + (CANVAS_H-23) * CANVAS_W, 0, 15 * CANVAS_W * sizeof *work_canvas);
                draw_osd_banner(work_canvas, osd);
                unsigned right = 26 + 6 * strlen(osd);
                if (right > CANVAS_W) right = CANVAS_W;
                overlay.rect[overlay.count++] = (overlay_rect){CANVAS_H-23, CANVAS_H-8, 10, right};
            }
            uint32x4_t alpha = vdupq_n_u32(0);
            for (unsigned i = 0; i < SHM3_OVL_W * SHM3_OVL_H; i += 4)
                alpha = vorrq_u32(alpha, vld1q_u32(shm->ovl + i));
            if (vmaxvq_u32(alpha) >> 24) {
                memcpy(work_canvas, shm->ovl, SHM3_OVL_W * SHM3_OVL_H * sizeof *work_canvas);
                overlay.rect[overlay.count++] = (overlay_rect){0, SHM3_OVL_H, 0, SHM3_OVL_W};
            }
            const uint64_t start_scale = now_us();
            render_yuv_finish(shm->pixels[sidx], sh, sstride, sfmt, ic.aspect_16_9,
                              ion_va[slot], &overlay, y_from, !staged_ok);
            scale_us += now_us() - start_scale;
        } else if (!ic.menu_open && !(sfmt & SHM3_FMT_UI) && sw == CANVAS_W && ic.aspect_16_9) {
            render_nv12(shm->pixels[sidx], sh, sstride, shm->ovl, osd, ion_va[slot]);
        } else {
            resample_shm3_to_640x360(shm->pixels[sidx], sw, sh, sstride, shm->ovl,
                                     ic.aspect_16_9, (sfmt & SHM3_FMT_UI), work_canvas);
            if (banner) {
                draw_osd_banner(work_canvas, osd);
            }
            if (ic.menu_open) {
                draw_quick_menu(work_canvas, ic.menu_cursor, ic.band_idx, ic.ch_idx,
                                ic.std_mode, ic.fast_bw, ic.preset, access(BW5_ACTIVE_PATH, F_OK) == 0,
                                ic.auto_level, ic.ant_mode, ic.vsign_pos,
                                ic.aspect_16_9, ic.show_osd, ic.saturation,
                                dvr_rec, dvr_sec);
            }
            render_nv12(work_canvas, CANVAS_H, CANVAS_W, NULL, NULL, ion_va[slot]);
        }
        staged.gen = 0; staged.done_y = 0;
        blit_us += now_us() - start_blit;
        rc = disp_push(disp_inst, plane, desc[slot]);
        if (rc) {
            fprintf(stderr, "VIDEO0 NV12 push failed ret=%d\n", rc);
            _exit(1);
        }
        frames++;

        uint64_t now = now_us();
        if (duration_sec > 0 && (now - t_start) >= (uint64_t)duration_sec * 1000000ULL) break;
        if (now - t_report >= 2000000ULL) {
            cur_fps = (double)(frames - last_report_frames) * 1e6 / (double)(now - t_report);
            unsigned nrep = (unsigned)(frames - last_report_frames);
            unsigned avg_blit = (unsigned)(blit_us / nrep);
            unsigned avg_scale = (unsigned)(scale_us / nrep);
            unsigned avg_work = (unsigned)((scale_us + prestage_us) / nrep);
            blit_us = scale_us = prestage_us = 0;
            last_report_frames = frames;
            fprintf(stderr, "shm3: frames=%u fps=%.1f %ux%u freq=%uMHz rssi=%ddB hsync=%u%% mode=%u blit_us=%u fmt=0x%x scale_us=%u work_us=%u\n",
                    frames, cur_fps, sw, sh, shm->freq_mhz, shm->signal_db, shm->hsync_score, shm->mode, avg_blit, sfmt, avg_scale, avg_work);
            t_report = now;
        }
    }

    /* A worker spawn still in flight on the service thread: collect its pid. */
    for (int i = 0; i < 100 && svc_busy() && !atomic_load(&svc.done); ++i) usleep(10000);
    if (atomic_load(&svc.done) == SVC_SPAWN && svc.spawn_pid > 0) worker = svc.spawn_pid;
    if (worker) {
        unlink(AVC_REQUEST);
        for (int i=0; i<150 && waitpid(worker,NULL,WNOHANG)==0; ++i) usleep(20000);
    }
    fprintf(stderr, "n3_analog_disp: exiting cleanly after %u frames\n", frames);
    free(work_canvas);
    _exit(0);
}
