// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "lsfg_npu_local.h"
#include "lsfg_npu_pipe.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <arm_neon.h>
#include <linux/dma-heap.h>
#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <pthread.h>
#include <stdatomic.h>

static lsfg_npu_local_config config;
static int host_service;
void fg_log(const char *line) {
    fprintf(stderr, "[Decky Hexagon] %s\n", line);
#ifdef PROBE
    if (!host_service) return;
#endif
    const char *cache = getenv("DECKY_FG_CACHE");
    if (!cache) return;
    int dir = open(cache, O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (dir < 0) return;
    int fd = openat(dir, "runtime.log", O_CREAT | O_WRONLY | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0600);
    close(dir);
    if (fd >= 0) {
        dprintf(fd, "[%d] %s\n", (int)getpid(), line);
        close(fd);
    }
}

static void report(void *ctx, const char *line) {
    (void)ctx;
    fg_log(line);
}

static int configure(void) {
    lsfg_npu_local_config_init(&config);
    config.dll_path = getenv("DECKY_FG_DLL");
    config.params_dir = getenv("DECKY_FG_CACHE");
    // launch supplies Linux DSP paths, preserving existing search directories.
    config.dsp_dir = NULL;
    // Keep the engine's automatic power policy and allow sleep between calls.
    config.allow_sleep = 1;
#ifdef DECKY_HYBRID
    config.matrix_unit = 0; // Only a dedicated LSFG 4 session can request HMX.
#endif
    config.log = report;
    return config.dll_path && config.params_dir && getenv("DECKY_FG_DIR");
}

#ifdef PROBE
int launch_game(char **args, const lsfg_npu_local_config *config, int standby);
int main(int argc, char **argv) {
    lsfg_npu_local_status status = {0};
    char why[256] = {0};
    if (argc == 2 && !strcmp(argv[1], "--check-transport")) {
        if (!lsfg_npu_rpc_get(why, sizeof why)) {
            report(NULL, why);
            return 2;
        }
        report(NULL, "FastRPC transport loaded");
        return 0;
    }
#ifdef DECKY_HYBRID
    if (argc > 2 && !strcmp(argv[1], "--standby")) {
        int check_shader(int);
        if (configure() && check_shader(0)) {
            host_service = 1;
            int rc = launch_game(argv + 2, &config, 1);
            if (rc >= 0) return rc;
        }
        unsetenv("DECKY_FG_HYBRID_SOCKET");
        execvp(argv[2], argv + 2);
        return 127;
    }
#endif
    if (!configure()) return 1;
    if (argc > 2 && !strcmp(argv[1], "--launch")) {
        host_service = 1;
        int rc = launch_game(argv + 2, &config, 0);
        if (rc >= 0) return rc;
        fg_log("Host socket unavailable, retaining original GPU settings");
        unsetenv("DISABLE_LSFGVK");
        unsetenv("DECKY_FG_SOCKET");
        execvp(argv[2], argv + 2);
        return 127;
    }
    if (lsfg_npu_local_probe(&config, &status) != LSFG_NPU_LOCAL_OK) {
        report(NULL, status.reason);
        return 2;
    }
    if (status.dsp.vtcm_bytes < 2 * LSFG_NPU_ENGINE_VTCM_NEED ||
        status.dsp.vtcm_free < LSFG_NPU_ENGINE_VTCM_NEED) {
        report(NULL, "Insufficient VTCM for shared mode");
        return 4;
    }
    int valid;
#ifdef DECKY_HYBRID
    int is4 = getenv("DECKY_FG_MODEL") && !strcmp(getenv("DECKY_FG_MODEL"), "4");
    int check_shader(int);
    if (!check_shader(is4)) {
        report(NULL, "Missing or incompatible lsfg-vk.dll generator");
        return 3;
    }
    valid = is4 ? lsfg_npu_local_check_dll_l4(&config, why, sizeof why) :
                  lsfg_npu_local_check_dll(&config, why, sizeof why);
#else
    valid = lsfg_npu_local_check_dll(&config, why, sizeof why);
#endif
    if (!valid) {
        report(NULL, why);
        return 3;
    }
    int hw=(int)status.dsp.raw[14], target=(int)status.dsp.raw[15];
    int arch=hw==0x79 ? 79 : hw==0x75 ? 75 : hw==0x73 ? 73 : 0;
    fprintf(stderr,"[Decky Hexagon] DSP hardware 0x%x, loaded V%d\n",hw,target);
    printf("decky_arch %d %d\n",arch,target);
    int hvx=status.dsp.hvx128;
    printf("decky_resources %d %d\n", status.dsp.vtcm_free >= (8u<<20) ? 8 : 4,
           hvx<=0 ? 4 : hvx>6 ? 6 : hvx);
    report(NULL, "DSP and LSFG DLL probe passed");
    return 0;
}
#else
// The pipe can reconnect on its own thread after the presenter has returned.
static atomic_uint session_mib=4;
static int session_l4;
void fg_resources(unsigned mib, int l4) {
    atomic_store(&session_mib,mib);
    session_l4=l4;
}
unsigned fg_budget_mib(void) { return atomic_load(&session_mib); }
#ifdef DECKY_HYBRID
#include "hybrid/client.h"
#else
// Both Tier 1 entry paths share the same DMA-BUF or sealed memfd client.
#include "tier.h"
#define fg_open hybrid_open
#define fg_close hybrid_close
#define fg_ready hybrid_ready
#define fg_batch hybrid_batch
#define fg_output hybrid_output
#include "hybrid/client.h"
#undef fg_open
#undef fg_close
#undef fg_ready
#undef fg_batch
#undef fg_output
static int use_hybrid;
void fg_select_hybrid(int enable) { use_hybrid = enable; }

// One pipe per process. Its upstream worker lives until process exit.
// The layer keeps the borrowed staging slots valid through job completion.
static lsfg_npu_pipe *worker;
unsigned fg_hvx_threads(void) {
    int n=worker ? lsfg_npu_pipe_threads(worker) : 0;
    return n>0 ? (unsigned)n : 4;
}
lsfg_npu *host_open(void *ctx, uint32_t w, uint32_t h, uint32_t model);
static lsfg_npu_t2_buf frames[2 + LSFG_NPU_GENS];
static uint64_t seq;
static struct timespec started;
static lsfg_npu_xfer flow;
// The Tier 2 connection describes motion estimation only. All DMA buffers,
// including generated frames, use the original swapchain dimensions.
static unsigned image_w, image_h;

static int acquire(void *ctx, uint32_t w, uint32_t h, int want, lsfg_npu_t2_buf *out) {
    (void)ctx;
    if (want < 1 || want > LSFG_NPU_GENS || w != image_w || h != image_h) return 0;
    for (int i = 0; i < want; ++i) out[i] = frames[2+i];
    return want;
}

void fg_close(void) {
    if (use_hybrid) { hybrid_close(); return; }
    if (worker) lsfg_npu_pipe_close(worker);
    // The host retains its own references until the DSP unmaps the slots.
    for (int i = 0; i < 2 + LSFG_NPU_GENS; ++i) {
        if (frames[i].handle) {
            munmap(frames[i].handle, frames[i].size);
            close(frames[i].fd);
        }
        frames[i] = (lsfg_npu_t2_buf){0};
    }
    seq = 0;
}

int fg_open(unsigned w, unsigned h, unsigned fw, unsigned fh) {
    if (use_hybrid) return hybrid_open(w,h,fw,fh);
    if (frames[0].handle) fg_close();
    if (!worker) {
        if (!getenv("DECKY_FG_SOCKET")) return 0;
        lsfg_npu_host host = {.log = report};
        worker = lsfg_npu_pipe_new(&host);
        if (!worker) return 0;
        lsfg_npu_pipe_set_connect(worker, host_open, NULL);
        lsfg_npu_t2_cb cb = {.acquire_out = acquire};
        lsfg_npu_pipe_t2_set_cb(worker, &cb);
    }
    if (!lsfg_npu_pipe_start(worker)) return 0;
    char details[144];
    snprintf(details, sizeof details, "Starting Tier 2 via host, image %ux%u, flow %ux%u, %u MiB VTCM cap, auto HVX",
             w, h, fw, fh, fg_budget_mib());
    fg_log(details);
    clock_gettime(CLOCK_MONOTONIC, &started);
    image_w = w;
    image_h = h;
    flow.model = LSFG_NPU_MODEL_3;
    flow.w[0] = fw;
    flow.h[0] = fh;
    flow.ow = (fw + 3) / 4;
    flow.oh = (fh + 3) / 4;
    unsigned stride = (w * 4 + 127) & ~127u;
    unsigned size = (stride * h + 4095) & ~4095u;
    int heap = open("/dev/dma_heap/system", O_RDONLY | O_CLOEXEC);
    if (heap < 0) return 0;
    for (int i = 0; i < 2 + LSFG_NPU_GENS; ++i) {
        struct dma_heap_allocation_data alloc = {.len = size, .fd_flags = O_RDWR | O_CLOEXEC};
        if (ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &alloc)) goto fail;
        void *buf = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, alloc.fd, 0);
        if (buf == MAP_FAILED) { close(alloc.fd); goto fail; }
        frames[i] = (lsfg_npu_t2_buf){(int)alloc.fd, stride, size, i, buf};
    }
    close(heap);
    return 1;
