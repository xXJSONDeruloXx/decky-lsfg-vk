// SPDX-License-Identifier: GPL-3.0-or-later
// AArch64 worker tests. Use -ffunction-sections -Wl,--gc-sections -lpthread.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#undef NDEBUG
#include <assert.h>
#include <sys/ioctl.h>
#include <linux/dma-buf.h>
#include <stdarg.h>
#include <errno.h>
static unsigned cpu_access[5], sync_calls;
static int fail_sync=-1;
static int mock_ioctl(int fd,unsigned long op,...) {
    assert(op==DMA_BUF_IOCTL_SYNC && fd>=0 && fd<5);
    va_list args;
    va_start(args,op);
    unsigned flags=va_arg(args,struct dma_buf_sync *)->flags;
    va_end(args);
    if (fail_sync==fd) { errno=EIO; return -1; }
    unsigned access=fd<2 ? DMA_BUF_SYNC_WRITE : DMA_BUF_SYNC_READ;
    assert((flags&DMA_BUF_SYNC_RW)==access);
    if (flags&DMA_BUF_SYNC_END) {
        assert(cpu_access[fd]==access);
        cpu_access[fd]=0;
    } else {
        assert(!cpu_access[fd]);
        cpu_access[fd]=access;
    }
    ++sync_calls;
    return 0;
}
#define ioctl mock_ioctl
#include "../native/hexagon/engine.c"
#undef ioctl

enum { W=34, H=2, BYTES=W*H*4 };
static unsigned char input[10][BYTES],output[2][3][BYTES],dma[5][512];
static atomic_int gate,posted;
static int requested[10], map_error;

int lsfg_npu_pipe_t2_post(lsfg_npu_pipe *p,uint64_t token,uint64_t count,
        const lsfg_npu_t2_buf *prev,const lsfg_npu_t2_buf *cur,uint32_t w,uint32_t h,
        int wait_ms,int deadline_ms,int ng) {
    assert(token==count && job.id<10);
    requested[job.id]=ng;
    for (int i=0;i<BYTES;i++) {
        int src=(i/4)*4+(int[]){2,1,0,3}[i%4];
        int dst=(i/(4*W))*256+i%(4*W);
        assert(((unsigned char*)cur->handle)[dst]==input[job.id][src]);
    }
    atomic_store(&posted,job.id);
    return 1;
}
int lsfg_npu_pipe_t2_join(lsfg_npu_pipe *p,lsfg_npu_t2_answer *a) {
    while (atomic_load(&gate)<job.id) usleep(100);
    if (map_error) {
        a->map_failed=map_error==FG_MAP_REFUSED;
        a->map_timed_out=map_error==FG_MAP_TIMEOUT;
        return 0;
    }
    a->ngen=requested[job.id];
    for (int i=0;i<a->ngen;i++) {
        memset(dma[2+i],10*job.id+i,512);
        a->gen[i]=frames[2+i];
        if (i+1<a->ngen) {
            decky_t2_copy(&a->gen[i],i);
            memset(dma[2+i],0,512); // catch accidental recopy
        }
    }
    return 1;
}
static int post(int id,int want) {
    uint64_t duration;
    return fg_exchange(input[id],output[id&1],1,want,id,&duration);
}
static void finish(int id) {
    atomic_store(&gate,id);
    pthread_mutex_lock(&job.lock);
    while (job.busy) pthread_cond_wait(&job.wake,&job.lock);
    pthread_mutex_unlock(&job.lock);
}
int main(void) {
    alarm(10);
    image_w=W; image_h=H;
    for (int i=0;i<5;i++) frames[i]=(lsfg_npu_t2_buf){i,256,512,i,dma[i]};
    for (int i=0;i<10;i++) for (int k=0;k<BYTES;k++) input[i][k]=i+k;
    assert(fg_async_start(W,H));
    assert(post(1,1)==0 && post(2,1)==-3);
    finish(2);
    assert(post(3,1)==1 && output[0][0][0]==20 && !output[1][0][0]);
    assert(post(4,1)==-3);
    atomic_store(&gate,3);
    while (atomic_load(&posted)!=4) usleep(100);
    assert(post(5,1)==-3);
    finish(5);
    assert(atomic_load(&posted)==4 && post(6,3)==0);
    finish(6);
    assert(!requested[6] && post(7,3)==0);
    finish(7);
    assert(post(8,1)==3);
    for (int i=0;i<3;i++) for (int k=0;k<BYTES;k++) assert(output[1][i][k]==70+i);
    finish(8);
    fg_async_stop();
    assert(fg_async_start(W,H));
    atomic_store(&gate,0);
    assert(post(1,1)==0 && post(2,1)==-3 && post(3,1)==-2);
    finish(3);
    assert(atomic_load(&posted)==1);
    fg_async_stop();
    assert(sync_calls>0 && !(sync_calls&1));
    for (int i=0;i<5;i++) assert(!cpu_access[i]);
    assert(fg_async_start(W,H));
    fail_sync=2;
    assert(post(1,1)==0);
    finish(1);
    assert(post(2,1)==-1);
    fg_async_stop();
    fail_sync=-1;
    for (int code=FG_MAP_TIMEOUT;code<=FG_MAP_REFUSED;code++) {
        map_error=code;
        assert(fg_async_start(W,H));
        assert(post(1,1)==0);
        finish(1);
        assert(post(2,1)==code);
        fg_async_stop();
    }
    puts("PASS: map errors, catch-up, consecutive misses, gap, 4x copy order, padded BGRA, restart");
}
