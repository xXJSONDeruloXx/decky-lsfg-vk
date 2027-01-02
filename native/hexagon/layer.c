// SPDX-License-Identifier: GPL-3.0-or-later
// Linux WSI adapter for lsfg-hexagon. One foreground swapchain per process.
#define VK_NO_PROTOTYPES
#include <vulkan/vk_layer.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdbool.h>
#include <fcntl.h>
#include <unistd.h>
#include "present_ext.h"
#include "lsfg_api.h"
#include "cadence.h"
#include "frame_times.h"
#ifndef DECKY_HYBRID
#include "tier.h"
#endif
#include "display.h"

static const void *find_info(const void *chain, unsigned tag) {
    for (const VkBaseInStructure *p = chain; p; p = p->pNext)
        if ((unsigned)p->sType == tag) return p;
    return NULL;
}

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

// Read only the profile fields emitted by ConfigurationManager. Reopen on
// each poll because Decky replaces conf.toml atomically.
typedef struct {
    int fifo, preserve, multiplier, fixed, target_fps;
    unsigned flow_percent;
} Options;

// ConfigurationManager writes decimal fractions with a dot, even in games
// that change LC_NUMERIC. Round to the slider's one-percent steps.
static unsigned flow_percent(const char *value) {
    if (strncmp(value, "0.", 2)) return 100;
    value += 2;
    size_t digits = strspn(value, "0123456789");
    if (!digits || (value[digits] && value[digits] != '\r' && value[digits] != '\n')) return 100;
    unsigned percent = (value[0] - '0') * 10;
    if (digits > 1) percent += value[1] - '0';
    if (digits > 2 && value[2] >= '5') ++percent;
    return percent >= 25 ? percent : 100;
}

static Options read_profile(const char *path, const char *app) {
    Options opts = {.fifo = 1, .flow_percent = 100};
    if (!path || !app || !*app) {
        opts.multiplier = 2; // standalone Vulkan tests
        return opts;
    }
    if (strlen(app) > 20 || strspn(app, "0123456789") != strlen(app)) return opts;
    FILE *f = fopen(path, "re");
    if (!f) return opts;
    char key[24], *line = NULL;
    size_t capacity = 0;
    snprintf(key, sizeof key, "\"%s\"", app);
    int match = 0;
    while (getline(&line, &capacity, f) >= 0) {
        if (line[0] == '[' && match) break;
        if (!strncmp(line, "active_in = [", 13)) match = strstr(line, key) != NULL;
        if (!match) continue;
        if (sscanf(line, "multiplier = %d", &opts.multiplier) == 1) continue;
        if (!strncmp(line, "flow_scale = ", 13)) opts.flow_percent = flow_percent(line + 13);
        if (line[0] == '#') {
            line[strcspn(line, "\r\n")] = 0;
            if (!strcmp(line, "# decky: hexagon_auto = false")) opts.fixed = 1;
            if (!strcmp(line, "# decky: target_fps = 60")) opts.target_fps = 60;
            if (!strcmp(line, "# decky: target_fps = 90")) opts.target_fps = 90;
            if (!strcmp(line, "# decky: target_fps = 120")) opts.target_fps = 120;
        }
        if (strstr(line, "override_present_mode = false") == line) opts.fifo = 0;
        if (strstr(line, "preserve_swapchain_image_count = true") == line) opts.preserve = 1;
    }
    free(line);
    fclose(f);
    if (opts.multiplier > 4) opts.multiplier = 4;
    // OFF always wins. Otherwise the multiplier and fixed flag are retained
    // in the profile for switching back, independent of the FPS target.
    if (opts.multiplier < 2) opts.target_fps = 0;
    if (opts.target_fps) {
        opts.multiplier = 4;
        opts.fixed = 0;
    }
    return opts;
}

static Options options(void) {
    return read_profile(getenv("LSFGVK_CONFIG"), getenv("SteamAppId"));
}

// CPU-only planner from the pinned lsfg-hexagon Tier 1 source. Its
// model IDs are 0 (3.1) and 4 (4). Both layers link the same object.
int lsfg_npu_vtcm_largest(uint32_t,uint32_t,uint32_t,int,int64_t,uint32_t *,uint32_t *);
void fg_resources(unsigned,int);

static int requested_l4(void) {
#ifdef DECKY_HYBRID
    const char *model=getenv("DECKY_FG_MODEL");
    return model && !strcmp(model,"4");
#else
    return 0;
#endif
}

static VkExtent2D flow_extent(VkExtent2D image, unsigned percent, int l4, unsigned mib, int workers) {
    unsigned shorter=image.width<image.height ? image.width : image.height;
    unsigned num=percent, den=100;
    if (!l4 && shorter*percent<25600) { num=256; den=shorter; }
    unsigned w=(image.width*num+den/2)/den, h=(image.height*num+den/2)/den;
    VkExtent2D out={0};
    for (;workers>0;--workers)
        if (lsfg_npu_vtcm_largest(l4 ? 4 : 0,w,h,workers,(int64_t)mib<<20,&out.width,&out.height)) break;
    return out;
}

int fg_open(unsigned, unsigned, unsigned, unsigned);
int fg_ready(void);
int fg_async_start(unsigned, unsigned);
void fg_async_stop(void);
int fg_exchange(const void *, void *, int, int, uint64_t, uint64_t *);
void fg_close(void);
#ifndef DECKY_HYBRID
void fg_select_hybrid(int);
unsigned fg_hvx_threads(void);
#endif
void fg_log(const char *);

typedef struct Instance {
    VkInstance handle;
    PFN_vkGetInstanceProcAddr next;
    struct Instance *link;
    int timing_caps;
} Instance;

typedef struct Device {
    VkDevice handle;
    PFN_vkGetDeviceProcAddr next;
    PFN_vkSetDeviceLoaderData init;
    VkPhysicalDeviceMemoryProperties memory;
    VkPhysicalDevice physical;
    PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR relative_caps;
    PFN_vkGetRefreshCycleDurationGOOGLE refresh;
    int dma;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR surfaceCaps;
    unsigned family;
    VkQueue *queues;
    uint32_t queue_count;
    struct Device *link;
} Device;

static Instance *instances;
static Device *devices;
static pthread_mutex_t registry = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t render = PTHREAD_MUTEX_INITIALIZER;
#define VK(d, name) ((PFN_vk##name)(d)->next((d)->handle, "vk" #name))
#define KEY(handle) (*(void **)(handle))

// Physical devices share the instance dispatch key. Queues share their device's.
#define REGISTRY(Type, list) \
static Type *lookup##Type(void *handle, int remove) { \
    pthread_mutex_lock(&registry); \
    Type **p = &list; \
    while (*p && KEY((*p)->handle) != KEY(handle)) p = &(*p)->link; \
    Type *result = *p; \
    if (remove && result) *p = result->link; \
    pthread_mutex_unlock(&registry); \
    return result; \
}
REGISTRY(Instance, instances)
REGISTRY(Device, devices)

static VkResult CreateInstance(const VkInstanceCreateInfo *info, const VkAllocationCallbacks *a, VkInstance *out) {
    VkLayerInstanceCreateInfo *chain = (void *)info->pNext;
    while (chain && (chain->sType != VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO ||
                     chain->function != VK_LAYER_LINK_INFO)) chain = (void *)chain->pNext;
    if (!chain || !chain->u.pLayerInfo) return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vkGetInstanceProcAddr next = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;
    Instance *i = calloc(1, sizeof *i);
    if (!i) return VK_ERROR_OUT_OF_HOST_MEMORY;
    LSFGVKMangoHudInfo hud = {.isPresent = true, .requiresVsync = options().fifo};
    const LSFGVKCreateQuery *query = find_info(info->pNext, LSFGVK_STRUCTURE_TYPE_CREATE_QUERY);
    if (query && query->mangohud_info) *query->mangohud_info = hud;
    LSFGVKCreateInfo marker = {LSFGVK_STRUCTURE_TYPE_CREATE_INFO, info->pNext, &hud};
    VkInstanceCreateInfo local = *info;
    local.pNext = &marker;
    const char *instance_names[256];
    int caps = timing_instance(&local,instance_names);
    VkResult r = ((PFN_vkCreateInstance)next(NULL, "vkCreateInstance"))(&local, a, out);
    if (r) { free(i); return r; }
    pthread_mutex_lock(&registry);
    *i = (Instance){*out, next, instances, caps};
    instances = i;
    pthread_mutex_unlock(&registry);
    return r;
}

static void DestroyInstance(VkInstance instance, const VkAllocationCallbacks *a) {
    if (!instance) return;
    Instance *i = lookupInstance(instance, 1);
    VK(i, DestroyInstance)(instance, a);
    free(i);
}