fail:
    close(heap);
    fg_close();
    return 0;
}

int fg_ready(void) {
    if (use_hybrid) return hybrid_ready();
    if (lsfg_npu_pipe_service(worker, &flow, 1, NULL, NULL, NULL))
        return lsfg_npu_pipe_t2_ok(worker) ? 1 : -1;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec - started.tv_sec > 15 ? -1 : 0;
}

static void pixels(unsigned char *dst, unsigned ds, const unsigned char *src, unsigned ss, int bgra) {
    if (!bgra && ds == image_w * 4 && ss == ds) {
        memcpy(dst, src, (size_t)ds * image_h);
        return;
    }
    for (unsigned y = 0; y < image_h; ++y, dst += ds, src += ss) {
        if (!bgra) memcpy(dst, src, image_w * 4);
        else {
            // DMA buffers can be uncached. Read and write a full cache line at
            // a time, avoiding alternating scalar loads and stores.
            unsigned i = 0;
            for (; i + 64 <= image_w * 4; i += 64) {
                const uint8x16_t swap = {2,1,0,3,6,5,4,7,10,9,8,11,14,13,12,15};
                uint8x16x4_t block = vld1q_u8_x4(src + i);
                for (unsigned k=0;k<4;k++) block.val[k]=vqtbl1q_u8(block.val[k],swap);
                vst1q_u8_x4(dst + i, block);
            }
            for (; i < image_w * 4; i += 4) {
                dst[i] = src[i+2]; dst[i+1] = src[i+1];
                dst[i+2] = src[i]; dst[i+3] = src[i+3];
            }
        }
    }
}

