// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdint.h>
#include <math.h>

enum { FG_MAP_REFUSED=-4, FG_MAP_TIMEOUT=-5 };
typedef struct {
    unsigned refused, timeouts;
    uint64_t until;
} TierMaps;

// Keep map history across Linux reconnects; every tier transition opens
// a fresh host connection, even when the swapchain stays the same.
static inline unsigned tier_map_failure(TierMaps *m, int result, uint64_t now) {
    unsigned seconds=0;
    if (result==FG_MAP_REFUSED) {
        if (m->refused<4) ++m->refused;
        if (m->refused==4) { m->until=UINT64_MAX; return 0; }
        seconds=30*m->refused;
    } else if (result==FG_MAP_TIMEOUT) {
        if (m->timeouts<5) ++m->timeouts;
        seconds=30*(m->timeouts-1);
    }
    uint64_t until=now+seconds*1000000000ULL;
    if (until>m->until) m->until=until;
    return seconds;
}

// Decisions apply to a whole session. No alternating backends between
// adjacent frames: their motion histories live on different workers.
typedef struct {
    uint64_t retry_after, stable, elapsed, last, blocked_until;
    unsigned frames, batches, extras, late, strikes;
    uint64_t restored_at;
    unsigned short_returns, threads, hz, failed_load, load;
    int pressure;
    uint64_t estimate, period;
} TierBudget;

// Back off only recovery attempts. An overloaded DSP can yield at once.
static inline unsigned tier_cooldown(unsigned strikes) {
    return strikes>=4 ? 30 : strikes ? 5u<<(strikes-1) : 0;
}

// Stop probing an unstable DSP for the current profile. A real failure
// is sufficient. Two short-lived recoveries also indicate a bad fit.
static inline void tier_fallback(TierBudget *b, uint64_t now, int failed) {
    if (failed) b->short_returns=2;
    else if (b->restored_at) {
        if (now-b->restored_at<15000000000ULL) ++b->short_returns;
        else b->short_returns=0;
    }
    b->restored_at=0;
}

enum { KEEP_TIER, USE_HYBRID, USE_DSP };

// DroidDeck NpuHost::t2Supported, ce80e2c. Linux presents without DSP
// rotation or BacterIA. Use the actual mix of requested timestamps.
static uint64_t tier2_cost(unsigned pixels, unsigned flow, unsigned batches, unsigned extras,
                           unsigned threads) {
    if (!batches || extras<batches) return 0;
    double px=pixels/2073600.0, motion=flow/2073600.0;
    double scale=threads ? 4.0/threads : 1.0;
    double first=fmax(9.08,(14.5*px+8.5*pow(motion,0.8))*scale+0.36);
    double further=fmax(7.58,19.2*px*scale+0.18);
    return (uint64_t)((first+further*(extras-batches)/batches)*1000000.0+0.5);
}

// An answer is due on the NEXT input. One long frame doesn't give the
// worker extra time on that input. Use the median of three intervals to
// reject an isolated stall, but follow a sustained slowdown in two frames.
typedef struct { uint64_t prev, older; } TierIntervals;
static inline unsigned tier_limit_burst(TierIntervals *history, uint64_t interval,
        unsigned fps, unsigned want, unsigned pixels, unsigned flow, unsigned threads) {
    uint64_t a=history->prev, b=history->older;
    *history=(TierIntervals){interval,a};
    // Preserve 2x/3x alternation near half the target frame rate.
    if (!b || want!=3) return want;
    uint64_t lo=a<b?a:b, hi=a>b?a:b;
    uint64_t typical=interval<lo?lo:interval>hi?hi:interval;
    if (typical*fps<=3000000000ULL &&
        tier2_cost(pixels,flow,1,want,threads)>typical+3000000ULL)
        return 2;
    return want;
}

static int tier_sample(TierBudget *b, int hybrid, unsigned pixels, unsigned flow,
                       uint64_t now, uint64_t interval, unsigned requested, int late) {
    if (!interval || interval>200000000ULL || (b->last && now-b->last>200000000ULL)) {
        b->frames=b->batches=b->extras=b->late=0;
        b->elapsed=b->stable=0;
    }
    b->last=now;
    if (!interval || interval>200000000ULL) return KEEP_TIER;
    b->elapsed+=interval;
    ++b->frames;
    if (requested) {
        ++b->batches;
        b->extras+=requested;
        b->late+=!!late;
    }
    if (b->elapsed<600000000ULL || b->frames<6) return KEEP_TIER;
    uint64_t period=b->elapsed/b->frames;
    if (b->hz && b->batches) {
        uint64_t deadline=1000000000ULL*(b->extras+b->batches)/((uint64_t)b->hz*b->batches);
        if (period>deadline) period=deadline;
    }
    uint64_t cost=tier2_cost(pixels,flow,b->batches,b->extras,b->threads);
    b->estimate=cost;
    b->period=period;
    b->load=period ? (unsigned)(cost*1000/period) : 0;
    int enough=b->batches>=4 && b->batches*3>=b->frames;
    int pressure=b->late>=3 && b->late*5>=b->batches;
    b->pressure=pressure;
    b->elapsed=0;
    b->frames=b->batches=b->extras=b->late=0;
    if (!hybrid) {
        if (now>=b->blocked_until && (pressure || (enough && cost*5>period*4)))
            return USE_HYBRID;
        // A sustained healthy DSP run ends the previous backoff sequence.
        if (!enough || pressure || cost*5>period*4) b->stable=0;
        else if (!b->stable) b->stable=now;
        else if (now-b->stable>=30000000000ULL) b->strikes=0;
    } else {
        // Cooldown expiry alone cannot justify retrying a failed load.
        int unchanged=b->failed_load && b->load*10>b->failed_load*9;
        if (b->short_returns>=2 || unchanged || !enough || pressure || cost*4>=period*3) b->stable=0;
        else if (!b->stable) b->stable=now;
        else if (now>=b->retry_after && now-b->stable>=10000000000ULL) return USE_DSP;
    }
    return KEEP_TIER;
}