static VkResult CreateDevice(VkPhysicalDevice phy, const VkDeviceCreateInfo *info,
                             const VkAllocationCallbacks *a, VkDevice *out) {
    Instance *i = lookupInstance(phy, 0);
    VkLayerDeviceCreateInfo *link = NULL;
    PFN_vkSetDeviceLoaderData init = NULL;
    for (VkLayerDeviceCreateInfo *p = (void *)info->pNext; p; p = (void *)p->pNext) {
        if (p->sType != VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO) continue;
        if (p->function == VK_LAYER_LINK_INFO) link = p;
        if (p->function == VK_LOADER_DATA_CALLBACK) init = p->u.pfnSetDeviceLoaderData;
    }
    if (!i || !link || !link->u.pLayerInfo) return VK_ERROR_INITIALIZATION_FAILED;
    Device *d = calloc(1, sizeof *d);
    if (!d) return VK_ERROR_OUT_OF_HOST_MEMORY;
    VkLayerDeviceLink *next = link->u.pLayerInfo;
    d->next = next->pfnNextGetDeviceProcAddr;
    d->init = init;
    link->u.pLayerInfo = next->pNext;
    PFN_vkCreateDevice create = (PFN_vkCreateDevice)next->pfnNextGetInstanceProcAddr(i->handle, "vkCreateDevice");
    VkDeviceCreateInfo enhanced = *info;
    const char *names[259];
    int timing = 0, swapchain = 0;
    PFN_vkEnumerateDeviceExtensionProperties enumerate = VK(i, EnumerateDeviceExtensionProperties);
    VkExtensionProperties available[512];
    uint32_t count_ext = 512;
    if (enumerate && info->enabledExtensionCount <= 256 &&
        enumerate(phy, NULL, &count_ext, available) == VK_SUCCESS) {
        for (unsigned k=0;k<info->enabledExtensionCount;k++) {
            names[k]=info->ppEnabledExtensionNames[k];
            if (!strcmp(names[k],VK_KHR_SWAPCHAIN_EXTENSION_NAME)) swapchain=1;
            if (!strcmp(names[k],VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME)) timing=1;
        }
        for (unsigned k=0;swapchain && !timing && k<count_ext;k++) {
            if (strcmp(available[k].extensionName,VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME)) continue;
            names[enhanced.enabledExtensionCount++]=VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME;
            timing=1;
        }
        const char *needed[] = {VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME};
        unsigned base_count=enhanced.enabledExtensionCount;
        d->dma = 1;
        for (int n=0;n<2;n++) {
            unsigned k=0;
            while (k<count_ext && strcmp(available[k].extensionName,needed[n])) ++k;
            if (k==count_ext) { d->dma=0; break; }
            for (k=0;k<enhanced.enabledExtensionCount && strcmp(names[k],needed[n]);k++) {}
            if (k==enhanced.enabledExtensionCount) names[enhanced.enabledExtensionCount++]=needed[n];
        }
        if (!d->dma) enhanced.enabledExtensionCount=base_count;
        enhanced.ppEnabledExtensionNames=names;
        info=&enhanced;
    }
    VkPhysicalDevicePresentTimingFeaturesEXT ext={0};
    const char *extended[264];
    if (i->timing_caps && timing_device(phy,&enhanced,enumerate,
        VK(i, GetPhysicalDeviceFeatures2KHR),&ext,extended)) {
        d->relative_caps=VK(i, GetPhysicalDeviceSurfaceCapabilities2KHR);
        info=&enhanced;
    }
    VkResult r = create(phy, info, a, out);
    if (r) { free(d); return r; }
    d->handle = *out;
    if (timing) d->refresh = VK(d, GetRefreshCycleDurationGOOGLE);
    d->physical = phy;
    d->surfaceCaps = VK(i, GetPhysicalDeviceSurfaceCapabilitiesKHR);
    VK(i, GetPhysicalDeviceMemoryProperties)(phy, &d->memory);
    VkQueueFamilyProperties props[32];
    uint32_t count = 32;
    VK(i, GetPhysicalDeviceQueueFamilyProperties)(phy, &count, props);
    for (unsigned j = 0; j < info->queueCreateInfoCount; ++j) {
        const VkDeviceQueueCreateInfo *q = &info->pQueueCreateInfos[j];
        unsigned f = q->queueFamilyIndex;
        if (f < count && !q->flags && (props[f].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
            d->family = f;
            d->queues = calloc(q->queueCount, sizeof *d->queues);
            if (d->queues) {
                d->queue_count = q->queueCount;
                for (uint32_t k = 0; k < q->queueCount; ++k)
                    VK(d, GetDeviceQueue)(*out, f, k, &d->queues[k]);
            }
            break;
        }
    }
    pthread_mutex_lock(&registry);
    d->link = devices;
    devices = d;
    pthread_mutex_unlock(&registry);
    return r;
}

// Two originals alternate normally. A third keeps readback running even
// when the worker still owns an older image. Each output bank holds up to 4x.
enum { ORIGINAL_SLOTS = 3, BATCH_SLOTS = 3, STAGING_SLOTS = ORIGINAL_SLOTS + 2 * BATCH_SLOTS };

typedef struct {
    uint64_t start, stable_since, interval, cost;
    unsigned expected[3], delivered[3], busy[3], slot, filled;
} RateWindow;

typedef struct {
    uint64_t retry_at;
    unsigned drops;
} RateBackoff;

static struct {
    Device *owner;
    VkSwapchainKHR chain;
    VkQueue queue;
    VkExtent2D size, flow;
    unsigned pending_percent, configured_percent, applied_percent;
    unsigned mib;
    int shared_only, fallback31;
    FlowGovernor governor;
    RelativeTiming relative;
    uint64_t resize_at;
    int bgra;
    VkImage images[32];
    uint32_t count;
    VkCommandPool pool;
    VkCommandBuffer cmd, restore_cmd, read_cmd;
    VkFence read_done;
    VkQueue transfer_queue;
    int reading;
    uint64_t input_wait_ns;
    VkFence restored;
    int restoring;
    VkFence copied;
    VkSemaphore acquired, uploaded[32];
    int pending, fifo, timing;
    VkBuffer buffer;
    VkDeviceMemory memory;
    void *mapped;
    int exported;
    int running;
    uint64_t poll_at, retry_at;
    unsigned failures, fault_count;
    int target, rate, observed, fixed;
    int target_fps;
#ifndef DECKY_HYBRID
    int fallback, switch_pending;
    TierIntervals intervals;
    TierBudget budget;
    TierMaps maps;
    unsigned hvx;
#endif
    Cadence cadence;
    DisplayClock display;
    unsigned pending_want;
    RateWindow rates;
    RateBackoff backoff[5]; // Indexed by the multiplier that failed.
    uint64_t serial, last_input;
    unsigned previous_slot, worker_slot;
    VkDeviceSize bytes;
    unsigned missed, unpaired, late;
    uint64_t window_start, readback_ns, worker_ns, exchange_ns, exchange_max;
    unsigned completed;
#ifndef DECKY_HYBRID
    unsigned extended_sent, spare_retries, spare_saved;
#endif
    unsigned inputs, outputs;
    int connected;
    unsigned presented;
    unsigned unavailable;
    int warned_queue;
    FrameTimes frames;
    uint64_t sample_start;
    unsigned sample_input, sample_generated;
    const char *sample_state;
} ctx;

// Sample only completed presents on the selected game swapchain. One small
// atomic snapshot per second, independently of the debug log and other apps.
static void publish_status(const char *state, uint64_t now, double seconds) {
    const char *app = getenv("SteamAppId"), *cache = getenv("DECKY_FG_CACHE");
    if (!cache || !app || !*app || strlen(app)>20 || strspn(app,"0123456789")!=strlen(app)) return;
    int dir = open(cache, O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (dir < 0) return;
    char file[64], tmp[96];
    snprintf(file,sizeof file,"status-%s.json",app);
    snprintf(tmp,sizeof tmp,".%s.%d",file,(int)getpid());
    int fd = openat(dir,tmp,O_CREAT|O_EXCL|O_WRONLY|O_CLOEXEC|O_NOFOLLOW,0600);
    if (fd>=0) {
        const char *model = "3.1";
#ifdef DECKY_HYBRID
        if (requested_l4() && !ctx.fallback31) model = "4";
        int tier = 1;
#else
        int tier = ctx.fallback ? 1 : 2;
#endif
        FrameSummary metrics=frame_summary(&ctx.frames);
        int written=dprintf(fd,"{\"state\":\"%s\",\"model\":\"%s\",\"pid\":%d,\"time_ns\":%llu,"
            "\"mean_us\":%u,\"worst_us\":%u,\"low_x10\":%u,\"refresh_hz\":%u,\"timed\":%d,\"flow_percent\":%u,\"tier\":%d,"
            "\"target\":%d,\"rate\":%d,\"target_fps\":%d,\"inputs\":%u,\"generated\":%u,\"elapsed_ms\":%u}\n",
            state,model,(int)getpid(),(unsigned long long)now,
            metrics.mean_us,metrics.worst_us,metrics.low_x10,ctx.display.hz,ctx.display.used,ctx.applied_percent,tier,ctx.target,ctx.rate,ctx.target_fps,
            ctx.sample_input,ctx.sample_generated,(unsigned)(seconds*1000));
        if (close(fd) || written<=0 || renameat(dir,tmp,dir,file)) unlinkat(dir,tmp,0);
    }
    close(dir);
}

static void sample_present(unsigned sent) {
    uint64_t now=now_ns();
    if (ctx.target>=2) frame_record(&ctx.frames,now);
    else ctx.frames=(FrameTimes){0};
    const char *state=ctx.target<2 ? "off" : !ctx.running ? "waiting" :
        !ctx.connected ? "starting" : "ready";
    if (!ctx.sample_state || strcmp(ctx.sample_state,state) || now-ctx.sample_start>2500000000ULL) {
        ctx.sample_state=state;
        ctx.sample_start=now;
        ctx.sample_input=ctx.sample_generated=0;
        publish_status(state,now,0);
        return;
    }
    ++ctx.sample_input;
    ctx.sample_generated+=sent;
    if (now-ctx.sample_start<1000000000ULL) return;
    publish_status(ctx.sample_generated ? "active" : state,now,(now-ctx.sample_start)/1e9);
    if (ctx.frames.count && now>=ctx.frames.log_at) {
        ctx.frames.log_at=now+5000000000ULL;
        FrameSummary m=frame_summary(&ctx.frames);
        char line[192];
        snprintf(line,sizeof line,"source pacing: samples=%u mean_us=%u worst_us=%u low_x10=%u flow=%u%% hz=%u target=%d tier=%d pid=%d bypass=%d",
                 ctx.frames.count,m.mean_us,m.worst_us,m.low_x10,ctx.applied_percent,
                 ctx.display.hz,ctx.target_fps,
#ifdef DECKY_HYBRID
                 1,
#else
                 ctx.fallback ? 1 : 2,
#endif
                 (int)getpid(),ctx.cadence.bypass);
        fg_log(line);
    }
    ctx.sample_start=now;
    ctx.sample_input=ctx.sample_generated=0;
}

static VkResult finish_copy(Device *d) {
    VkFence fences[3];
    uint32_t count=0;
    if (ctx.reading) fences[count++]=ctx.read_done;
    if (ctx.restoring) fences[count++]=ctx.restored;
    if (ctx.pending) fences[count++]=ctx.copied;
    if (!count) return VK_SUCCESS;
    VkResult r=VK(d, WaitForFences)(d->handle,count,fences,VK_TRUE,UINT64_MAX);
    if (r) return r;
    ctx.reading=ctx.restoring=ctx.pending=0;
    return VK(d, ResetFences)(d->handle,count,fences);
}

static void release(void) {
    Device *d = ctx.owner;
    if (!d) return;
    uint64_t begin=now_ns();
    if (ctx.sample_state) publish_status("idle",begin,0);
    finish_copy(d);
    fg_async_stop();
    fg_close();
    VkDevice dev = d->handle;
    if (ctx.mapped) VK(d, UnmapMemory)(dev, ctx.memory);
    VK(d, DestroyBuffer)(dev, ctx.buffer, NULL);
    VK(d, FreeMemory)(dev, ctx.memory, NULL);
    VK(d, DestroyCommandPool)(dev, ctx.pool, NULL);
    VK(d, DestroyFence)(dev, ctx.copied, NULL);
    VK(d, DestroyFence)(dev, ctx.restored, NULL);
    VK(d, DestroyFence)(dev, ctx.read_done, NULL);
    VK(d, DestroySemaphore)(dev, ctx.acquired, NULL);
    for (unsigned j = 0; j < 32; ++j)
        if (ctx.uploaded[j]) VK(d, DestroySemaphore)(dev, ctx.uploaded[j], NULL);
#ifndef DECKY_HYBRID
    fg_select_hybrid(0);
#endif
    if (ctx.running) {
        char line[96];
        snprintf(line,sizeof line,"NPU swapchain released pid=%d in %.2f ms",(int)getpid(),(now_ns()-begin)/1e6);
        fg_log(line);
    }
    memset(&ctx, 0, sizeof ctx);
}

static void DestroyDevice(VkDevice dev, const VkAllocationCallbacks *a) {
    if (!dev) return;
    Device *d = lookupDevice(dev, 1);
    pthread_mutex_lock(&render);
    if (ctx.owner == d) release();
    pthread_mutex_unlock(&render);
    VK(d, DestroyDevice)(dev, a);
    free(d->queues);
    free(d);
}

static int enabled(const char *key) {
    const char *flag = getenv(key);
    return flag && !strcmp(flag, "1");
}

static int upscaler_requested(void) {
    const char *fsr=getenv("VELA_NPU"), *sr=getenv("VELA_NPUSR");
    return (fsr && *fsr && strcmp(fsr,"0")) || (sr && *sr && strcmp(sr,"0"));
}

static int vela_conflict(unsigned *faults, int *sharing) {
    // Vela can add its flags after the Steam wrapper ran. Its FSR layer
    // sets VELA_NPU=1 even when Universal SR is in standby (model=off).
    if (enabled("VELA_NPUFG") || enabled("VELA_FG")) return 1;
    FILE *file = fopen("/run/vela-npu/diag/status.json", "re");
    if (!file) return 0;
    char line[256];
    unsigned clients = 0, errors = 0, timeouts = 0;
    int fields = 0;
    while (fgets(line, sizeof line, file)) {
        if (sscanf(line, " \"active_clients\" : %u", &clients) == 1) continue;
        fields += sscanf(line, " \"total_errors\" : %u", &errors) == 1;
        fields += sscanf(line, " \"soft_timeouts\" : %u", &timeouts) == 1;
    }
    if (faults && fields == 2) *faults = errors + timeouts;
    fclose(file);
    if (sharing && clients) *sharing=1;
    return clients > (unsigned)upscaler_requested();
}

static int prepare(Device *d, VkSwapchainKHR chain, VkExtent2D size, int bgra) {
    VkDevice dev = d->handle;
    ctx.owner = d;
    ctx.chain = chain;
    ctx.size = size;
    ctx.bytes = (VkDeviceSize)size.width * size.height * 4;
    ctx.bgra = bgra;
    ctx.count = 32;
    if (VK(d, GetSwapchainImagesKHR)(dev, chain, &ctx.count, ctx.images) || ctx.count < 3) return 0;
    VkCommandPoolCreateInfo pool = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = d->family, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    if (VK(d, CreateCommandPool)(dev, &pool, NULL, &ctx.pool)) return 0;
    VkCommandBufferAllocateInfo cmd = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = ctx.pool, .commandBufferCount = 1};
    if (VK(d, AllocateCommandBuffers)(dev, &cmd, &ctx.cmd) || d->init(dev, ctx.cmd)) return 0;
    VkFenceCreateInfo fence = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (VK(d, CreateFence)(dev, &fence, NULL, &ctx.copied)) return 0;
    if (VK(d, AllocateCommandBuffers)(dev, &cmd, &ctx.restore_cmd) || d->init(dev, ctx.restore_cmd) ||
        VK(d, CreateFence)(dev, &fence, NULL, &ctx.restored)) return 0;
    if (VK(d, AllocateCommandBuffers)(dev,&cmd,&ctx.read_cmd) || d->init(dev,ctx.read_cmd) ||
        VK(d, CreateFence)(dev,&fence,NULL,&ctx.read_done)) return 0;
    VkSemaphoreCreateInfo sem = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    if (VK(d, CreateSemaphore)(dev, &sem, NULL, &ctx.acquired)) return 0;
    // Reacquiring the same image orders reuse after its previous present.
    for (unsigned j = 0; j < ctx.count; ++j)
        if (VK(d, CreateSemaphore)(dev, &sem, NULL, &ctx.uploaded[j])) return 0;
    VkBufferCreateInfo buf = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = STAGING_SLOTS * ctx.bytes, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkExternalMemoryBufferCreateInfo external = {.sType=VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
        .handleTypes=VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    VkExportMemoryAllocateInfo export = {.sType=VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO,
        .handleTypes=external.handleTypes};
    if (d->dma && VK(d, GetMemoryFdKHR)) buf.pNext=&external;
retry_buffer:
    if (VK(d, CreateBuffer)(dev, &buf, NULL, &ctx.buffer)) {
        if (buf.pNext) { buf.pNext=NULL; goto retry_buffer; }
        return 0;
    }
    VkMemoryRequirements req;
    VK(d, GetBufferMemoryRequirements)(dev, ctx.buffer, &req);
    unsigned flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    // Prefer coherent cached reads when the driver exposes them.
    for (unsigned pass = 0; pass < 2; ++pass)
    for (unsigned m = 0; m < d->memory.memoryTypeCount; ++m) {
        if (!pass && !(d->memory.memoryTypes[m].propertyFlags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) continue;
        if (!(req.memoryTypeBits & (1u << m)) || (d->memory.memoryTypes[m].propertyFlags & flags) != flags) continue;
        VkMemoryAllocateInfo alloc = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = req.size, .memoryTypeIndex = m};
        // Uncached mappings are too slow for CPU resampling.
        if (buf.pNext && pass) break;
        if (buf.pNext) alloc.pNext=&export;
        if (VK(d, AllocateMemory)(dev, &alloc, NULL, &ctx.memory)) continue;
        ctx.exported=buf.pNext!=NULL;
        return !VK(d, BindBufferMemory)(dev, ctx.buffer, ctx.memory, 0)
            && !VK(d, MapMemory)(dev, ctx.memory, 0, req.size, 0, &ctx.mapped);
    }
    if (buf.pNext) {
        VK(d, DestroyBuffer)(dev, ctx.buffer, NULL);
        ctx.buffer=VK_NULL_HANDLE;
        buf.pNext=NULL;
        goto retry_buffer;
    }
    return 0;
}

// These optional presentation features postdate our pinned Vulkan headers.
// Keep IDs and wait fences on the final present of each pair.
static int supported_flags(VkSwapchainCreateFlagsKHR flags) {
    const VkSwapchainCreateFlagsKHR present_id_2 = 0x40u;
    const VkSwapchainCreateFlagsKHR present_wait_2 = 0x80u;
    const VkSwapchainCreateFlagsKHR present_timing = 0x200u;
    return !(flags & ~(VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR |
                        present_id_2 | present_wait_2 | present_timing));
}

static VkResult CreateSwapchainKHR(VkDevice dev, const VkSwapchainCreateInfoKHR *info,
                                   const VkAllocationCallbacks *a, VkSwapchainKHR *out) {
    Device *d = lookupDevice(dev, 0);
    VkSwapchainCreateInfoKHR ci = *info;
    if (vela_conflict(NULL,NULL)) {
        fg_log("Vela frame generation or an extra NPU client detected, skipping Hexagon");
        return VK(d, CreateSwapchainKHR)(dev, info, a, out);
    }
    int bgra = ci.imageFormat == VK_FORMAT_B8G8R8A8_UNORM || ci.imageFormat == VK_FORMAT_B8G8R8A8_SRGB;
    int rgba = ci.imageFormat == VK_FORMAT_R8G8B8A8_UNORM || ci.imageFormat == VK_FORMAT_R8G8B8A8_SRGB;
    VkExtent2D s = ci.imageExtent;
    int eligible = d->queue_count && d->init && (bgra || rgba)
        && supported_flags(ci.flags) && ci.imageArrayLayers == 1
        && ci.imageColorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR
        && s.width >= 640 && s.height >= 360 && s.width <= 1920 && s.height <= 1080
        && !(s.width % 2 || s.height % 2);
    VkSurfaceCapabilitiesKHR caps;
    VkImageUsageFlags transfers = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    eligible = eligible && d->surfaceCaps && !d->surfaceCaps(d->physical, ci.surface, &caps)
        && (caps.supportedUsageFlags & transfers) == transfers;
    char details[192];
    snprintf(details, sizeof details,
             "%ux%u format=%d color=%d flags=%u queue=%d init=%d caps=%d eligible=%d",
             s.width, s.height, ci.imageFormat, ci.imageColorSpace, ci.flags,
             d->queue_count != 0, !!d->init, !!d->surfaceCaps, eligible);
    fg_log(details);
    Options opts = options();
    if (eligible) {
        ci.imageUsage |= transfers;
        unsigned limit = caps.maxImageCount && caps.maxImageCount < 8 ? caps.maxImageCount : 8;
        unsigned extra=4;
#ifndef DECKY_HYBRID
        // A FIFO batch can need two or three spare images before the game
        // presents its own. Keep the driver's maximum and the user's opt-out.
        if (opts.fifo && opts.multiplier>=3) extra=5;
#endif
        if (!opts.preserve && ci.minImageCount < limit) {
            unsigned room=limit-ci.minImageCount;
            ci.minImageCount+=room<extra?room:extra;
        }
        const VkSwapchainPresentModesCreateInfoEXT *modes =
            find_info(ci.pNext, VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODES_CREATE_INFO_EXT);
        if (opts.fifo && !modes) ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        else if (opts.fifo) for (unsigned j = 0; j < modes->presentModeCount; ++j)
            if (modes->pPresentModes[j] == VK_PRESENT_MODE_FIFO_KHR) ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    }
    int schedule=eligible && opts.target_fps && opts.fifo && timing_surface(d->relative_caps,d->physical,&ci);
    if (schedule) ci.flags|=0x200u;
    VkResult r = VK(d, CreateSwapchainKHR)(dev, &ci, a, out);
    if (eligible && !ci.oldSwapchain && (r == VK_ERROR_INITIALIZATION_FAILED || r == VK_ERROR_FORMAT_NOT_SUPPORTED)) {
        fg_log("Surface refused FG settings, retrying original swapchain");
        return VK(d, CreateSwapchainKHR)(dev, info, a, out);
    }
    if (r || !eligible) return r;
    pthread_mutex_lock(&render);
    if (ctx.owner == d && ctx.chain == ci.oldSwapchain) release();
    if (!ctx.owner && !prepare(d, *out, s, bgra)) {
        fg_log("Swapchain setup failed, passing through real frames");
        release();
    } else if (ctx.owner == d && ctx.chain == *out) {
        ctx.fifo = opts.fifo && ci.presentMode == VK_PRESENT_MODE_FIFO_KHR;
        ctx.timing = !!(info->flags & 0x200u);
        if (schedule) {
            ctx.relative=timing_domain(VK(d, GetSwapchainTimeDomainPropertiesEXT),dev,*out);
            if (ctx.relative.enabled) fg_log("Relative present timing enabled");
        }
        snprintf(details, sizeof details, "WSI mode=%d FIFO=%d images=%u", ci.presentMode, ctx.fifo, ctx.count);
        fg_log(details);

    }
    pthread_mutex_unlock(&render);
    return r;
}

static void DestroySwapchainKHR(VkDevice dev, VkSwapchainKHR chain, const VkAllocationCallbacks *a) {
    Device *d = lookupDevice(dev, 0);
    pthread_mutex_lock(&render);
    if (ctx.owner == d && ctx.chain == chain) release();
    pthread_mutex_unlock(&render);
    VK(d, DestroySwapchainKHR)(dev, chain, a);
}

// Wait on the game's semaphores exactly once, before reading the real frame.
// Fence only the staging copy. The upload can complete during presentation.
static VkResult transfer(Device *d, VkImage image, const VkPresentInfoKHR *input, uint32_t index, unsigned slot) {
    // An original reads a disjoint staging slot and signals its own
    // image semaphore. Retire both transfers before reusing either bank.
    int restore=!input && slot<ORIGINAL_SLOTS && ctx.restored && !ctx.restoring;
    // The readback has a dedicated command buffer. On the same queue the
    // ALL_COMMANDS -> TRANSFER execution barrier below orders its writes
    // after reads of a recycled original slot. Drain first across queues.
    int read=input && ctx.read_done && !ctx.reading;
    int chained=read && ctx.transfer_queue==ctx.queue;
    VkResult wait = restore || chained ? VK_SUCCESS : finish_copy(d);
    if (wait) return wait;
    VkCommandBuffer c = read ? ctx.read_cmd : restore ? ctx.restore_cmd : ctx.cmd;
    VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VkResult r = VK(d, ResetCommandBuffer)(c, 0);
    if (r) return r;
    if ((r = VK(d, BeginCommandBuffer)(c, &begin))) return r;
    VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .oldLayout = input ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = input ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstAccessMask = input ? VK_ACCESS_TRANSFER_READ_BIT : VK_ACCESS_TRANSFER_WRITE_BIT,
        .image = image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VK(d, CmdPipelineBarrier)(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, NULL, 0, NULL, 1, &b);
    VkBufferImageCopy region = {.bufferOffset = slot * ctx.bytes, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageExtent = {ctx.size.width, ctx.size.height, 1}};
    if (input) {
        VK(d, CmdCopyImageToBuffer)(c, image, b.newLayout, ctx.buffer, 1, &region);
        VkMemoryBarrier host = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT};
        VK(d, CmdPipelineBarrier)(c, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 1, &host, 0, NULL, 0, NULL);
    } else VK(d, CmdCopyBufferToImage)(c, ctx.buffer, image, b.newLayout, 1, &region);
    b.oldLayout = b.newLayout;
    b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    b.srcAccessMask = b.dstAccessMask;
    b.dstAccessMask = 0;
    VK(d, CmdPipelineBarrier)(c, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
        0, 0, NULL, 0, NULL, 1, &b);
    if ((r = VK(d, EndCommandBuffer)(c))) return r;
    VkPipelineStageFlags stages[32];
    VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &c};
    if (input) {
        submit.waitSemaphoreCount = input->waitSemaphoreCount;
        submit.pWaitSemaphores = input->pWaitSemaphores;
        submit.pWaitDstStageMask = stages;
        for (unsigned j = 0; j < submit.waitSemaphoreCount; ++j) stages[j] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    } else {
        stages[0] = VK_PIPELINE_STAGE_TRANSFER_BIT;
        // Original slots restore the previous frame to the game's own acquired
        // image. Its acquire was already synchronized by the readback.
        submit.signalSemaphoreCount = 1;
        submit.waitSemaphoreCount = slot >= ORIGINAL_SLOTS;
        submit.pWaitSemaphores = &ctx.acquired;
        submit.pWaitDstStageMask = stages;
        submit.pSignalSemaphores = &ctx.uploaded[index];
    }
    VkFence completion=read ? ctx.read_done : restore ? ctx.restored : ctx.copied;
    r = VK(d, QueueSubmit)(ctx.queue, 1, &submit, completion);
    if (r) return r;
    ctx.transfer_queue=ctx.queue;
    if (read) ctx.reading=1;
    else if (restore) ctx.restoring = 1;
    else ctx.pending = 1;
    if (!input) return VK_SUCCESS;
    uint64_t begin_wait=now_ns();
    r=finish_copy(d);
    ctx.input_wait_ns+=now_ns()-begin_wait;
    return r;
}