// The system heap is CPU cached. DSP-side flushes do not replace the
// kernel CPU access protocol on the input and output DMA-BUFs.
static int sync_frame(int fd, unsigned flags) {
    struct dma_buf_sync access={.flags=flags};
    int rc;
    do rc=ioctl(fd,DMA_BUF_IOCTL_SYNC,&access); while (rc<0 && errno==EINTR);
    if (rc) fg_log("Tier 2 DMA-BUF sync failed, discarding batch");
    return rc==0;
}

static int copy_frame(void *output, int bgra, const lsfg_npu_t2_buf *buf) {
    if (!sync_frame(buf->fd,DMA_BUF_SYNC_START|DMA_BUF_SYNC_READ)) return 0;
    pixels(output,image_w*4,buf->handle,buf->stride,bgra);
    return sync_frame(buf->fd,DMA_BUF_SYNC_END|DMA_BUF_SYNC_READ);
}

// Output slots are ordered by timestamp and live until the next post.
static lsfg_npu_t2_answer answer;
int fg_batch(const void *staging, int bgra, int want) {
    if (use_hybrid) return hybrid_batch(staging,bgra,want);
    if (want < 0 || want > LSFG_NPU_GENS) return -1;
    lsfg_npu_t2_buf *cur = &frames[seq & 1];
    lsfg_npu_t2_buf *prev = seq ? &frames[(seq - 1) & 1] : NULL;
    if (!sync_frame(cur->fd,DMA_BUF_SYNC_START|DMA_BUF_SYNC_WRITE)) return -1;
    pixels(cur->handle, cur->stride, staging, image_w * 4, bgra);
    if (!sync_frame(cur->fd,DMA_BUF_SYNC_END|DMA_BUF_SYNC_WRITE)) return -1;
    ++seq;
    if (!lsfg_npu_pipe_t2_post(worker, seq, seq, prev, cur, image_w, image_h, 50, 250, want)) return -1;
    answer.map_failed=answer.map_timed_out=0;
    int ok=lsfg_npu_pipe_t2_join(worker,&answer);
    if (answer.map_failed) return FG_MAP_REFUSED;
    if (answer.map_timed_out) return FG_MAP_TIMEOUT;
    if (!ok) return -1;
    return answer.ngen;
}

