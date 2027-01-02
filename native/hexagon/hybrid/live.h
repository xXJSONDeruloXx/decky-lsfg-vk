// SPDX-License-Identifier: GPL-3.0-or-later
#include "lsfg_npu_local.h"
#include <arm_neon.h>
#include <unistd.h>
#include <sys/socket.h>

void fg_log(const char *);
typedef struct {
    lsfg_npu *npu;
    int sock,dma;
    uint8_t *shared;
    int bgra;
    unsigned fw,fh,is4;
} Live;

static void rgba(uint8_t *dst,const uint8_t *src,size_t bytes,int bgra) {
    if (!bgra) { memcpy(dst,src,bytes); return; }
    const uint8x16_t swap={2,1,0,3,6,5,4,7,10,9,8,11,14,13,12,15};
    size_t i=0;
    for (;i+64<=bytes;i+=64) {
        uint8x16x4_t v=vld1q_u8_x4(src+i);
        for (int k=0;k<4;k++) v.val[k]=vqtbl1q_u8(v.val[k],swap);
        vst1q_u8_x4(dst+i,v);
    }
    for (;i<bytes;i+=4) {
        dst[i]=src[i+2]; dst[i+1]=src[i+1];
        dst[i+2]=src[i]; dst[i+3]=src[i+3];
    }
}

// A 2x2 box filter, clamping the last row and column at odd levels.
static void shrink(uint8_t *out,const uint8_t *in,unsigned w,unsigned h,unsigned stride) {
    unsigned pitch=lsfg_npu_l4_pitch((w+1)/2,4);
    for (unsigned y=0;y<h;y+=2,out+=pitch) {
        const uint8_t *a=in+y*stride,*b=y+1<h?a+stride:a;
        unsigned x=0;
        for (;x+16<=w;x+=16) {
            uint8x16x4_t top=vld4q_u8(a+4*x),bot=vld4q_u8(b+4*x);
            uint8x8x4_t v;
            for (int c=0;c<4;c++)
                v.val[c]=vrshrn_n_u16(vpadalq_u8(vpaddlq_u8(top.val[c]),bot.val[c]),2);
            vst4_u8(out+2*x,v);
        }
        for (;x<w;x+=2) for (int c=0;c<4;c++) {
            unsigned i=x*4+c,j=x+1<w?i+4:i;
            out[2*x+c]=(a[i]+a[j]+b[i]+b[j]+2)>>2;
        }
    }
}


// Sample at pixel centers with 8-bit bilinear weights.
static void resize_frame(Live *live, uint8_t *out, unsigned w, unsigned h, int vectorize) {
    unsigned fw=live->fw,fh=live->fh;
    unsigned pitch=live->is4 ? lsfg_npu_l4_pitch(fw,4) : fw;
    if (!live->bgra && live->is4 && w==2*fw && h==2*fh) {
        shrink(out,live->shared,w,h,w*4);
        return;
    }
    if (!live->is4 && w==fw && h==fh) {
        unsigned r=live->bgra?2:0,b=2-r,i=0;
        for (;i+8<=w*h;i+=8) {
            uint8x8x4_t v=vld4_u8(live->shared+4*i);
            uint16x8_t y=vmull_u8(v.val[r],vdup_n_u8(77));
            y=vmlal_u8(y,v.val[1],vdup_n_u8(150));
            y=vmlal_u8(y,v.val[b],vdup_n_u8(29));
            vst1_u8(out+i,vrshrn_n_u16(y,8));
        }
        for (;i<w*h;i++) {
            uint8_t *p=live->shared+4*i;
            out[i]=(77*p[r]+150*p[1]+29*p[b]+128)>>8;
        }
        return;
    }
    // Precompute the sampling grid. Below 50% use a second table for
    // columns 16..31. Drop any block wider than 32 to the scalar tail.
    // Interpolate in full precision, keeping the scalar path's single rounding.
    struct block { unsigned start; uint8x8_t ix,fx; } blocks[240];
    unsigned columns[1920];
    for (unsigned x=0;x<fw;x++) columns[x]=(2*x+1)*w*128/fw-128;
    unsigned groups=vectorize && fw<w?fw/8:0;
    unsigned span=2*fw>=w?16:32;
    for (unsigned k=0;k<groups;k++) {
        unsigned start=columns[8*k]>>8;
        if (start>w-span) start=w-span;
        if ((columns[8*k+7]>>8)+1>=start+span) { groups=k; break; }
        uint8_t ix[8],fx[8];
        for (unsigned j=0;j<8;j++) {
            unsigned sx=columns[8*k+j];
            ix[j]=(sx>>8)-start;
            fx[j]=sx&255;
        }
        blocks[k]=(struct block){4*start,vld1_u8(ix),vld1_u8(fx)};
    }
    for (unsigned y=0;y<fh;y++,out+=pitch) {
        unsigned sy=(2*y+1)*h*128/fh-128, fy=sy&255;
        const uint8_t *a=live->shared+(sy>>8)*w*4, *b=(sy>>8)+1<h?a+w*4:a;
        for (unsigned k=0;k<groups;k++) {
            struct block z=blocks[k];
            uint8x16x4_t top=vld4q_u8(a+z.start), bot=vld4q_u8(b+z.start);
            uint8x16x4_t top2,bot2;
            if (span==32) {
                top2=vld4q_u8(a+z.start+64);
                bot2=vld4q_u8(b+z.start+64);
            }
            uint8x16_t ix=vcombine_u8(z.ix,vadd_u8(z.ix,vdup_n_u8(1)));
            uint8x8_t rgb[4];
            for (int c=0;c<(live->is4?4:3);c++) {
                uint8x16_t t,bottom;
                if (span==32) {
                    t=vqtbl2q_u8((uint8x16x2_t){{top.val[c],top2.val[c]}},ix);
                    bottom=vqtbl2q_u8((uint8x16x2_t){{bot.val[c],bot2.val[c]}},ix);
                } else {
                    t=vqtbl1q_u8(top.val[c],ix);
                    bottom=vqtbl1q_u8(bot.val[c],ix);
                }
                uint8x8_t l=vget_low_u8(t),r=vget_high_u8(t);
                uint16x8_t u=vmlal_u8(vmlsl_u8(vshll_n_u8(l,8),l,z.fx),r,z.fx);
                l=vget_low_u8(bottom); r=vget_high_u8(bottom);
                uint16x8_t v=vmlal_u8(vmlsl_u8(vshll_n_u8(l,8),l,z.fx),r,z.fx);
                uint32x4_t lo=vmull_n_u16(vget_low_u16(u),256-fy);
                uint32x4_t hi=vmull_high_n_u16(u,256-fy);
                lo=vmlal_n_u16(lo,vget_low_u16(v),fy);
                hi=vmlal_high_n_u16(hi,v,fy);
                rgb[c]=vmovn_u16(vcombine_u16(vrshrn_n_u32(lo,16),vrshrn_n_u32(hi,16)));
            }
            if (live->is4) {
                uint8x8x4_t color={{rgb[live->bgra?2:0],rgb[1],rgb[live->bgra?0:2],rgb[3]}};
                vst4_u8(out+32*k,color);
                continue;
            }
            uint16x8_t luma=vmull_u8(rgb[live->bgra?2:0],vdup_n_u8(77));
            luma=vmlal_u8(luma,rgb[1],vdup_n_u8(150));
            luma=vmlal_u8(luma,rgb[live->bgra?0:2],vdup_n_u8(29));
            vst1_u8(out+8*k,vrshrn_n_u16(luma,8));
        }
        for (unsigned x=8*groups;x<fw;x++) {
            unsigned sx=columns[x],fx=sx&255,i=(sx>>8)*4,j=i+4<w*4?i+4:i;
            uint8_t p[4];
            for (int c=0;c<4;c++) {
                unsigned top=a[i+c]*(256-fx)+a[j+c]*fx;
                unsigned bot=b[i+c]*(256-fx)+b[j+c]*fx;
                p[c]=(top*(256-fy)+bot*fy+32768)>>16;
            }
            if (live->bgra) { uint8_t t=p[0]; p[0]=p[2]; p[2]=t; }
            if (live->is4) memcpy(out+x*4,p,4);
            else out[x]=(77*p[0]+150*p[1]+29*p[2]+128)>>8;
        }
    }
}