typedef struct {
    uint32_t index[4];
    LSFGVKPresentInfo tag[4];
    VkPresentTimingInfoEXT time;
    VkPresentTimingsInfoEXT times[4];
    VkSwapchainPresentModeInfoEXT mode;
    VkPresentModeKHR fifo;
    DisplaySlot original;
    unsigned sent;
} Batch;

static void mark_frame(Batch *batch, VkPresentInfoKHR *frame, const LSFGVKPresentQuery *query) {
    unsigned j = batch->sent;
    const LSFGVKMangoHudPresentQuery *hud = query ? query->mangohud_present_query : NULL;
    const void *chain = frame->pNext;
    if (ctx.timing && hud && hud->presentTimeCount && hud->pTimeDomainIds && hud->pPresentStages &&
        !find_info(chain, VK_STRUCTURE_TYPE_PRESENT_TIMINGS_INFO_EXT)) {
        batch->time = (VkPresentTimingInfoEXT){.sType = VK_STRUCTURE_TYPE_PRESENT_TIMING_INFO_EXT,
            .timeDomainId = hud->pTimeDomainIds[0], .presentStageQueries = hud->pPresentStages[0]};
        batch->times[j] = (VkPresentTimingsInfoEXT){VK_STRUCTURE_TYPE_PRESENT_TIMINGS_INFO_EXT,
            chain, 1, &batch->time};
        chain = &batch->times[j];
    }
    batch->index[j] = j;
    batch->tag[j] = (LSFGVKPresentInfo){LSFGVK_STRUCTURE_TYPE_PRESENT_INFO, chain, 1, &batch->index[j]};
    frame->pNext = &batch->tag[j];
}

