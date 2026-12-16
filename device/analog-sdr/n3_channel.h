/* SPDX-License-Identifier: MIT */
/* Which channel is on: our own changes, the PC app's, and what a search ends on.
 * No files or commands.
 *
 * The receiver's scan only measures strength, and its filter passes 5 MHz to each side: channels
 * near the drone's read alike, show its picture, and interference reads like a drone. So after a
 * scan the channels that stood out are tuned in turn until one shows a picture. The picture's black
 * level tells how far the drone is from there, and the search moves to the channel it is on.
 * A drone between two channels can make each point at the other: then the closer one wins.
 * Right after a change the readings jump by several MHz, so only readings that agree count. */
#ifndef N3_CHANNEL_H
#define N3_CHANNEL_H
#include "n3_hud.h"

/* What the background reader last found. */
typedef struct {
    unsigned seq;                 /* one more with every read of the status file */
    int have;                     /* name and tuned are valid */
    char name[4];
    tuned_channel tuned;
    int sync;                     /* status_sync() */
    int has_offset, offset_khz;   /* status_offset() */
    unsigned scans;               /* how often scan-results.txt changed */
    int n_hits;                   /* channels that stood out in the last scan */
    scan_hit hits[SCAN_HITS];
    int goggles_mv;               /* 0: unknown */
    int wide_radio;               /* the 20 MHz bench mode */
} ui_readings;

typedef enum {
    CHAN_SAME,
    CHAN_OTHER,                   /* the receiver is on r->name: take it over with chan_own() */
    CHAN_TRY,                     /* tune to c->tried and look at its picture */
    CHAN_FOUND,                   /* the search ends on c->tried: tune to it, take it over */
    CHAN_BACK,                    /* a search found nothing: tune back to c->name */
    CHAN_SCAN_FAILED,             /* our scan never finished, or no picture came after it */
} chan_event;

#define CHAN_TRIES 6
#define CHAN_READS 4              /* the last readings with a picture, which have to agree */
typedef struct {
    char name[4];                 /* the channel shown */
    unsigned mhz;
    uint64_t own_until;           /* until then the status file may still name the old channel */
    char other[4];                /* a different channel in the status file, and its reads in a row */
    int other_reads;
    unsigned seq;
    uint64_t scan_since;          /* our own scan; 0: none */
    unsigned scans;               /* scan reports dealt with */
    /* the channels to try after a scan */
    scan_hit tries[CHAN_TRIES + 1], tried;
    int n_tries, at, moves;       /* moves since tries[at] */
    unsigned from;                /* the channel the last move came from; 0: none */
    uint64_t try_since;
    int arrived, away;            /* the receiver was on it; reads since then on another one */
    int n_reads, sync[CHAN_READS], khz[CHAN_READS]; /* the last readings with a picture, a ring */
    scan_hit seen;                /* the channel with a picture closest to the drone so far */
    int seen_khz, best;           /* how far the drone was from it, and its share of good lines */
} chan_state;
#define CHAN_OWN_US 10000000ULL
#define CHAN_SCAN_US 60000000ULL
#define CHAN_TRY_US 4000000ULL    /* for a channel without a picture */
#define CHAN_JUMPY_US 9000000ULL  /* for one with readings that don't agree yet */
#define CHAN_AGREE_KHZ 800        /* steady readings on B8, with half its lines lost, spread by up to 700 */
#define CHAN_SETTLE_US 1000000ULL
#define CHAN_SYNC_MIN 15          /* less is no picture */
#define CHAN_MOVES 3
#define CHAN_OWN_TRY 2            /* the old channel's place among the tries */
#define CHAN_CLOSER_KHZ 100       /* stay unless another channel fits better by this much */
#define CHAN_WORSE_SYNC 15        /* a picture this much worse than the one next to it is not the right one */
#define CHAN_NEXT_MHZ 2

