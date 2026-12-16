/* SPDX-License-Identifier: MIT */
/* What the flight HUD shows: signal bars, one warning, the "no signal" card. No drawing or clock. */
#ifndef N3_HUD_H
#define N3_HUD_H
#include <stdint.h>

typedef enum { WARN_NONE, WARN_WEAK, WARN_NO_SIGNAL, WARN_NOTICE } hud_warn;   /* higher wins */
typedef struct {
    int locked_once;                                /* a picture locked since the last tuning */
    uint64_t good_since, bad_since, unlocked_since; /* 0: not so now */
    uint64_t tuned_at;
    int weak;
} hud_state;
typedef struct { int bars; hud_warn warn; int card; } hud_view;

/* Levels: first guesses from saved logs, to be set on a real drone signal. The only
 * place they are written. Lock is the decoder's hsync_score, 0..100. */
static const int k_hud_bars_db[4] = { -68, -62, -55, -45 };
#define HUD_LOCK_NONE 20u   /* below: no picture lock */
#define HUD_LOCK_WEAK 60u
#define HUD_LOCK_GOOD 80u
#define HUD_WEAK_US 1000000ULL
#define HUD_GOOD_US 2000000ULL
#define HUD_NO_SIGNAL_US 1000000ULL
#define HUD_CARD_US 3000000ULL
#define HUD_FROZEN_US 2000000ULL

/* Call at the start and after every change of channel. */
static void hud_tuned(hud_state *h, uint64_t now)
{
    *h = (hud_state){ .tuned_at = now };
}

static void hud_since(uint64_t *since, int so, uint64_t now)
{
    if (!so) *since = 0;
    else if (!*since) *since = now;
}

static int hud_for(uint64_t since, uint64_t now, uint64_t us)
{
    return since && now - since >= us;
}

static hud_view hud_update(hud_state *h, uint32_t lock, int db, uint64_t frame_age_us, int notice, uint64_t now)
{
    const int frozen = frame_age_us >= HUD_FROZEN_US;
    const int locked = !frozen && lock >= HUD_LOCK_NONE;
    if (locked) h->locked_once = 1;
    hud_since(&h->unlocked_since, !locked, now);
    hud_since(&h->bad_since, locked && lock < HUD_LOCK_WEAK, now);
    hud_since(&h->good_since, locked && lock > HUD_LOCK_GOOD, now);
    if (hud_for(h->bad_since, now, HUD_WEAK_US)) h->weak = 1;
    if (hud_for(h->good_since, now, HUD_GOOD_US)) h->weak = 0;

    hud_view v = { 0, WARN_NONE, 0 };
    for (int i = 0; locked && i < 4; i++) v.bars += db >= k_hud_bars_db[i];
    v.card = frozen || (!h->locked_once && now - h->tuned_at >= HUD_CARD_US);
    if (notice) v.warn = WARN_NOTICE;
    else if (v.card) v.warn = WARN_NONE; /* the card says it */
    else if (hud_for(h->unlocked_since, now, HUD_NO_SIGNAL_US)) v.warn = WARN_NO_SIGNAL;
    else if (locked && h->weak) v.warn = WARN_WEAK;
    return v;
}
#endif