static void set_rate(int rate, const char *reason) {
    ctx.rate = rate;
    ctx.sample_state = NULL;
    ctx.rates = (RateWindow){0};
    char line[144];
    if (ctx.target_fps)
        snprintf(line, sizeof line, "NPU adaptive %d FPS (limit %dx): %s", ctx.target_fps, rate, reason);
    else
        snprintf(line, sizeof line, "NPU %dx (requested %dx): %s", rate, ctx.target, reason);
    fg_log(line);
}

#ifndef DECKY_HYBRID
// Only automatic LSFG 3.1 launches have the standby host. Locked
// Tier 1 uses the hybrid library, locked Tier 2 has no standby.
static int can_switch(uint64_t now) {
    const char *socket=getenv("DECKY_FG_HYBRID_SOCKET");
    return socket && *socket && now>=ctx.budget.blocked_until;
}

static void switch_tier(int hybrid, uint64_t now, const char *reason) {
    if (ctx.running) { fg_async_stop(); fg_close(); }
    ctx.running=ctx.connected=0;
    ctx.fallback=hybrid;
    ctx.switch_pending=KEEP_TIER;
    fg_select_hybrid(hybrid);
    unsigned strikes=ctx.budget.strikes;
    if (hybrid && strikes<4) ++strikes;
    unsigned failed=hybrid ? ctx.budget.load : 0;
    if (hybrid) tier_fallback(&ctx.budget,now,0);
    if (ctx.budget.period) {
        char stats[192];
        snprintf(stats,sizeof stats,"Tier 2 estimate %.2f ms / %.2f ms, %u HVX, load %u%%, pressure=%d",
            ctx.budget.estimate/1e6,ctx.budget.period/1e6,ctx.hvx,ctx.budget.load/10,ctx.budget.pressure);
        fg_log(stats);
    }
    ctx.budget=(TierBudget){.failed_load=failed,.strikes=strikes,.short_returns=ctx.budget.short_returns,
                            .restored_at=hybrid ? 0 : now};
    if (hybrid && ctx.budget.short_returns>=2) {
        fg_log("Tier 2 unstable, holding Tier 1 until profile change or swapchain restart");
    } else if (hybrid) {
        unsigned seconds=tier_cooldown(strikes);
        ctx.budget.retry_after=now+seconds*1000000000ULL;
        if (ctx.maps.until>ctx.budget.retry_after) ctx.budget.retry_after=ctx.maps.until;
        char detail[112];
        if (ctx.maps.until==UINT64_MAX)
            snprintf(detail,sizeof detail,"Tier 2 map refused four times, holding Tier 1 until OFF or swapchain restart");
        else snprintf(detail,sizeof detail,"Tier 2 recovery cooldown %llu s (attempt %u)",
                      (unsigned long long)((ctx.budget.retry_after-now)/1000000000ULL),strikes);
        fg_log(detail);
    }
    // Allow the old host to release its session without waiting for
    // another full settings poll. fg_ready still gates the new worker.
    ctx.poll_at=ctx.retry_at=now+50000000ULL;
    ctx.pending_want=0;
    ctx.sample_state=NULL;
    ctx.rates=(RateWindow){0};
    ctx.rate=ctx.target;
    ctx.failures=0;
    ctx.display.next=ctx.display.waited=0;
    ctx.extended_sent=ctx.spare_retries=ctx.spare_saved=0;
    fg_log(reason);
}
#endif

