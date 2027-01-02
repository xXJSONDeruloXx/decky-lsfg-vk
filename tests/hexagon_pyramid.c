// SPDX-License-Identifier: GPL-3.0-or-later
// ARM64 + Adreno test. Use the user's DLLs and the real Vulkan helper.
// Stop at the DSP boundary and compare both history slots against NEON.
#undef NDEBUG
#include <assert.h>
#include "lsfg_npu_params_int.h"
enum Mode { NORMAL, MISSING, UNKNOWN, FORCE_CPU };
static enum Mode mode;
static unsigned requested;
static int resource(const uint8_t *d,size_t size,uint32_t id,const uint8_t **out,size_t *len,lnp_err *err) {
    assert(id!=401);
    if (id!=304 && id!=101) return lnp_pe_resource(d,size,id,out,len,err);
    assert(!requested);
    requested=id;
    if (mode==MISSING) return 1;
    int rc=lnp_pe_resource(d,size,id,out,len,err);
    if (!rc && mode==UNKNOWN) {
        // Keep the size and SPIR-V magic intact. Change only the in-memory copy.
        assert(*len>4);
        ((uint8_t *)*out)[4]^=1;
    }
    return rc;
}
#define lnp_pe_resource resource
#include "../native/hexagon/hybrid/generate.c"

enum { W=1920,H=1080 };
static lsfg_npu_msg layout;
static uint8_t actual[12<<20],reference[12<<20],source[W*H*4];
static Live input;
static int checking,gpu,frames;
void fg_log(const char *msg) {
    if (strstr(msg,"GPU pyramid:")) gpu=1;
}
const lsfg_npu_msg *lsfg_npu_layout(const lsfg_npu *n) { return &layout; }
uint8_t *lsfg_npu_mem(const lsfg_npu *n) { return checking?reference:actual; }
int lsfg_npu_recv(lsfg_npu *n,int timeout,lsfg_npu_msg *msg) {
    *msg=(lsfg_npu_msg){0};
    return 1;
}
int lsfg_npu_send_ts(lsfg_npu *n,uint32_t plan,uint32_t frame,uint32_t ts,uint32_t wait,uint32_t idle) {
    assert(frame==frames && !ts);
    checking=1;
    pyramid(&input,W,H);
    checking=0;
    int l4=input.is4;
    int levels=l4?lsfg_npu_l4_levels(input.fw,input.fh):LSFG_NPU_LEVELS;
    for (int i=0;i<levels;i++) {
        const lsfg_npu_region *r=mip_regions(&input)+i;
        unsigned pitch=l4?lsfg_npu_l4_pitch(r->w,4):r->w;
        uint64_t sum=0;
        for (unsigned y=0;y<r->h;y++) for (unsigned x=0;x<r->w*r->ch;x++) {
            if (l4 && x%4==3) continue;
            unsigned k=r->off+y*pitch+x;
            int diff=abs(actual[k]-reference[k]);
            if (!gpu) assert(!diff);
            if (!i) assert(diff<=3);
            sum+=diff;
        }
        assert(sum<=(uint64_t)r->w*r->h*(l4?3:1)*2);
    }
    ++frames;
    return 1;
}

static void run(int l4,unsigned fw,unsigned fh,enum Mode scenario) {
    int fd[2];
    assert(!socketpair(AF_UNIX,SOCK_SEQPACKET,0,fd));
    input=(Live){.sock=fd[0],.dma=-1,.fw=fw,.fh=fh,.shared=source,.is4=l4};
    int levels=l4?lsfg_npu_l4_levels(fw,fh):LSFG_NPU_LEVELS;
    unsigned off=0;
    for (int i=0;i<levels;i++) {
        unsigned w=l4?lsfg_npu_l4_size(fw,i):fw>>i;
        unsigned h=l4?lsfg_npu_l4_size(fh,i):fh>>i;
        lsfg_npu_region *r=l4?layout.l4_mip+i:layout.mip+i;
        *r=(lsfg_npu_region){.off=off,.w=w,.h=h,.ch=l4?4:1,.bytes=1};
        off+=h*(l4?lsfg_npu_l4_pitch(w,4):w);
    }
    assert(off<=sizeof actual);
    // Reuse both history slots repeatedly to catch stale results.
    int count=scenario==NORMAL && l4?90:4;
    for (int i=0;i<count;i++) {
        int request[]={0,(i^(i>>1))&1,0,1};
        assert(send(fd[1],request,sizeof request,0)==sizeof request);
    }
    assert(!shutdown(fd[1],SHUT_WR));
    frames=gpu=0;
    mode=scenario;
    requested=0;
    if (mode==FORCE_CPU) assert(!setenv("DECKY_FG_CPU_PYRAMID","1",1));
    else assert(!unsetenv("DECKY_FG_CPU_PYRAMID"));
    assert(process(&input,W,H,NULL));
    int attempt=mode!=FORCE_CPU && (l4 || fw<W);
    assert(requested==(attempt?(l4?101:304):0));
    assert(frames==count && gpu==(attempt && mode==NORMAL));
    close(fd[0]);
    close(fd[1]);
    static const char *cases[]={"normal","missing","unknown","forced"};
    printf("PASS %s %ux%u %s %s (%d frames)\n",l4?"4":"3.1",fw,fh,gpu?"GPU":"CPU",cases[mode],frames);
}
int main(void) {
    for (unsigned y=0;y<H;y++) for (unsigned x=0;x<W;x++) {
        uint8_t *v=source+(y*W+x)*4;
        v[0]=x+y;
        v[1]=x*7+y*3;
        v[2]=(x/19+y/23)%2?250:5;
        v[3]=255;
    }
    run(0,W,H,NORMAL);
    run(0,1440,810,NORMAL);
    run(1,768,432,NORMAL);
    for (enum Mode m=NORMAL;m<=FORCE_CPU;m++) {
        run(0,1536,864,m);
        run(1,1280,720,m);
    }
}
