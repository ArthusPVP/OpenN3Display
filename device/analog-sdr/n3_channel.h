/* SPDX-License-Identifier: MIT */
/* Which channel is on: our own changes, the PC app's, and what a search ends on.
 * No files or commands.
 *
 * The receiver's scan only measures strength, and its filter is 10 MHz wide: A1 (5865) and
 * B8 (5866) read the same, and interference reads like a transmitter. So after a scan each
 * channel that stood out is tuned in turn, and the one with the cleanest picture stays. */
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
#define CHAN_READS 4              /* reads, 250 ms apart, that are averaged */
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
    scan_hit tries[CHAN_TRIES], tried;
    int n_tries, at, near;        /* the first near ones are within CHAN_NEAR_MHZ of the strongest */
    uint64_t try_since;
    int arrived, away;            /* the receiver was on it; reads since then on another one */
    int reads[CHAN_READS], n_reads;
    int score, best, best_at;
} chan_state;
#define CHAN_OWN_US 10000000ULL
#define CHAN_SCAN_US 60000000ULL
#define CHAN_NEAR_MHZ 3u          /* the receiver shows something of a transmitter this far away */
#define CHAN_TRY_US 4000000ULL    /* for a channel without a good picture */
#define CHAN_SETTLE_US 1000000ULL
#define CHAN_SYNC_GOOD 75         /* take it at once */
#define CHAN_SYNC_FAIR 50         /* take it when its neighbours are worse */
#define CHAN_SYNC_POOR 25         /* take it when nothing else is better */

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

static unsigned chan_apart(unsigned a, unsigned b)
{
    return a > b ? a - b : b - a;
}

/* Fills c->tries: the strongest and its neighbours, then the rest by strength. Of the channels
 * near the strongest the one shown before the search comes first. */
static void chan_plan(chan_state *c, const ui_readings *r)
{
    scan_hit left[SCAN_HITS];
    int n = r->n_hits, top = 0;
    memcpy(left, r->hits, sizeof left);
    c->n_tries = c->at = c->near = 0;
    for (int i = 1; i < n; i++) if (left[i].level > left[top].level) top = i;
    const unsigned mhz = n ? left[top].mhz : 0;
    while (n && c->n_tries < CHAN_TRIES) {
        int pick = -1;
        long long rank = -1;
        for (int i = 0; i < n; i++) {
            const int near = chan_apart(left[i].mhz, mhz) <= CHAN_NEAR_MHZ;
            const long long now = left[i].level + (near ? 1LL << 40 : 0) +
                                  (near && !strcmp(left[i].name, c->name) ? 1LL << 41 : 0);
            if (now > rank) { rank = now; pick = i; }
        }
        const scan_hit h = left[pick];
        left[pick] = left[--n];
        int twice = 0;            /* F8 and R7 are one frequency */
        for (int i = 0; i < c->n_tries; i++) twice |= c->tries[i].mhz == h.mhz;
        if (twice) continue;
        c->tries[c->n_tries++] = h;
        if (chan_apart(h.mhz, mhz) <= CHAN_NEAR_MHZ) c->near = c->n_tries;
    }
    c->best = c->best_at = 0;
}

static chan_event chan_try(chan_state *c, int at, uint64_t now)
{
    c->at = at;
    c->tried = c->tries[at];
    c->try_since = now;
    c->arrived = c->away = c->n_reads = c->score = 0;
    return CHAN_TRY;
}

static chan_event chan_back(chan_state *c, uint64_t now)
{
    chan_own(c, c->name, c->mhz, now);
    return CHAN_BACK;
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
            if (now - c->try_since >= CHAN_SETTLE_US) {
                c->reads[c->n_reads++ % CHAN_READS] = r->sync;
                int sum = 0;
                for (int i = 0; i < CHAN_READS; i++) sum += c->reads[i];
                if (c->n_reads >= CHAN_READS && sum / CHAN_READS > c->score) c->score = sum / CHAN_READS;
            }
        }
    }
    const int good = c->score >= CHAN_SYNC_GOOD;
    if (!good && now - c->try_since < CHAN_TRY_US) return CHAN_SAME;
    if (c->score > c->best) {
        c->best = c->score;
        c->best_at = c->at;
    }
    const int next = c->at + 1, last = next == c->n_tries;
    if (!good && !last && !(next >= c->near && c->best >= CHAN_SYNC_FAIR)) return chan_try(c, next, now);
    if (c->best < CHAN_SYNC_POOR) return chan_back(c, now);
    c->tried = c->tries[c->best_at];
    c->n_tries = 0;
    return CHAN_FOUND;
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
        return c->n_tries ? chan_try(c, 0, now) : chan_back(c, now);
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