void fg_output(void *output, int bgra, int i) {
    if (use_hybrid) { hybrid_output(output,bgra,i); return; }
    copy_frame(output,bgra,&answer.gen[i]);
}

#endif

int fg_generate(void *staging, int bgra) {
    int n = fg_batch(staging, bgra, 1);
    if (n == 1) fg_output(staging, bgra, 0);
    return n;
}

// One job in flight. A late job can never queue a backlog or overwrite
// another job's output. Only the worker accesses the DSP answer.
static struct {
    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t wake;
    const void *input;
    unsigned char *output;
    atomic_int expired;
    size_t bytes;
    uint64_t id, previous, duration;
    int started, quit, busy, result, want, bgra;
#ifndef DECKY_HYBRID
    // At 2x retain one adjacent input across an isolated timeout. Never
    // chain a second catch-up or present an answer after its deadline.
    const void *pending_input;
    unsigned char *pending_output;
    int catchup;
#endif
} job = {.lock = PTHREAD_MUTEX_INITIALIZER, .wake = PTHREAD_COND_INITIALIZER};

#ifndef DECKY_HYBRID
// Published to the pipe thread by t2_post and consumed before t2_join
// returns. Standalone synchronous calls leave the destination unset.
static unsigned char *early_output;
static int copied_outputs;
void decky_t2_copy(const lsfg_npu_t2_buf *buf, int index) {
    if (!early_output || index!=copied_outputs || atomic_load(&job.expired)) return;
    if (!copy_frame(early_output+index*job.bytes,job.bgra,buf)) copied_outputs=-1;
    else ++copied_outputs;
}
#endif

static void *run_jobs(void *unused) {
    (void)unused;
    pthread_mutex_lock(&job.lock);
    while (!job.quit) {
        while (!job.busy && !job.quit) pthread_cond_wait(&job.wake, &job.lock);
        if (job.quit) break;
        pthread_mutex_unlock(&job.lock);
        struct timespec begin, end;
        clock_gettime(CLOCK_MONOTONIC, &begin);
        // After a missed input update motion history without requesting any
        // outputs for the non-adjacent pair. Tier 2 accepts ng=0 for this.
        int want = job.previous + 1 == job.id ? job.want : 0;
        destination=job.output;
#ifndef DECKY_HYBRID
        copied_outputs=0;
        early_output=job.output;
#endif
        int n = fg_batch(job.input, job.bgra, want);
        int first=0;
#ifndef DECKY_HYBRID
        early_output=NULL;
        if (copied_outputs<0) n=-1;
        else first=copied_outputs;
#endif
        for (int j = first; j < n; ++j) {
            // The presenter may have given up while the DSP was running.
            if (atomic_load(&job.expired)) { n = 0; break; }
#ifndef DECKY_HYBRID
            if (!use_hybrid) {
                if (!copy_frame(job.output+j*job.bytes,job.bgra,&answer.gen[j])) { n=-1; break; }
                continue;
            }
#endif
            fg_output(job.output + j * job.bytes, job.bgra, j);
        }
        pthread_mutex_lock(&job.lock);
        clock_gettime(CLOCK_MONOTONIC, &end);
        job.duration = (end.tv_sec - begin.tv_sec) * 1000000000LL + end.tv_nsec - begin.tv_nsec;
        job.previous = job.id;
#ifndef DECKY_HYBRID
        if (n>=0 && !job.quit && job.pending_input) {
            job.input=job.pending_input;
            job.output=job.pending_output;
            job.pending_input=NULL;
            job.catchup=1;
            ++job.id;
            atomic_store(&job.expired,0);
            continue;
        }
#endif
        job.result = n;
        job.busy = 0;
        pthread_cond_signal(&job.wake);
    }
    pthread_mutex_unlock(&job.lock);
    return NULL;
}

