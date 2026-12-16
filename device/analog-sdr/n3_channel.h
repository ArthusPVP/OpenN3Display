/* SPDX-License-Identifier: MIT */
/* Which channel is on: our own changes, the PC app's, and the end of a scan. No files or commands. */
#ifndef N3_CHANNEL_H
#define N3_CHANNEL_H
#include "n3_hud.h"

/* What the background reader last found. */
typedef struct {
    unsigned seq;                 /* one more with every read of the status file */
    int have;                     /* name and tuned are valid */
    char name[4];
    tuned_channel tuned;
    unsigned scans;               /* how often scan-results.txt changed */
    int scan_hit;                 /* the last scan found a transmitter */
    int goggles_mv;               /* 0: unknown */
    int wide_radio;               /* the 20 MHz bench mode */
} ui_readings;

typedef enum {
    CHAN_SAME,
    CHAN_OTHER,                   /* the receiver is on r->name: take it over with chan_own() */
    CHAN_BACK,                    /* a scan found nothing: tune back to c->name */
    CHAN_SCAN_FAILED,             /* our scan never finished, or no picture came after it */
} chan_event;

typedef struct {
    char name[4];                 /* the channel shown */
    unsigned mhz;
    uint64_t own_until;           /* until then the status file may still name the old channel */
    char other[4];                /* a different channel in the status file, and its reads in a row */
    int other_reads;
    unsigned seq;
    uint64_t scan_since;          /* our own scan; 0: none */
    unsigned scans;               /* scan reports dealt with */
} chan_state;
#define CHAN_OWN_US 10000000ULL
#define CHAN_SCAN_US 60000000ULL

static void chan_own(chan_state *c, const char *name, unsigned mhz, uint64_t now)
{
    char keep[4];                 /* name may be c->name */
    snprintf(keep, sizeof keep, "%.3s", name);
    *c = (chan_state){ .mhz = mhz, .own_until = now + CHAN_OWN_US, .seq = c->seq,
                        .scans = c->scans };
    memcpy(c->name, keep, sizeof keep);
}

static void chan_scan(chan_state *c, const ui_readings *r, uint64_t now)
{
    c->scan_since = now;
    c->scans = r->scans;
}

/* live: the receiver is sending pictures of one channel, not scanning. */
static chan_event chan_poll(chan_state *c, const ui_readings *r, int live, uint64_t now)
{
    if (c->scan_since && (!live || r->scans == c->scans)) {
        if (now - c->scan_since < CHAN_SCAN_US) return CHAN_SAME;
        c->scan_since = 0;
        return CHAN_SCAN_FAILED;
    }
    if (live && r->scans != c->scans) { /* also a report that came late */
        c->scans = r->scans;
        if (!r->scan_hit) {
            chan_own(c, c->name, c->mhz, now);
            return CHAN_BACK;
        }
        c->scan_since = c->own_until = 0;
        c->other_reads = 0;
    }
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
