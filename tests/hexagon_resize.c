// SPDX-License-Identifier: GPL-3.0-or-later
// Run on AArch64 without a DSP. Link with -ffunction-sections -Wl,--gc-sections.
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "../native/hexagon/hybrid/live.h"

static int process(Live *l,unsigned w,unsigned h,const uint8_t **m) { return 0; }

int main(void) {
    const unsigned sizes[][4]={{1920,1080,1440,810},{1920,1080,960,540},
        {1920,1080,1919,1079},{1280,720,653,367},{642,362,454,256},
        {1920,1080,768,432},{1920,1080,480,270},{1280,720,1280,720}};
    uint8_t *src=malloc(1920*1080*4),*ref=calloc(2048*1080,4),*fast=calloc(2048*1080,4);
    unsigned seed=12;
    for (int i=0;i<1920*1080*4;i++) src[i]=(seed=1664525*seed+1013904223)>>24;
    for (int four=0;four<=1;four++)
    for (int bgra=0;bgra<=1;bgra++) for (unsigned i=0;i<sizeof sizes/sizeof *sizes;i++) {
        const unsigned *s=sizes[i];
        Live l={.is4=four,.shared=src,.bgra=bgra,.fw=s[2],.fh=s[3]};
        clock_t a=clock();
        resize_frame(&l,ref,s[0],s[1],0);
        clock_t b=clock();
        resize_frame(&l,fast,s[0],s[1],1);
        clock_t c=clock();
        unsigned pitch=four?lsfg_npu_l4_pitch(l.fw,4):l.fw;
        for (unsigned y=0;y<l.fh;y++)
            if (memcmp(ref+y*pitch,fast+y*pitch,l.fw*(four?4:1))) return 1;
        if (i==(four?5:0)) printf("width=%u bgra=%d reference %.2f ms optimized %.2f ms\n",l.fw,bgra,
            (b-a)*1000./CLOCKS_PER_SEC,(c-b)*1000./CLOCKS_PER_SEC);
    }
    puts("PASS: 32 exact resize comparisons");
}