// Keep the Vulkan swapchain alive while the host closes a failed session.
static void retry(const char *reason, uint64_t now) {
    fg_async_stop();
    fg_close();
    ctx.running = 0;
#ifndef DECKY_HYBRID
    if (ctx.fallback) {
        ctx.fallback = 0;
        ctx.budget=(TierBudget){.blocked_until=now+30000000000ULL};
        ctx.switch_pending=KEEP_TIER;
        fg_select_hybrid(0);
        fg_log("Tier 1 interrupted, retrying Tier 2");
    }
#endif
    if (ctx.failures < 5) ++ctx.failures;
    ctx.retry_at = now + (1000000000ULL << (ctx.failures - 1));
    set_rate(ctx.fixed ? ctx.target : 2, reason);
}

// Smooth short-term jitter and limit the influence of isolated stalls.
static uint64_t smooth_time(uint64_t mean, uint64_t sample) {
    if (!mean) return sample;
    if (sample > 2 * mean) sample = 2 * mean;
    return (15 * mean + sample) / 16;
}

static void adapt(uint64_t interval, uint64_t elapsed, unsigned want, unsigned sent, uint64_t now) {
    RateWindow *w = &ctx.rates;
    if (!w->start) {
        // The first answer after a rate change belongs to the old rate.
        w->start = w->stable_since = now;
        return;
    }
    unsigned i = w->slot;
    w->interval = smooth_time(w->interval, interval);
    if (want && sent == want && elapsed) w->cost = smooth_time(w->cost, elapsed / want);
    w->expected[i] += want;
    w->delivered[i] += sent;
    if (now - w->start < 1000000000ULL) return;

    if (w->delivered[i] * 100 < w->expected[i] * 95) w->stable_since = now;
    if (now - w->stable_since >= 2000000000ULL) ctx.failures = 0;
    if (w->filled < 3) ++w->filled;
    // When every full batch times out, a smaller batch can restore
    // adjacent pairs before the flow governor also rebuilds its history.
    int starved=ctx.target_fps && ctx.rate>2 && !w->delivered[i] &&
        w->expected[i]>=24 && w->busy[i]>=6 &&
        w->expected[i]*w->interval>=(ctx.rate-1)*800000000ULL;
    if (!ctx.fixed && (w->filled == 3 || starved)) {
        RateBackoff *current = &ctx.backoff[ctx.rate];
        if (now - w->stable_since >= 10000000000ULL)
            *current = (RateBackoff){0};
        unsigned expected = 0, delivered = 0;
        for (unsigned j = 0; j < 3; ++j) {
            expected += w->expected[j];
            delivered += w->delivered[j];
        }
#ifndef DECKY_HYBRID
        // Require repeated worker timeouts. Swapchain starvation alone
        // cannot be solved by changing the synthesis backend.
        if (!ctx.fallback && can_switch(now) &&
            expected >= 12 && delivered * 10 < expected * 7 &&
            w->busy[0] >= 2 && w->busy[1] >= 2 && w->busy[2] >= 2) {
            char detail[160];
            snprintf(detail,sizeof detail,"Tier 2 delivery low: %u/%u, busy %u/%u/%u",
                     delivered,expected,w->busy[0],w->busy[1],w->busy[2]);
            fg_log(detail);
            ctx.switch_pending = USE_HYBRID;
            return;
        }
#endif
        // Count each requested intermediate once, including partial batches.
        // A slow job that still delivered its frames carries no penalty.
        if (starved || (ctx.rate > 2 && (!ctx.target_fps || expected >= 24) && delivered * 10 < expected * 7)) {
            // A cheap lower rate can repeatedly overestimate the headroom
            // for a higher one. Back off only that step until it proves stable.
            static const unsigned delay[] = {10, 60, 120, 240};
            unsigned seconds = delay[current->drops];
            if (current->drops + 1 < sizeof delay / sizeof delay[0]) ++current->drops;
            current->retry_at = now + seconds * 1000000000ULL;
            char reason[112];
            snprintf(reason, sizeof reason, "%us delivery %u/%u, source interval %.2f ms, retry %dx in >=%us",
                     starved ? 1u : 3u, starved ? 0u : delivered, starved ? w->expected[i] : expected,
                     w->interval / 1e6, ctx.rate, seconds);
            if (ctx.target_fps) ctx.governor.last=0;
            set_rate(ctx.rate - 1, reason);
            return;
        }
        // Estimate the next cap from the observed cost per generated frame.
        // Leave 5% headroom relative to the actual source interval.
        uint64_t next_cost = w->cost * ctx.rate;
        if (ctx.rate < ctx.target && now - w->stable_since >= 10000000000ULL &&
            now >= ctx.backoff[ctx.rate + 1].retry_at &&
            w->cost && next_cost * 100 <= w->interval * 95) {
            set_rate(ctx.rate + 1, "stable delivery with time to spare");
            return;
        }
    }
    w->start = now;
    w->slot = (i + 1) % 3;
    w->expected[w->slot] = w->delivered[w->slot] = w->busy[w->slot] = 0;
}

