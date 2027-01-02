// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

typedef struct {
    uint64_t source_ns, loop_ns, fraction, native_since;
    uint64_t window_ns;
    unsigned count, window_frames;
    int bypass;
} Cadence;

// One original is mandatory. Carry only the fractional part of the extra
// frames due, never a debt for missed jobs or frames above the current cap.
static unsigned plan_budget(Cadence *c, unsigned fps, unsigned cap, uint64_t interval,
                            uint64_t now, uint64_t own_wait, unsigned refresh) {
    const uint64_t second = 1000000000ULL;
    // Source time excludes our own software pacing. The loop reacts faster
    // to changes in throughput. Never feed a long pause into either filter.
    uint64_t source = interval > own_wait ? interval - own_wait : interval;
    if (source < interval / 2) source = interval / 2;
    if (!c->count) c->fraction = second / 2;
    c->source_ns = c->count ? (17*c->source_ns + 3*source)/20 : source;
    c->loop_ns = c->count ? (3*c->loop_ns + interval)/4 : interval;
    if (c->count < 12) ++c->count;
    if (refresh && fps > refresh) fps = refresh;
    if (refresh && c->count >= 12) {
        unsigned slots = (unsigned)((refresh*c->source_ns + 980000000ULL) / second);
        if (cap > slots) cap = slots;
    }
    uint64_t due = c->loop_ns * fps;
    // A jittery native stream may never have a full second of individually
    // on-time frames. Also check its mean, but wake promptly on a slowdown.
    c->window_ns+=interval;
    ++c->window_frames;
    if (c->window_ns>=second) {
        c->bypass=c->window_ns*fps<=c->window_frames*1010000000ULL;
        c->window_frames=0;
        c->window_ns=0;
    }
    if (c->bypass && due<=1040000000ULL && c->source_ns*fps<=1020000000ULL) {
        c->fraction=second/2;
        return 0;
    }
    if (cap>=2) c->bypass=0;
    // Allow 0.25% clock tolerance (e.g. 59.94 Hz and nanosecond rounding).
    if (cap < 2 || due <= second + second / 400) {
        c->fraction = second / 2;
        if (!c->native_since) c->native_since = now;
        if (now - c->native_since >= second) c->bypass = 1;
        return 0;
    }
    c->native_since = 0;
    if (due >= cap * second) {
        c->fraction = second / 2;
        c->bypass = 0;
        return cap - 1;
    }
    c->fraction += due - second;
    unsigned want = c->fraction / second;
    c->fraction %= second;
    if (want) c->bypass = 0;
    return want;
}

static inline unsigned plan_frames(Cadence *c, unsigned fps, unsigned cap, uint64_t interval, uint64_t now) {
    return plan_budget(c, fps, cap, interval, now, 0, 0);
}

// Scale only the motion estimator. A step rebuilds history, so ignore
// short bursts, idle gaps and the warm-up following every change.
typedef struct {
    uint64_t start, last, retry;
    unsigned ceiling, scale, frames, requested, missed, slow, healthy, baseline, target;
    unsigned delivered;
    uint64_t raised, recover_after;
    int track_delivery;
} FlowGovernor;

static inline unsigned flow_budget(FlowGovernor *g, unsigned ceiling, unsigned fps,
        uint64_t now, unsigned requested, unsigned missed) {
    const uint64_t second=1000000000ULL;
    if (!fps || g->ceiling!=ceiling) {
        FlowGovernor reset={0};
        *g=reset;
        g->ceiling=g->scale=ceiling;
    }
    if (!fps || ceiling<=50) return ceiling;
    // A loading stall is not a sustained change in render speed.
    // Forget the menu rate and collect clean windows after the last gap.
    int gap=g->last && now-g->last>100000000ULL;
    if (!g->last || gap || g->target!=fps) {
        if (gap && g->retry<now+5*second) g->retry=now+5*second;
        g->target=fps;
        g->baseline=g->delivered=0;
        g->start=g->last=now;
        g->frames=g->requested=g->missed=g->healthy=g->slow=0;
        return g->scale;
    }
    g->last=now;
    ++g->frames;
    g->requested+=requested;
    g->missed+=missed;
    uint64_t elapsed=now-g->start;
    if (elapsed<second) return g->scale;
    unsigned source=(unsigned)((g->frames*second+elapsed/2)/elapsed);
    // Only compare scenes which actually requested interpolation.
    if (g->requested>=8 && source>g->baseline) g->baseline=source;
    int on_target=g->track_delivery &&
        (g->frames+g->delivered)*100ULL*second>=95ULL*fps*elapsed;
    int busy=g->requested>=8 && g->missed*10>g->requested;
    int slow=busy || (!on_target && g->requested>=8 && ((source<24 && source*5<fps*2) ||
        (source*5<g->baseline*4 && source*20<fps*9)));
    g->slow=slow ? g->slow+1 : 0;
    g->healthy=!slow && !g->missed && (on_target || source*2>=fps || (source>=27 && source*10>=g->baseline*9)) ? g->healthy+1 : 0;
    unsigned floor=g->ceiling>70 ? g->ceiling-20 : 50;
    if (now>=g->retry && g->slow>=3 && g->scale>floor) {
        // If the last quality increase immediately overloaded the worker,
        // avoid repeatedly rebuilding it at the same two sizes.
        if (g->raised && now-g->raised<=20*second) g->recover_after=now+60*second;
        g->raised=0;
        g->scale=g->scale>floor+10 ? g->scale-10 : floor;
        g->retry=now+8*second;
        g->slow=g->healthy=0;
    } else if (now>=g->retry && now>=g->recover_after && g->healthy>=12 && g->scale<ceiling) {
        g->raised=now;
        g->scale=g->scale+10<ceiling ? g->scale+10 : ceiling;
        g->retry=now+8*second;
        g->slow=g->healthy=0;
        g->baseline=source;
    }
    g->frames=g->requested=g->missed=g->delivered=0;
    g->start=now;
    return g->scale;
}
