// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stdlib.h>

// One sample per successful game present, never per generated image.
// Preserve short stalls including backend changes. Exclude suspend gaps.
typedef struct {
    uint64_t last, log_at;
    uint32_t us[240];
    unsigned count, cursor;
} FrameTimes;

typedef struct { unsigned mean_us, worst_us, low_x10; } FrameSummary;

static inline void frame_record(FrameTimes *f, uint64_t now) {
    uint64_t delta=now-f->last;
    if (!f->last || delta>1000000000ULL) f->count=f->cursor=0;
    else if (delta>=1000) {
        f->us[f->cursor]=(uint32_t)((delta+500)/1000);
        f->cursor=(f->cursor+1)%240;
        if (f->count<240) ++f->count;
    }
    f->last=now;
}

static inline FrameSummary frame_summary(const FrameTimes *f) {
    // At most three samples belong to the slowest 1%. Avoid sorting
    // or allocating in the presentation path.
    unsigned top[3]={0},sum=0;
    FrameSummary out={0,0,0};
    for (unsigned i=0;i<f->count;i++) {
        unsigned v=f->us[i];
        sum+=v;
        for (unsigned j=0;j<3;j++) if (v>top[j]) {
            unsigned tmp=top[j]; top[j]=v; v=tmp;
        }
    }
    if (f->count) out.mean_us=sum/f->count;
    out.worst_us=top[0];
    if (f->count>=100) {
        unsigned n=(f->count+99)/100, slow=0;
        for (unsigned j=0;j<n;j++) slow+=top[j];
        if (slow) out.low_x10=(10000000u*n+slow/2)/slow;
    }
    return out;
}