static VkResult interpolate(Device *d, VkPresentInfoKHR *real, Batch *batch, const LSFGVKPresentQuery *query) {
    // Never write the previous original or the most recently accepted input.
    // On a timeout the latter stays pinned for as many frames as necessary.
    uint64_t now = now_ns();
    uint64_t interval = now - ctx.last_input;
    int reset = !ctx.last_input || interval > 200000000ULL;
    if (reset) ctx.cadence = (Cadence){0};
    // The answer returned by fg_exchange belongs to the preceding pair.
    // In adaptive mode its size can differ from the request we post now.
    unsigned expected = ctx.pending_want;
    unsigned want = ctx.rate - 1;
    if (ctx.target_fps) {
        DisplayClock *clock = &ctx.display;
        unsigned old = clock->fps;
        unsigned fps = display_begin(clock, ctx.target_fps, now, d->refresh,
                                     d->handle, ctx.chain, ctx.fifo, real->pNext);
        clock->relative=ctx.relative;
        if (ctx.timing || (query && query->mangohud_present_query)) clock->skip = 1;
        if (old && old != fps) {
            ctx.cadence = (Cadence){0};
            reset = 1;
        }
        int was_bypassed = ctx.cadence.bypass;
        want = reset ? 0 : plan_budget(&ctx.cadence, fps, ctx.rate, interval, now,
                                       clock->waited, clock->hz);
#ifndef DECKY_HYBRID
        if (reset || was_bypassed || ctx.cadence.bypass || (old && old!=fps))
            ctx.intervals=(TierIntervals){0};
        else if (!ctx.fallback)
            want=tier_limit_burst(&ctx.intervals,interval,fps,want,
                ctx.size.width*ctx.size.height,ctx.flow.width*ctx.flow.height,ctx.hvx);
#endif
        clock->waited = 0;
        if (reset || ctx.cadence.bypass || ctx.cadence.loop_ns * fps <= 1002500000ULL)
            clock->next = 0;
        unsigned capacity = display_capacity(clock, ctx.rate, now);
        if (expected >= capacity) expected = capacity - 1;
        if (ctx.cadence.bypass) {
            // Sustained native FPS: skip readback and DSP work. Leave gaps
            // in the sequence so the worker never joins non-adjacent inputs.
            ++ctx.serial;
            ctx.last_input = now;
            ctx.pending_want = 0;
            return VK_SUCCESS;
        }
        if (was_bypassed) reset = 1;
    }
    ctx.pending_want = want;
    unsigned previous = ctx.previous_slot, current = 0;
    while (current == previous || current == ctx.worker_slot) ++current;
    uint32_t original = real->pImageIndices[0];
    VkResult r = transfer(d, ctx.images[original], real, original, current);
    if (r) return r;
    ctx.readback_ns += now_ns() - now;
    ctx.previous_slot = current;
    real->waitSemaphoreCount = 0;
    real->pWaitSemaphores = NULL;
    unsigned char *base = ctx.mapped;
    uint64_t duration = 0;
    // Output banks alternate by frame ID, independently of input slots.
    // fg_exchange only returns results from the immediately preceding ID.
    unsigned bank = ++ctx.serial & 1;
    // At 2x use a single 5 ms allowance for the worker and first FIFO image.
    // Only borrow from acquisition after a successful, low-contention window.
    void fg_lend_fifo(int);
#ifdef DECKY_HYBRID
    int lend=ctx.fifo && expected==1 && want==1 && ctx.serial>3 && !ctx.unavailable &&
             ctx.completed && ctx.worker_ns/ctx.completed <= 35000000ULL &&
             now-ctx.last_input >= 20000000ULL && now-ctx.last_input < 50000000ULL;
#else
    // Tier 2 has no GPU synthesis. When the mean cost is close to the
    // source interval, a short scheduling delay can otherwise break the pair.
    uint64_t period=now-ctx.last_input;
    int lend=ctx.fifo && expected==1 && want==1 && ctx.serial>3 && !ctx.unavailable &&
             period>=13000000ULL && period<35000000ULL && ctx.completed &&
             ctx.worker_ns/ctx.completed <= period+3000000ULL;
#endif
    uint64_t wait_start=now_ns();
    fg_lend_fifo(lend);
    int generated = fg_exchange(base + ctx.bytes * current,
        base + ctx.bytes * (ORIGINAL_SLOTS + BATCH_SLOTS * bank),
        ctx.bgra, want, ctx.serial, &duration);
    uint64_t exchange=now_ns()-wait_start;
    ctx.exchange_ns+=exchange;
    if (exchange>ctx.exchange_max) ctx.exchange_max=exchange;
    if (generated >= 0) {
        ctx.worker_slot = current;
        if (duration) { ctx.worker_ns += duration; ++ctx.completed; }
    }
#ifndef DECKY_HYBRID
    // The worker can promote a queued 2x input while we read back the
    // next frame. Protect both possible inputs until the next exchange.
    if (generated == -3) {
        ctx.worker_slot = previous;
        generated = -2;
    }
#endif
    int worker_busy=generated == -2;
    if (worker_busy) {
        ++ctx.late;
        if (expected) ++ctx.rates.busy[ctx.rates.slot];
    }
#ifndef DECKY_HYBRID
    if (!ctx.fallback && generated>0) ctx.maps.timeouts=0;
    if (generated==FG_MAP_REFUSED || generated==FG_MAP_TIMEOUT) {
        const char *why=generated==FG_MAP_REFUSED ? "Tier 2 DMA-BUF map refused" : "Tier 2 DMA-BUF map timeout";
        if (!ctx.fallback && can_switch(now)) {
            tier_map_failure(&ctx.maps,generated,now);
            // This is a mapping problem, not evidence of excessive DSP load.
            ctx.budget.restored_at=0;
            ctx.budget.load=0;
            switch_tier(1,now,why);
        } else retry(why,now);
        return VK_SUCCESS;
    }
#endif
    if (generated == -1) {
        if (ctx.mib==8) ctx.shared_only=1;
#ifndef DECKY_HYBRID
        if (!ctx.fallback && can_switch(now)) {
            tier_fallback(&ctx.budget,now,1);
            switch_tier(1,now_ns(),"DSP failure, switching to Tier 1");
            return VK_SUCCESS;
        }
#endif
        retry("DSP failure, retry scheduled", now_ns());
        return VK_SUCCESS;
    }
    ctx.last_input = now;
    if (reset) {
        ctx.rates = (RateWindow){0};
        ctx.window_start = now;
        ctx.exchange_ns=ctx.exchange_max=0;
        ctx.input_wait_ns = ctx.readback_ns = ctx.worker_ns = ctx.completed = 0;
        ctx.inputs = ctx.outputs = ctx.late = ctx.unavailable = 0;
        ctx.unpaired = 1;
#ifndef DECKY_HYBRID
        ctx.extended_sent=ctx.spare_retries=ctx.spare_saved=0;
#endif
        return VK_SUCCESS;
    }
    if (ctx.unpaired) {
        generated = 0;
        ctx.unpaired = 0;
    }
    if (generated < 0 || generated >= ctx.rate || (unsigned)generated > expected) generated = 0;
#ifndef DECKY_HYBRID
    uint64_t remaining=ctx.fifo && generated>1 ? 2000000ULL : 0;
#endif
    for (int j = 0; j < generated; ++j) {
        // The previous upload must finish before writing the same staging memory.
        if ((r = finish_copy(d))) return r;
        uint32_t index;
        // The first acquisition can use the full FIFO allowance. Later
        // timestamps try a nonblocking acquisition before using any balance.
        uint64_t grace = ctx.fifo && !j ? 2000000ULL : 0;
        if (lend && grace) {
            uint64_t used=now_ns()-wait_start;
            if (used>3000000ULL) grace=used>=5000000ULL?0:5000000ULL-used;
        }
#ifndef DECKY_HYBRID
        uint64_t start=remaining?now_ns():0;
        int retried=0;
#endif
        r = VK(d, AcquireNextImageKHR)(d->handle, ctx.chain, grace, ctx.acquired, VK_NULL_HANDLE, &index);
#ifndef DECKY_HYBRID
        if (remaining) {
            uint64_t before=remaining, spent=now_ns()-start;
            remaining=spent<remaining?remaining-spent:0;
            if (j && remaining && (r==VK_NOT_READY || r==VK_TIMEOUT)) {
                // An unsuccessful acquire leaves its semaphore unsignaled.
                retried=1;
                ++ctx.spare_retries;
                r=VK(d, AcquireNextImageKHR)(d->handle,ctx.chain,remaining,ctx.acquired,VK_NULL_HANDLE,&index);
                spent=now_ns()-start;
                remaining=spent<before?before-spent:0;
            }
        }
#endif
        if (r == VK_NOT_READY || r == VK_TIMEOUT) {
            if (++ctx.unavailable % 100 == 1) fg_log("No spare image, skipping remaining frames");
            break;
        }
        if (r < 0) return r;
        unsigned slot = ORIGINAL_SLOTS + (bank ^ 1) * BATCH_SLOTS + j;
        if ((r = transfer(d, ctx.images[index], NULL, index, slot))) return r;
        VkPresentInfoKHR mid = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .swapchainCount = 1,
            .pSwapchains = &ctx.chain, .pImageIndices = &index, .waitSemaphoreCount = 1,
            .pWaitSemaphores = &ctx.uploaded[index]};
        mark_frame(batch, &mid, query);
        DisplaySlot timing_slot = {0};
        if (ctx.target_fps) display_schedule(&ctx.display, &timing_slot, &mid, now_ns(), 1);
        r = VK(d, QueuePresentKHR)(ctx.queue, &mid);
        if (r < 0) return r;
#ifndef DECKY_HYBRID
        if (retried) ++ctx.spare_saved;
        if (lend && grace<2000000ULL) ++ctx.extended_sent;
#endif
        ++batch->sent;
    }
    // Always present the application's own image with its original ID,
    // fences and timing metadata, even when inference missed the deadline.
    if ((r = transfer(d, ctx.images[original], NULL, original, previous))) return r;
    real->waitSemaphoreCount = 1;
    real->pWaitSemaphores = &ctx.uploaded[original];
    if (batch->sent) mark_frame(batch, real, query);
    if (expected && !batch->sent && ++ctx.missed % 100 == 0) fg_log("100 more batches missed");
    if (!ctx.window_start) ctx.window_start = now;
    ++ctx.inputs;
    ctx.outputs += batch->sent + 1;
    if (ctx.inputs == 120) {
        double seconds = (now - ctx.window_start) / 1e9;
        char stats[384];
        snprintf(stats, sizeof stats, "paired window: %.1f source fps, %.1f submitted fps, %u DSP busy, %u spare misses, "
                 "avg readback %.2f ms, avg worker %.2f ms, input fence %.2f ms, exchange avg/max %.3f/%.3f ms",
                 ctx.inputs / seconds, ctx.outputs / seconds, ctx.late, ctx.unavailable,
                 ctx.readback_ns / 1e6 / ctx.inputs, ctx.completed ? ctx.worker_ns / 1e6 / ctx.completed : 0.,
                 ctx.input_wait_ns / 1e6 / ctx.inputs,ctx.exchange_ns/1e6/ctx.inputs,ctx.exchange_max/1e6);
#ifndef DECKY_HYBRID
        size_t used=strlen(stats);
        snprintf(stats+used,sizeof stats-used,", %u submitted after 3ms, spare retries %u/%u submitted",
                 ctx.extended_sent,ctx.spare_saved,ctx.spare_retries);
        ctx.extended_sent=ctx.spare_retries=ctx.spare_saved=0;
#endif
        fg_log(stats);
        ctx.exchange_ns=ctx.exchange_max=0;
        ctx.input_wait_ns = ctx.readback_ns = ctx.worker_ns = ctx.completed = 0;
        ctx.inputs = ctx.outputs = ctx.late = ctx.unavailable = 0;
        ctx.window_start = now;
    }
    if (ctx.target_fps && ctx.configured_percent) {
        ctx.governor.track_delivery=1;
        ctx.governor.delivered+=batch->sent;
        flow_budget(&ctx.governor,ctx.configured_percent,ctx.display.fps,now,expected,
                    worker_busy ? expected : 0);
    }