/* Also ends a search. */
static void chan_own(chan_state *c, const char *name, unsigned mhz, uint64_t now)
{
    char keep[4];                 /* name may be in c */
    snprintf(keep, sizeof keep, "%.3s", name);
    *c = (chan_state){ .mhz = mhz, .own_until = now + CHAN_OWN_US, .seq = c->seq,
                        .scans = c->scans, .tried = c->tried };
    memcpy(c->name, keep, sizeof keep);
}

static void chan_scan(chan_state *c, const ui_readings *r, uint64_t now)
{
    c->scan_since = now;
    c->scans = r->scans;
    c->n_tries = 0;
}

/* Searching, or trying what the search found: the channel may change at any time. */
static int chan_busy(const chan_state *c)
{
    return c->scan_since || c->n_tries;
}

/* Fills c->tries, the strongest first. Of two names for one frequency the one in use stays.
 * The old channel is tried as well: its drone may have been switched on after the scan. */
static void chan_plan(chan_state *c, const ui_readings *r)
{
    int used[SCAN_HITS] = { 0 };
    c->n_tries = c->best = 0;
    while (c->n_tries < CHAN_TRIES) {
        int pick = -1;
        for (int i = 0; i < r->n_hits; i++)
            if (!used[i] && (pick < 0 || r->hits[i].level > r->hits[pick].level)) pick = i;
        if (pick < 0) break;
        scan_hit h = r->hits[pick];
        for (int i = 0; i < r->n_hits; i++) {
            if (r->hits[i].mhz != h.mhz) continue;
            used[i] = 1;
            if (!strcmp(r->hits[i].name, c->name)) h = r->hits[i];
        }
        c->tries[c->n_tries++] = h;
    }
    if (!c->n_tries || !c->mhz) return;
    for (int i = 0; i < c->n_tries; i++)
        if (c->tries[i].mhz == c->mhz) return;
    int i = c->n_tries++;
    for (; i > CHAN_OWN_TRY; i--) c->tries[i] = c->tries[i - 1];
    c->tries[i] = (scan_hit){ .mhz = c->mhz };
    memcpy(c->tries[i].name, c->name, sizeof c->name);
}

/* The channel of the menu's grid nearest to khz, or the one tried when that fits as well. */
static scan_hit chan_nearest(const chan_state *c, int khz)
{
    scan_hit best = { .mhz = 0 };
    int apart = 1 << 30;
    for (int i = 0; i < MENU_BANDS * MENU_CHANNELS; i++) {
        const unsigned mhz = k_ui_mhz[i / MENU_CHANNELS][i % MENU_CHANNELS];
        const int d = abs((int)mhz * 1000 - khz);
        char name[4] = { "RFEBA"[i / MENU_CHANNELS], (char)('1' + i % MENU_CHANNELS), 0 };
        if (d > apart || (d == apart && strcmp(name, c->name))) continue;
        apart = d;
        best = (scan_hit){ .mhz = mhz };
        memcpy(best.name, name, sizeof name);
    }
    return abs((int)c->tried.mhz * 1000 - khz) <= apart + CHAN_CLOSER_KHZ ? c->tried : best;
}

static chan_event chan_try(chan_state *c, scan_hit h, uint64_t now)
{
    c->tried = h;
    c->try_since = now;
    c->arrived = c->away = c->n_reads = 0;
    return CHAN_TRY;
}

static chan_event chan_back(chan_state *c, uint64_t now)
{
    chan_own(c, c->name, c->mhz, now);
    return CHAN_BACK;
}

/* The file is read more often than it is written, so the same values again are no new reading. */
static void chan_reading(chan_state *c, int sync, int khz)
{
    const int last = (c->n_reads + CHAN_READS - 1) % CHAN_READS;
    if (c->n_reads && c->sync[last] == sync && c->khz[last] == khz) return;
    c->sync[c->n_reads % CHAN_READS] = sync;
    c->khz[c->n_reads++ % CHAN_READS] = khz;
}

