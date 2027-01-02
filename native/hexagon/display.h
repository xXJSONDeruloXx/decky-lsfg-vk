// SPDX-License-Identifier: MIT
#pragma once
#include "present_ext.h"
#include <stdlib.h>
#include <time.h>
#ifdef __linux__
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include <vulkan/vulkan.h>

typedef struct {
    uint64_t poll_at, next, step, waited;
    unsigned hz, fps, id;
    int driver, fifo, skip, used;
    RelativeTiming relative;
    uint64_t test_start;
    unsigned frames, baseline, phase, submitted;
    int scheduled;
} DisplayClock;

typedef struct {
    VkPresentTimingInfoEXT ext;
    VkPresentTimingsInfoEXT times;
    VkPresentTimeGOOGLE time;
    VkPresentTimesInfoGOOGLE info;
} DisplaySlot;

// Gamescope can switch modes after the wrapper has sampled xrandr.
// Read only complete events, without opening a display or spawning tools.
static unsigned steam_refresh(void) {
#ifdef __linux__
    const char *path=getenv("DECKY_FG_MODE_LOG");
    if (!path || !*path) return 0;
    int fd=open(path,O_RDONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW);
    if (fd<0) return 0;
    struct stat st;
    char buf[8193];
    ssize_t n=0;
    if (!fstat(fd,&st) && S_ISREG(st.st_mode) && st.st_size>0)
        n=pread(fd,buf,8192,st.st_size>8192 ? st.st_size-8192 : 0);
    close(fd);
    if (n<=0) return 0;
    buf[n]=0;
    unsigned latest=0;
    for (char *line=buf,*end; (end=strchr(line,'\n')); line=end+1) {
        *end=0;
        char *mode=strstr(line,"OnOutputMode: ");
        char *at=mode ? strstr(mode," @ ") : NULL;
        if (!at) continue;
        char *tail;
        long mhz=strtol(at+3,&tail,10);
        if (mhz>=24000 && mhz<=1000000 && !strncmp(tail," - 1",4) &&
            (!tail[4] || tail[4]=='\r')) latest=(unsigned)(mhz+500)/1000;
    }
    return latest;
#else
    return 0;
#endif
}

static unsigned display_hint(void) {
    unsigned live=steam_refresh();
    if (live) return live;
    const char *value = getenv("DECKY_FG_REFRESH_HZ");
    if (!value) return 0;
    char *end;
    long hz = strtol(value, &end, 10);
    return !*end && hz >= 24 && hz <= 1000 ? (unsigned)hz : 0;
}

// Some nested compositors add a refresh to each timed FIFO present.
// Measure untimed throughput first. A failed trial stays off for this
// swapchain, including across pauses. Never feed back application timings.
static inline void display_trial(DisplayClock *d, uint64_t now) {
    if (!d->relative.enabled || !d->fifo || d->phase==3) return;
    if (!d->test_start || d->skip || !d->submitted || now-d->test_start>2000000000ULL) {
        d->test_start=now;
        d->frames=d->submitted=0;
        return;
    }
    d->frames+=d->submitted;
    d->submitted=0;
    uint64_t elapsed=now-d->test_start;
    if (elapsed<(d->phase==1 ? 600000000ULL : 1000000000ULL)) return;
    unsigned rate=(unsigned)((d->frames*1000000000ULL+elapsed/2)/elapsed);
    if (!d->phase) {
        if (rate*10>=d->fps*8 && d->scheduled) {
            d->baseline=rate>d->fps ? d->fps : rate;
            d->phase=1;
        }
    } else if (rate*100<d->baseline*85) {
        d->phase=3;
        d->next=0;
    } else d->phase=2;
    d->scheduled=0;
    d->frames=0;
    d->test_start=now;
}