#ifndef DECKY_HYBRID
    if (ctx.serial>3 && can_switch(now)) {
        ctx.budget.threads=ctx.hvx;
        if (!ctx.target_fps && now>=ctx.display.poll_at)
            display_begin(&ctx.display,0,now,d->refresh,d->handle,ctx.chain,ctx.fifo,real->pNext);
        unsigned hz=ctx.target_fps ? ctx.display.fps : (ctx.display.hz ? ctx.display.hz : 60);
        if (ctx.budget.hz!=hz) {
            ctx.budget.last=ctx.budget.stable=ctx.budget.elapsed=0;
            ctx.budget.frames=ctx.budget.batches=ctx.budget.extras=ctx.budget.late=0;
            ctx.budget.hz=hz;
            if (ctx.switch_pending==USE_DSP) ctx.switch_pending=KEEP_TIER;
        }
        if (!ctx.switch_pending)
            ctx.switch_pending=tier_sample(&ctx.budget,ctx.fallback,
                ctx.size.width*ctx.size.height,ctx.flow.width*ctx.flow.height,
                now,interval,expected,worker_busy);
        if (ctx.switch_pending==USE_DSP &&
            ((ctx.governor.scale && ctx.governor.scale!=ctx.pending_percent) ||
             now<ctx.resize_at || now<ctx.maps.until)) {
            ctx.switch_pending=KEEP_TIER;
            ctx.budget.stable=0;
        }
        // Do not lower the multiplier at the same time as a backend change.
        if (ctx.switch_pending) return VK_SUCCESS;
    }
#endif
    if (ctx.serial > 3) adapt(interval, duration, expected, batch->sent, now);
    return VK_SUCCESS;
}