static void pyramid(Live *live,unsigned w,unsigned h) {
    const lsfg_npu_msg *layout=lsfg_npu_layout(live->npu);
    uint8_t *mem=lsfg_npu_mem(live->npu);
    const lsfg_npu_region *m=live->is4?layout->l4_mip:layout->mip;
    int levels=live->is4?lsfg_npu_l4_levels(live->fw,live->fh):LSFG_NPU_LEVELS;
    resize_frame(live,mem+m[0].off,w,h,1);
    for (int i=1;i<levels;i++) {
        uint8_t *out=mem+m[i].off,*src=mem+m[i-1].off;
        w=m[i-1].w; h=m[i-1].h;
        if (live->is4) shrink(out,src,w,h,lsfg_npu_l4_pitch(w,4));
        else for (unsigned y=0;y<h/2;y++) for (unsigned x=0;x<w/2;x++) {
            const uint8_t *a=src+2*(y*w+x);
            out[y*(w/2)+x]=(a[0]+a[1]+a[w]+a[w+1]+2)>>2;
        }
    }
}

static int process(Live *,unsigned,unsigned,const uint8_t **);
int hybrid_session(const lsfg_npu_local_config *cfg,int sock,unsigned w,unsigned h,
                   unsigned fw,unsigned fh,uint8_t *shared,int dma) {
    int is4=getenv("DECKY_FG_MODEL") && !strcmp(getenv("DECKY_FG_MODEL"),"4");
    Live live={.dma=dma,.sock=sock,.shared=shared,.is4=is4,.fw=fw,.fh=fh};
    live.npu=lsfg_npu_local_open((void*)cfg,fw,fh,is4?LSFG_NPU_MODEL_4:LSFG_NPU_MODEL_3);
    if (!live.npu) return 0;
    int ready=0,ok=0;
    for (int i=0;i<1200 && !ready;i++) {
        ready=lsfg_npu_ready(live.npu);
        if (!ready) usleep(5000);
    }
    if (ready==1) {
        const lsfg_npu_msg *layout=lsfg_npu_layout(live.npu);
        const uint8_t *maps[11];
        if (is4 || (layout->nmotion==3 && (layout->plan & (1u<<LSFG_NPU_PLAN_F16)))) {
            for (int k=0;k<(is4?11:3);k++)
                maps[k]=lsfg_npu_mem(live.npu)+(is4?layout->l4_out[k].off:layout->motion[k].off);
            ok=process(&live,w,h,maps);
        }
    }
    lsfg_npu_close(live.npu);
    return ok;
}