int fg_async_start(unsigned w, unsigned h) {
    if (job.started) return 0;
    job.bytes = (size_t)w*h*4;
    job.quit = job.busy = job.result = 0;
    job.duration = job.previous = job.id = 0;
#ifndef DECKY_HYBRID
    job.pending_input=NULL;
    job.catchup=0;
#endif
    if (pthread_create(&job.thread, NULL, run_jobs, NULL)) return 0;
    return job.started = 1;
}

void fg_async_stop(void) {
    if (!job.started) return;
    pthread_mutex_lock(&job.lock);
    job.quit = 1;
#ifndef DECKY_HYBRID
    job.pending_input=NULL;
    job.pending_output=NULL;
#endif
    atomic_store(&job.expired, 1);
    pthread_cond_signal(&job.wake);
    pthread_mutex_unlock(&job.lock);
    pthread_join(job.thread, NULL);
    job.input = job.output = NULL;
    job.started = 0;
}

static _Thread_local int lend_fifo;
void fg_lend_fifo(int enable) { lend_fifo=enable; }

// -2 keeps the old input pinned. -3 pins the immediately preceding
// original instead. The presenter already protects the current original.
int fg_exchange(const void *src, void *out, int bgra, int want, uint64_t id, uint64_t *duration) {
    pthread_mutex_lock(&job.lock);
    // A near miss would also invalidate the next motion pair. The presenter
    // may lend us part of its FIFO image acquisition budget at 2x.
    if (job.busy) {
        struct timespec end;
        clock_gettime(CLOCK_MONOTONIC, &end);
        // A non-adjacent result cannot be presented. Give the worker a
        // short chance to take the new input, without a full frame wait.
        end.tv_nsec += job.id+1==id ? 3000000 : 500000;
        if (lend_fifo && job.id+1==id && job.want==1 && want==1)
            end.tv_nsec += 2000000;
        if (end.tv_nsec >= 1000000000) { ++end.tv_sec; end.tv_nsec -= 1000000000; }
        while (job.busy && !pthread_cond_clockwait(&job.wake, &job.lock, CLOCK_MONOTONIC, &end)) {}
        if (job.busy) {
            atomic_store(&job.expired, 1);
            int late=-2;
#ifndef DECKY_HYBRID
            job.pending_input=NULL;
            if (job.id+1==id) {
                late=-3;
                if (!job.catchup && job.want==1 && want==1 && job.bgra==bgra) {
                    job.pending_input=src;
                    job.pending_output=out;
                }
            }
#endif
            pthread_mutex_unlock(&job.lock);
            return late;
        }
    }
    *duration = job.duration;
    int n = job.result;
    if (n >= 0) {
        if (job.id + 1 != id) n = 0;
#ifndef DECKY_HYBRID
        job.catchup=0;
#endif
        job.input = src;
        atomic_store(&job.expired, 0);
        job.id = id;
        job.output = out;
        job.bgra = bgra;
        job.want = want;
        job.busy = 1;
        pthread_cond_signal(&job.wake);
    }
    pthread_mutex_unlock(&job.lock);
    return n;
}
#endif