static unsigned display_begin(DisplayClock *d, unsigned requested, uint64_t now,
        PFN_vkGetRefreshCycleDurationGOOGLE query, VkDevice dev, VkSwapchainKHR swap,
        int fifo, const void *chain) {
    if (now >= d->poll_at) {
        d->poll_at = now + 1000000000ULL;
        VkRefreshCycleDurationGOOGLE cycle = {0};
        d->driver = query && query(dev, swap, &cycle) == VK_SUCCESS &&
            cycle.refreshDuration >= 1000000 && cycle.refreshDuration <= 42000000;
        d->hz = d->driver ? (unsigned)((1000000000ULL + cycle.refreshDuration/2) /
                                       cycle.refreshDuration) : display_hint();
    }
    unsigned fps = d->hz && d->hz < requested ? d->hz : requested;
    if (fps != d->fps || now > d->next + 200000000ULL) d->next = 0;
    if (fps!=d->fps && d->phase!=3) {
        d->test_start=0;
        d->phase=d->scheduled=0;
    }
    d->fps = fps;
    d->step = fps ? 1000000000ULL / fps : 0;
    d->fifo = fifo;
    d->skip = d->used = 0;
    // Leave application-owned timing alone, including EXT time domains.
    for (const VkBaseInStructure *p = (const VkBaseInStructure *)chain; p; p = p->pNext)
        if (p->sType == VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE ||
            (unsigned)p->sType == 1000208003u) d->skip = 1;
    display_trial(d,now);
    return fps;
}

// Reserve a slot for the mandatory original before starting another batch.
// Only queued driver timestamps represent outstanding work.
static unsigned display_capacity(const DisplayClock *d, unsigned cap, uint64_t now) {
    if (!d->driver || d->skip || !d->step || d->next <= now + d->step) return cap;
    uint64_t queued = (d->next - now) / d->step;
    return queued >= cap ? 1 : cap - (unsigned)queued;
}

static void display_schedule(DisplayClock *d, DisplaySlot *slot, VkPresentInfoKHR *frame,
                             uint64_t now, int has_extra) {
    if (!d->step || d->skip || frame->swapchainCount != 1) return;
    ++d->submitted;
    if (!has_extra && !d->next) return;
    uint64_t due = d->next;
    if (due < now || due > now + 6*d->step) due = now;
    d->next = due + d->step;
    if (has_extra) d->scheduled=1;
    if (d->relative.enabled && d->fifo && (d->phase==1 || d->phase==2)) {
        slot->ext.sType = VK_STRUCTURE_TYPE_PRESENT_TIMING_INFO_EXT;
        slot->ext.flags = 3; // Relative to last visible image, nearest refresh.
        slot->ext.targetTime = d->step;
        slot->ext.timeDomainId = d->relative.id;
        // QUEUE_OPERATIONS_END is mandatory for timing-capable surfaces.
        // Do not request feedback slots owned by the game.
        slot->ext.targetTimeDomainPresentStage = 1;
        slot->times.sType = VK_STRUCTURE_TYPE_PRESENT_TIMINGS_INFO_EXT;
        slot->times.pNext = frame->pNext;
        slot->times.swapchainCount = 1;
        slot->times.pTimingInfos = &slot->ext;
        frame->pNext = &slot->times;
        d->used = 2;
        return;
    }
    if (d->driver) {
        d->used = 1;
        slot->time.presentID = ++d->id;
        slot->time.desiredPresentTime = due;
        slot->info.sType = VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE;
        slot->info.pNext = frame->pNext;
        slot->info.swapchainCount = 1;
        slot->info.pTimes = &slot->time;
        frame->pNext = &slot->info;
        return;
    }
    // FIFO already spaces consecutive refreshes. On faster panels correct
    // small phase errors without sleeping through an entire game frame.
    if (!has_extra || (d->fifo && (!d->hz || d->fps == d->hz))) return;
#ifdef __linux__
    const uint64_t budget = 2000000ULL;
    if (due > now && d->waited < budget) {
        uint64_t end = due < now + budget - d->waited ? due : now + budget - d->waited;
        struct timespec until = {(time_t)(end/1000000000ULL), (long)(end%1000000000ULL)};
        if (!clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, NULL))
            d->waited += end - now;
    }
#endif
}