/* How far apart the last readings are; *khz and *sync: their middle and average. */
static int chan_spread(const chan_state *c, int *khz, int *sync)
{
    const int n = c->n_reads < CHAN_READS ? c->n_reads : CHAN_READS;
    int lo = c->khz[0], hi = lo, sum = 0, good = 0;
    for (int i = 0; i < n; i++) {
        if (c->khz[i] < lo) lo = c->khz[i];
        if (c->khz[i] > hi) hi = c->khz[i];
        sum += c->khz[i];
        good += c->sync[i];
    }
    *khz = n > 2 ? (sum - lo - hi) / (n - 2) : sum / n;
    *sync = good / n;
    return hi - lo;
}

static chan_event chan_found(chan_state *c)
{
    c->tried = c->seen;
    c->n_tries = 0;
    return CHAN_FOUND;
}

static chan_event chan_look(chan_state *c, const ui_readings *r, uint64_t now)
{
    if (r->have && r->seq != c->seq) {
        c->seq = r->seq;
        if (strcmp(r->name, c->tried.name)) {
            if (c->arrived && ++c->away == 2) { /* the PC app picked another channel */
                c->n_tries = 0;
                return CHAN_OTHER;
            }
        } else {
            c->arrived = 1;
            c->away = 0;
            if (now - c->try_since >= CHAN_SETTLE_US && r->has_offset && r->sync >= CHAN_SYNC_MIN)
                chan_reading(c, r->sync, r->offset_khz);
        }
    }
    const int some = c->n_reads >= CHAN_READS / 2;
    const int timeout = now - c->try_since >= (some ? CHAN_JUMPY_US : CHAN_TRY_US);
    int khz = 0, sync = 0;
    if (!timeout && (c->n_reads < CHAN_READS || chan_spread(c, &khz, &sync) > CHAN_AGREE_KHZ)) return CHAN_SAME;
    if (some) {
        chan_spread(c, &khz, &sync);
        if (c->best >= sync + CHAN_WORSE_SYNC && abs((int)c->seen.mhz - (int)c->tried.mhz) <= CHAN_NEXT_MHZ)
            return chan_found(c);
        const scan_hit to = chan_nearest(c, (int)c->tried.mhz * 1000 + khz);
        if (to.mhz == c->tried.mhz || !c->best || abs(khz) < c->seen_khz) {
            c->seen = c->tried;
            c->seen_khz = abs(khz);
            c->best = sync;
        }
        if (to.mhz == c->seen.mhz || to.mhz == c->from || c->moves == CHAN_MOVES) return chan_found(c);
        c->moves++;
        c->from = c->tried.mhz;
        return chan_try(c, to, now);
    }
    c->moves = 0;
    c->from = 0;
    if (++c->at < c->n_tries) return chan_try(c, c->tries[c->at], now);
    return c->best ? chan_found(c) : chan_back(c, now);
}

/* live: the receiver is sending pictures of one channel, not scanning. */
static chan_event chan_poll(chan_state *c, const ui_readings *r, int live, uint64_t now)
{
    if (c->scan_since && (!live || r->scans == c->scans)) {
        if (now - c->scan_since < CHAN_SCAN_US) return CHAN_SAME;
        c->scan_since = 0;
        return CHAN_SCAN_FAILED;
    }
    if (live && r->scans != c->scans) { /* also a report that came late, or the PC app's */
        c->scans = r->scans;
        c->scan_since = 0;
        chan_plan(c, r);
        c->at = c->moves = 0;
        c->from = 0;
        return c->n_tries ? chan_try(c, c->tries[0], now) : chan_back(c, now);
    }
    if (c->n_tries) return chan_look(c, r, now);
    if (!live || !r->have || r->seq == c->seq) return CHAN_SAME;
    c->seq = r->seq;
    if (!strcmp(r->name, c->name)) {
        c->own_until = 0;
        c->other_reads = 0;
        return CHAN_SAME;
    }
    if (now < c->own_until) return CHAN_SAME;
    if (strcmp(r->name, c->other)) c->other_reads = 0;
    memcpy(c->other, r->name, sizeof c->other);
    return ++c->other_reads < 2 ? CHAN_SAME : CHAN_OTHER;
}
#endif