static int active(void) {
    uint64_t now = now_ns();
    if (now >= ctx.poll_at) {
        ctx.poll_at = now + 200000000;
        Options opts = options();
        int requested = opts.multiplier;
        if (requested != ctx.target || opts.fixed != ctx.fixed || opts.target_fps != ctx.target_fps) {
            memset(ctx.backoff, 0, sizeof ctx.backoff);
            if (ctx.cadence.bypass) ctx.last_input = 0;
            ctx.cadence = (Cadence){0};
            ctx.pending_want = 0;
            ctx.display = (DisplayClock){0};
            ctx.governor=(FlowGovernor){0};
#ifndef DECKY_HYBRID
            ctx.switch_pending=KEEP_TIER;
            ctx.budget=(TierBudget){.retry_after=ctx.budget.retry_after,
                .blocked_until=ctx.budget.blocked_until,.strikes=ctx.budget.strikes};
#endif
            ctx.target_fps = opts.target_fps;
            ctx.fixed = opts.fixed;
            ctx.target = requested;
            ctx.failures = 0;
            ctx.retry_at = 0;
            if (requested >= 2) set_rate(requested, ctx.fixed ? "fixed profile" : "automatic profile");
            else {
                if (ctx.running) { fg_async_stop(); fg_close(); }
                ctx.running = 0;
                ctx.shared_only=ctx.fallback31=0;
                fg_log("Multiplier OFF: NPU released, original frames only");
            }
        }
#ifndef DECKY_HYBRID
        if (ctx.target<2) {
            ctx.switch_pending=KEEP_TIER;
            ctx.budget=(TierBudget){0};
            ctx.maps=(TierMaps){0};
            if (ctx.fallback) { ctx.fallback=0; fg_select_hybrid(0); }
        } else if (ctx.switch_pending && can_switch(now)) {
            int hybrid=ctx.switch_pending==USE_HYBRID;
            switch_tier(hybrid,now,hybrid ? "Tier 2 budget exceeded, switching to Tier 1" :
                                         "Stable headroom, restoring Tier 2");
        }
#endif
        if (ctx.target < 2) return 0;
        // Opening a different flow size rebuilds the motion history. Keep
        // presenting with the old size while the slider is moving.
        if (ctx.configured_percent!=opts.flow_percent) ctx.governor=(FlowGovernor){0};
        ctx.configured_percent=opts.flow_percent;
        if (ctx.target_fps && ctx.governor.scale) opts.flow_percent=ctx.governor.scale;
        if (opts.flow_percent != ctx.pending_percent) {
            ctx.pending_percent = opts.flow_percent;
            ctx.resize_at = now + 500000000ULL;
        }
        unsigned faults=ctx.fault_count;
        int sharing=upscaler_requested() || enabled("DECKY_FG_SHARED");
        int conflict=vela_conflict(&faults,&sharing);
        // A late upscaler takes priority. Avoid oscillation if it goes idle.
        if (sharing) ctx.shared_only=1;
        const char *cap=getenv("DECKY_FG_VTCM"), *hvx=getenv("DECKY_FG_HVX");
        unsigned mib=!ctx.shared_only && cap && !strcmp(cap,"8") ? 8 : 4;
        int workers=hvx && hvx[0]>='1' && hvx[0]<='6' && !hvx[1] ? hvx[0]-'0' : 4;
        int l4=requested_l4() && !ctx.fallback31;
        VkExtent2D flow=flow_extent(ctx.size,opts.flow_percent,l4,mib,workers);
        if (ctx.running && (ctx.mib!=mib || (now>=ctx.resize_at &&
            (ctx.flow.width!=flow.width || ctx.flow.height!=flow.height)))) {
            fg_async_stop();
            fg_close();
            ctx.running = 0;
            ctx.failures = 0;
            ctx.retry_at = 0;
            ctx.sample_state = NULL;
#ifndef DECKY_HYBRID
            // A resize invalidates both the measured cost and the stable
            // demand window. Avoid reconnecting twice in a short scene.
            uint64_t retry=ctx.budget.retry_after;
            if (ctx.fallback && retry<now+5000000000ULL) retry=now+5000000000ULL;
            ctx.budget=(TierBudget){.retry_after=retry,.strikes=ctx.budget.strikes,
                                    .blocked_until=ctx.budget.blocked_until,
                                    .short_returns=ctx.budget.short_returns,.restored_at=ctx.budget.restored_at,
                                    .failed_load=ctx.budget.failed_load};
#endif
            ctx.rates=(RateWindow){0};
            fg_log("Flow scale changed, restarting NPU session");
        }
        int trouble = ctx.observed && faults > ctx.fault_count;
        ctx.observed = 1;
        ctx.fault_count = faults;
        if (conflict || trouble) {
            if (ctx.running) retry("yielding to other NPU work", now);
            return 0;
        }
        if (!flow.width || !flow.height) return 0;
        if (!ctx.running && now >= ctx.retry_at) {
            ctx.mib=mib;
            fg_resources(mib,l4);
            char desc[160];
            snprintf(desc,sizeof desc,"LSFG %s flow %ux%u for %ux%u, %u MiB cap, %d HVX available",
                l4 ? "4" : "3.1",flow.width,flow.height,ctx.size.width,ctx.size.height,mib,workers);
            fg_log(desc);
#ifndef DECKY_HYBRID
            if (ctx.fallback)
#endif
            {
            void hybrid_buffer(void *, int);
            int fd=-1;
            if (ctx.exported) {
                VkMemoryGetFdInfoKHR info={.sType=VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR,
                    .memory=ctx.memory,.handleType=VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
                if (VK(ctx.owner, GetMemoryFdKHR)(ctx.owner->handle,&info,&fd)) fd=-1;
            }
            hybrid_buffer(ctx.mapped,fd);
            }
            if (!fg_open(ctx.size.width, ctx.size.height, flow.width, flow.height) ||
                !fg_async_start(ctx.size.width, ctx.size.height)) {
                retry("buffer setup failed, retry scheduled", now);
                return 0;
            }
            ctx.flow = flow;
            ctx.applied_percent = (flow.width*100u + ctx.size.width/2)/ctx.size.width;
            ctx.pending_want = 0;
            ctx.cadence=(Cadence){0};
            ctx.connected = 0;
            ctx.serial = ctx.last_input = ctx.window_start = 0;
            ctx.previous_slot = ctx.worker_slot = 0;
            ctx.inputs = ctx.outputs = ctx.late = ctx.unavailable = 0;
            ctx.exchange_ns=ctx.exchange_max=0;
            ctx.running = 1;
#ifdef DECKY_HYBRID
            fg_log(l4 ? "NPU session starting: LSFG 4 Tier 1" : "NPU session starting: LSFG 3.1 Tier 1");
#else
            fg_log(ctx.fallback ? "NPU session starting: LSFG 3.1 Tier 1" : "NPU session starting: LSFG 3.1 Tier 2");
#endif
        }
    }
    if (ctx.running && ctx.connected) return 1;
    int ready = ctx.running ? fg_ready() : 0;
    if (ready > 0) {
#ifndef DECKY_HYBRID
        if (!ctx.fallback) ctx.hvx=fg_hvx_threads();
#endif
        ctx.connected = 1;
    }
    if (ready < 0) {
        if (ctx.mib==8) {
            ctx.shared_only=1;
            fg_log("Dedicated startup failed, retrying with shared VTCM");
        } else if (ctx.exported) {
            ctx.exported=0; // try sealed memfd before giving up on this model
        } else if (requested_l4() && !ctx.fallback31 && getenv("DECKY_FG_DLL31") &&
                   !access(getenv("DECKY_FG_DLL31"),R_OK)) {
            ctx.fallback31=1;
            fg_log("LSFG 4 initialization failed, trying Tier 1 LSFG 3.1");
        }
        retry("host unavailable, retry scheduled", now);
        return 0;
    }
    return ready;
}

static VkResult QueuePresentKHR(VkQueue q, const VkPresentInfoKHR *info) {
    Device *d = lookupDevice(q, 0);
    VkPresentInfoKHR real = *info;
    VkResult r = VK_SUCCESS;
    pthread_mutex_lock(&render);
    Batch metadata = {0};
    int tracked = 0;
    const LSFGVKPresentQuery *query = find_info(info->pNext, LSFGVK_STRUCTURE_TYPE_PRESENT_QUERY);
    uint32_t *count = query && query->presentCount && info->swapchainCount == 1 ? query->pPresents : NULL;
    if (count) *count = 1;
    if (ctx.owner == d && info->swapchainCount == 1 && info->waitSemaphoreCount <= 32
        && info->pSwapchains[0] == ctx.chain && info->pImageIndices[0] < ctx.count) {
        // vkd3d may present on a nonzero queue in the graphics family.
        // Only submit to the queue the caller has externally synchronized.
        uint32_t k = 0;
        while (k < d->queue_count && q != d->queues[k]) ++k;
        if (k == d->queue_count) {
            if (!ctx.warned_queue++) fg_log("Present queue outside graphics family, skipping interpolation");
            pthread_mutex_unlock(&render);
            return VK(d, QueuePresentKHR)(q, &real);
        }
        tracked = 1;
        ctx.queue = q;
        int ready = active();
        if (ready > 0) {
            // Never write to the application's const pNext chain.
            const VkSwapchainPresentModeInfoEXT *mode =
                find_info(real.pNext, VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_EXT);
            if (ctx.fifo && mode && mode == real.pNext && mode->swapchainCount == 1) {
                metadata.mode = *mode;
                metadata.fifo = VK_PRESENT_MODE_FIFO_KHR;
                metadata.mode.pPresentModes = &metadata.fifo;
                real.pNext = &metadata.mode;
            }
            r = interpolate(d, &real, &metadata, query);
            if (r >= 0 && ctx.target_fps && ctx.running)
                display_schedule(&ctx.display, &metadata.original, &real, now_ns(), metadata.sent != 0);
        }
    }
    pthread_mutex_unlock(&render);
    if (r < 0) {
        if (info->pResults) info->pResults[0] = r;
        return r;
    }
    r = VK(d, QueuePresentKHR)(q, &real);
    if (tracked && r >= 0) {
        if (metadata.sent && count) *count = 1 + metadata.sent;
        pthread_mutex_lock(&render);
        if (ctx.owner == d && ctx.chain == info->pSwapchains[0]) {
            sample_present(metadata.sent);
            ctx.presented += metadata.sent;
            if (metadata.sent && (ctx.presented <= 12 || ctx.presented % 100 < metadata.sent)) {
                char line[160];
                snprintf(line, sizeof line, "presented %u interpolated frames; last batch %ux, target %dx, missed=%u",
                         ctx.presented, metadata.sent + 1, ctx.target, ctx.missed);
                fg_log(line);
            }
        }
        pthread_mutex_unlock(&render);
    }
    return r;
}

#define MATCH(fn) if (!strcmp(name, "vk" #fn)) return (PFN_vkVoidFunction)fn
static PFN_vkVoidFunction device_hook(const char *name) {
    MATCH(DestroyDevice);
    MATCH(CreateSwapchainKHR);
    MATCH(DestroySwapchainKHR);
    MATCH(QueuePresentKHR);
    return NULL;
}

static PFN_vkVoidFunction GetDeviceProcAddr(VkDevice dev, const char *name) {
    MATCH(GetDeviceProcAddr);
    if (!dev) return NULL;
    Device *d = lookupDevice(dev, 0);
    if (!d) return NULL;
    PFN_vkVoidFunction next = d->next(dev, name), hook = device_hook(name);
    return next && hook ? hook : next;
}

static PFN_vkVoidFunction GetInstanceProcAddr(VkInstance instance, const char *name) {
    MATCH(GetInstanceProcAddr);
    MATCH(GetDeviceProcAddr);
    MATCH(CreateInstance);
    // Vela resolves the next device constructor with a null instance.
    MATCH(CreateDevice);
    if (!instance) return NULL;
    MATCH(DestroyInstance);
    Instance *i = lookupInstance(instance, 0);
    if (!i) return NULL;
    PFN_vkVoidFunction next = i->next(instance, name), hook = device_hook(name);
    return next && hook ? hook : next;
}

__attribute__((visibility("default")))
VkResult vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface *v) {
    if (v->loaderLayerInterfaceVersion < 2) return VK_ERROR_INITIALIZATION_FAILED;
    v->loaderLayerInterfaceVersion = 2;
    v->pfnGetInstanceProcAddr = GetInstanceProcAddr;
    v->pfnGetDeviceProcAddr = GetDeviceProcAddr;
    v->pfnGetPhysicalDeviceProcAddr = NULL;
    return VK_SUCCESS;
}
