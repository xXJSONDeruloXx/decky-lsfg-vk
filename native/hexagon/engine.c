// SPDX-License-Identifier: GPL-3.0-or-later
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
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <pthread.h>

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
    config.log = report;
    return config.dll_path && config.params_dir && getenv("DECKY_FG_DIR");
}

#ifdef PROBE
int launch_game(char **args, const lsfg_npu_local_config *config);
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
    if (!configure()) return 1;
    if (argc > 2 && !strcmp(argv[1], "--launch")) {
        host_service = 1;
        int rc = launch_game(argv + 2, &config);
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
    if (!lsfg_npu_local_check_dll(&config, why, sizeof why)) {
        report(NULL, why);
        return 3;
    }
    report(NULL, "DSP and LSFG 3.1 DLL probe passed");
    return 0;
}
#else
// One pipe per process. Its upstream worker lives until process exit.
// The layer serializes all calls and joins each job before reusing buffers.
static lsfg_npu_pipe *worker;
lsfg_npu *host_open(void *ctx, uint32_t w, uint32_t h);
static lsfg_npu_t2_buf frames[2 + LSFG_NPU_GENS];
static uint64_t seq;
static struct timespec started;
static lsfg_npu_xfer flow;

static int acquire(void *ctx, uint32_t w, uint32_t h, int want, lsfg_npu_t2_buf *out) {
    (void)ctx;
    if (want < 1 || want > LSFG_NPU_GENS || w != flow.w[0] || h != flow.h[0]) return 0;
    for (int i = 0; i < want; ++i) out[i] = frames[2+i];
    return want;
}

void fg_close(void) {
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

int fg_open(unsigned w, unsigned h) {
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
    fg_log("Starting Tier 2 via host, 4 MiB VTCM cap, 4 DSP workers");
    clock_gettime(CLOCK_MONOTONIC, &started);
    flow.w[0] = w;
    flow.h[0] = h;
    flow.ow = (w + 3) / 4;
    flow.oh = (h + 3) / 4;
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
    if (lsfg_npu_pipe_service(worker, &flow, 1, NULL, NULL))
        return lsfg_npu_pipe_t2_ok(worker) ? 1 : -1;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec - started.tv_sec > 15 ? -1 : 0;
}

static void pixels(unsigned char *dst, unsigned ds, const unsigned char *src, unsigned ss, int bgra) {
    for (unsigned y = 0; y < flow.h[0]; ++y, dst += ds, src += ss) {
        if (!bgra) memcpy(dst, src, flow.w[0] * 4);
        else {
            // DMA buffers can be uncached. Read and write a full cache line at
            // a time, avoiding alternating scalar loads and stores.
            unsigned i = 0;
            for (; i + 64 <= flow.w[0] * 4; i += 64) {
                uint8x16x4_t block = vld4q_u8(src + i);
                uint8x16_t red = block.val[2];
                block.val[2] = block.val[0];
                block.val[0] = red;
                vst4q_u8(dst + i, block);
            }
            for (; i < flow.w[0] * 4; i += 4) {
                dst[i] = src[i+2]; dst[i+1] = src[i+1];
                dst[i+2] = src[i]; dst[i+3] = src[i+3];
            }
        }
    }
}

// Output slots are ordered by timestamp and live until the next post.
static lsfg_npu_t2_answer answer;
int fg_batch(void *staging, int bgra, int want) {
    if (want < 1 || want > LSFG_NPU_GENS) return -1;
    lsfg_npu_t2_buf *cur = &frames[seq & 1];
    lsfg_npu_t2_buf *prev = seq ? &frames[(seq - 1) & 1] : NULL;
    pixels(cur->handle, cur->stride, staging, flow.w[0] * 4, bgra);
    ++seq;
    if (!lsfg_npu_pipe_t2_post(worker, seq, seq, prev, cur, flow.w[0], flow.h[0], 50, 250, want)
        || !lsfg_npu_pipe_t2_join(worker, &answer)) return -1;
    return answer.ngen;
}

void fg_output(void *output, int bgra, int i) {
    pixels(output, flow.w[0] * 4, answer.gen[i].handle, answer.gen[i].stride, bgra);
}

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
    unsigned char *input, *output;
    size_t bytes;
    uint64_t id, previous, duration;
    int started, quit, busy, result, want, bgra;
} job = {.lock = PTHREAD_MUTEX_INITIALIZER, .wake = PTHREAD_COND_INITIALIZER};

static void *run_jobs(void *unused) {
    (void)unused;
    pthread_mutex_lock(&job.lock);
    while (!job.quit) {
        while (!job.busy && !job.quit) pthread_cond_wait(&job.wake, &job.lock);
        if (job.quit) break;
        pthread_mutex_unlock(&job.lock);
        struct timespec begin, end;
        clock_gettime(CLOCK_MONOTONIC, &begin);
        int n = fg_batch(job.input, job.bgra, job.want);
        // A skipped input means the DSP history is not the displayed pair.
        if (n > 0 && job.previous + 1 != job.id) n = 0;
        for (int j = 0; j < n; ++j)
            fg_output(job.output + j * job.bytes, job.bgra, j);
        pthread_mutex_lock(&job.lock);
        clock_gettime(CLOCK_MONOTONIC, &end);
        job.duration = (end.tv_sec - begin.tv_sec) * 1000000000LL + end.tv_nsec - begin.tv_nsec;
        job.previous = job.id;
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
    job.input = malloc(job.bytes);
    if (!job.input) return 0;
    job.quit = job.busy = job.result = 0;
    job.duration = job.previous = job.id = 0;
    if (pthread_create(&job.thread, NULL, run_jobs, NULL)) {
        free(job.input);
        return 0;
    }
    return job.started = 1;
}

void fg_async_stop(void) {
    if (!job.started) return;
    pthread_mutex_lock(&job.lock);
    job.quit = 1;
    pthread_cond_signal(&job.wake);
    pthread_mutex_unlock(&job.lock);
    pthread_join(job.thread, NULL);
    free(job.input);
    job.started = 0;
}

// -2 means still working. No new job was submitted in that case.
int fg_exchange(const void *src, void *out, int bgra, int want, uint64_t id, uint64_t *duration) {
    pthread_mutex_lock(&job.lock);
    // A near miss would also invalidate the next motion pair. Limit the
    // grace period to 3 ms, never wait for an entire DSP invocation.
    if (job.busy) {
        struct timespec end;
        clock_gettime(CLOCK_REALTIME, &end);
        end.tv_nsec += 3000000;
        if (end.tv_nsec >= 1000000000) { ++end.tv_sec; end.tv_nsec -= 1000000000; }
        while (job.busy && !pthread_cond_timedwait(&job.wake, &job.lock, &end)) {}
        if (job.busy) {
            pthread_mutex_unlock(&job.lock);
            return -2;
        }
    }
    *duration = job.duration;
    int n = job.result;
    if (n >= 0) {
        if (job.id + 1 != id) n = 0;
        memcpy(job.input, src, job.bytes);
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
