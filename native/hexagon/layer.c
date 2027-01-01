// SPDX-License-Identifier: GPL-3.0-or-later
// Linux WSI adapter for lsfg-hexagon Tier 2. One foreground swapchain per process.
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
#ifndef VK_EXT_present_timing
typedef VkFlags VkPresentStageFlagsEXT;
typedef struct {
    VkStructureType sType;
    const void *pNext;
    VkFlags flags;
    uint64_t targetTime, timeDomainId;
    VkFlags presentStageQueries, targetTimeDomainPresentStage;
} VkPresentTimingInfoEXT;
typedef struct {
    VkStructureType sType;
    const void *pNext;
    uint32_t swapchainCount;
    const VkPresentTimingInfoEXT *pTimingInfos;
} VkPresentTimingsInfoEXT;
#define VK_STRUCTURE_TYPE_PRESENT_TIMING_INFO_EXT ((VkStructureType)1000208004)
#define VK_STRUCTURE_TYPE_PRESENT_TIMINGS_INFO_EXT ((VkStructureType)1000208003)
#endif
#include "lsfg_api.h"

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
typedef struct { int fifo, preserve; } Options;

static int read_profile(const char *path, const char *app, Options *opts) {
    if (!path || !app || !*app) return 2; // standalone Vulkan tests
    if (strlen(app) > 20 || strspn(app, "0123456789") != strlen(app)) return 0;
    FILE *f = fopen(path, "re");
    if (!f) return 0;
    char key[24], *line = NULL;
    size_t capacity = 0;
    snprintf(key, sizeof key, "\"%s\"", app);
    int match = 0, mult = 0;
    while (getline(&line, &capacity, f) >= 0) {
        if (line[0] == '[' && match) break;
        if (!strncmp(line, "active_in = [", 13)) match = strstr(line, key) != NULL;
        if (!match) continue;
        if (sscanf(line, "multiplier = %d", &mult) == 1 && !opts) break;
        if (opts && strstr(line, "override_present_mode = false") == line) opts->fifo = 0;
        if (opts && strstr(line, "preserve_swapchain_image_count = true") == line) opts->preserve = 1;
    }
    free(line);
    fclose(f);
    return mult > 4 ? 4 : mult;
}

static int profile_multiplier(const char *path, const char *app) {
    return read_profile(path, app, NULL);
}

static Options options(void) {
    Options opts = {.fifo = 1};
    read_profile(getenv("LSFGVK_CONFIG"), getenv("SteamAppId"), &opts);
    return opts;
}

int fg_open(unsigned, unsigned);
int fg_ready(void);
int fg_async_start(unsigned, unsigned);
void fg_async_stop(void);
int fg_exchange(const void *, void *, int, int, uint64_t, uint64_t *);
void fg_close(void);
void fg_log(const char *);

typedef struct Instance {
    VkInstance handle;
    PFN_vkGetInstanceProcAddr next;
    struct Instance *link;
} Instance;

typedef struct Device {
    VkDevice handle;
    PFN_vkGetDeviceProcAddr next;
    PFN_vkSetDeviceLoaderData init;
    VkPhysicalDeviceMemoryProperties memory;
    VkPhysicalDevice physical;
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
    VkResult r = ((PFN_vkCreateInstance)next(NULL, "vkCreateInstance"))(&local, a, out);
    if (r) { free(i); return r; }
    pthread_mutex_lock(&registry);
    *i = (Instance){*out, next, instances};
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
    VkResult r = create(phy, info, a, out);
    if (r) { free(d); return r; }
    d->handle = *out;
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

static struct {
    Device *owner;
    VkSwapchainKHR chain;
    VkQueue queue;
    VkExtent2D size;
    int bgra;
    VkImage images[32];
    uint32_t count;
    VkCommandPool pool;
    VkCommandBuffer cmd;
    VkFence copied;
    VkSemaphore acquired, uploaded[32];
    int pending, fifo, timing;
    VkBuffer buffer;
    VkDeviceMemory memory;
    void *mapped;
    int running;
    uint64_t poll_at, retry_at, raise_at;
    unsigned failures, healthy, pressure, fault_count;
    int target, rate, observed;
    uint64_t serial, last_input;
    VkDeviceSize bytes;
    unsigned missed, unpaired, late;
    uint64_t window_start;
    unsigned inputs, outputs;
    int connected;
    unsigned presented;
    unsigned unavailable;
    int warned_queue;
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
        int written=dprintf(fd,"{\"state\":\"%s\",\"model\":\"%s\",\"pid\":%d,\"time_ns\":%llu,"
            "\"target\":%d,\"rate\":%d,\"inputs\":%u,\"generated\":%u,\"elapsed_ms\":%u}\n",
            state,model,(int)getpid(),(unsigned long long)now,ctx.target,ctx.rate,
            ctx.sample_input,ctx.sample_generated,(unsigned)(seconds*1000));
        if (close(fd) || written<=0 || renameat(dir,tmp,dir,file)) unlinkat(dir,tmp,0);
    }
    close(dir);
}

static void sample_present(unsigned sent) {
    uint64_t now=now_ns();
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
    ctx.sample_start=now;
    ctx.sample_input=ctx.sample_generated=0;
}

static VkResult finish_copy(Device *d) {
    if (!ctx.pending) return VK_SUCCESS;
    VkResult r = VK(d, WaitForFences)(d->handle, 1, &ctx.copied, VK_TRUE, UINT64_MAX);
    if (r) return r;
    ctx.pending = 0;
    return VK(d, ResetFences)(d->handle, 1, &ctx.copied);
}

static void release(void) {
    Device *d = ctx.owner;
    if (!d) return;
    if (ctx.sample_state) publish_status("idle",now_ns(),0);
    finish_copy(d);
    fg_async_stop();
    fg_close();
    VkDevice dev = d->handle;
    if (ctx.mapped) VK(d, UnmapMemory)(dev, ctx.memory);
    VK(d, DestroyBuffer)(dev, ctx.buffer, NULL);
    VK(d, FreeMemory)(dev, ctx.memory, NULL);
    VK(d, DestroyCommandPool)(dev, ctx.pool, NULL);
    VK(d, DestroyFence)(dev, ctx.copied, NULL);
    VK(d, DestroySemaphore)(dev, ctx.acquired, NULL);
    for (unsigned j = 0; j < 32; ++j)
        if (ctx.uploaded[j]) VK(d, DestroySemaphore)(dev, ctx.uploaded[j], NULL);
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

static int vela_conflict(unsigned *faults) {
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
    return clients > (unsigned)(enabled("VELA_NPU") || enabled("VELA_NPUSR"));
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
    VkSemaphoreCreateInfo sem = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    if (VK(d, CreateSemaphore)(dev, &sem, NULL, &ctx.acquired)) return 0;
    // Reacquiring the same image orders reuse after its previous present.
    for (unsigned j = 0; j < ctx.count; ++j)
        if (VK(d, CreateSemaphore)(dev, &sem, NULL, &ctx.uploaded[j])) return 0;
    VkBufferCreateInfo buf = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = 8 * ctx.bytes, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    if (VK(d, CreateBuffer)(dev, &buf, NULL, &ctx.buffer)) return 0;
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
        return !VK(d, AllocateMemory)(dev, &alloc, NULL, &ctx.memory)
            && !VK(d, BindBufferMemory)(dev, ctx.buffer, ctx.memory, 0)
            && !VK(d, MapMemory)(dev, ctx.memory, 0, req.size, 0, &ctx.mapped);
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
    if (vela_conflict(NULL)) {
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
        if (!opts.preserve && ci.minImageCount < limit)
            ci.minImageCount += limit - ci.minImageCount >= 4 ? 4 : limit - ci.minImageCount;
        const VkSwapchainPresentModesCreateInfoEXT *modes =
            find_info(ci.pNext, VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODES_CREATE_INFO_EXT);
        if (opts.fifo && !modes) ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        else if (opts.fifo) for (unsigned j = 0; j < modes->presentModeCount; ++j)
            if (modes->pPresentModes[j] == VK_PRESENT_MODE_FIFO_KHR) ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    }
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
        ctx.timing = !!(ci.flags & 0x200u);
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
    VkResult wait = finish_copy(d);
    if (wait) return wait;
    VkCommandBuffer c = ctx.cmd;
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
        // Slots 0/1 restore the previous original to the game's own acquired
        // image. Its acquire was already synchronized by the readback.
        submit.signalSemaphoreCount = 1;
        submit.waitSemaphoreCount = slot >= 2;
        submit.pWaitSemaphores = &ctx.acquired;
        submit.pWaitDstStageMask = stages;
        submit.pSignalSemaphores = &ctx.uploaded[index];
    }
    r = VK(d, QueueSubmit)(ctx.queue, 1, &submit, ctx.copied);
    if (r) return r;
    ctx.pending = 1;
    return input ? finish_copy(d) : VK_SUCCESS;
}

typedef struct {
    uint32_t index[4];
    LSFGVKPresentInfo tag[4];
    VkPresentTimingInfoEXT time;
    VkPresentTimingsInfoEXT times[4];
    VkSwapchainPresentModeInfoEXT mode;
    VkPresentModeKHR fifo;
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

static void set_rate(int rate, const char *reason, uint64_t now) {
    ctx.rate = rate;
    ctx.sample_state = NULL;
    ctx.pressure = ctx.healthy = 0;
    ctx.raise_at = now + 10000000000ULL;
    char line[144];
    snprintf(line, sizeof line, "NPU %dx (requested %dx): %s", rate, ctx.target, reason);
    fg_log(line);
}

// Keep the Vulkan swapchain alive while the host closes a failed session.
static void retry(const char *reason, uint64_t now) {
    fg_async_stop();
    fg_close();
    ctx.running = 0;
    if (ctx.failures < 5) ++ctx.failures;
    ctx.retry_at = now + (1000000000ULL << (ctx.failures - 1));
    set_rate(2, reason, now);
}

static void adapt(uint64_t elapsed, int shortfall, uint64_t now) {
    // Target a 30 Hz source while sharing. Ignore isolated scheduling spikes.
    int shared = enabled("VELA_NPU") || enabled("VELA_NPUSR");
    uint64_t budget = shared ? 33333333ULL : 50000000ULL;
    if (shortfall || elapsed > budget) {
        ctx.healthy = 0;
        ctx.pressure += shortfall ? 3 : 1;
        if (ctx.pressure >= 12 && ctx.rate > 2)
            set_rate(ctx.rate - 1, shortfall ? "missed output deadline" : "generation over budget", now);
        if (ctx.pressure > 12) ctx.pressure = 12;
    } else {
        if (ctx.pressure) --ctx.pressure;
        if (++ctx.healthy >= 60) {
            ctx.failures = 0;
            if (ctx.rate < ctx.target && now >= ctx.raise_at && elapsed < budget * 4 / 5)
                set_rate(ctx.rate + 1, "load recovered", now);
        }
    }
}

static VkResult interpolate(Device *d, VkPresentInfoKHR *real, Batch *batch, const LSFGVKPresentQuery *query) {
    // Cache pixels, never a swapchain image or the application's pNext.
    // Slots 0/1 alternate originals. Slots 2..4 and 5..7 alternate batches.
    uint64_t now = now_ns();
    unsigned current = ++ctx.serial & 1, previous = current ^ 1;
    uint32_t original = real->pImageIndices[0];
    VkResult r = transfer(d, ctx.images[original], real, original, current);
    if (r) return r;
    real->waitSemaphoreCount = 0;
    real->pWaitSemaphores = NULL;
    unsigned char *base = ctx.mapped;
    uint64_t duration = 0;
    int generated = fg_exchange(base + ctx.bytes * current,
        base + ctx.bytes * (2 + 3 * current), ctx.bgra, ctx.rate - 1, ctx.serial, &duration);
    if (generated == -2) ++ctx.late;
    if (generated == -1) {
        retry("DSP failure, retry scheduled", now_ns());
        return VK_SUCCESS;
    }
    int reset = !ctx.last_input || now - ctx.last_input > 200000000ULL;
    ctx.last_input = now;
    if (reset) {
        ctx.window_start = now;
        ctx.inputs = ctx.outputs = ctx.late = ctx.unavailable = 0;
        ctx.unpaired = 1;
        return VK_SUCCESS;
    }
    if (ctx.unpaired) {
        generated = 0;
        ctx.unpaired = 0;
    }
    if (generated < 0 || generated >= ctx.rate) generated = 0;
    for (int j = 0; j < generated; ++j) {
        // The previous upload must finish before writing the same staging memory.
        if ((r = finish_copy(d))) return r;
        uint32_t index;
        // Allow a small margin for a FIFO image retiring near vblank.
        // Bound the whole batch to one wait, including at 3x/4x.
        uint64_t grace = ctx.fifo && !j ? 2000000ULL : 0;
        r = VK(d, AcquireNextImageKHR)(d->handle, ctx.chain, grace, ctx.acquired, VK_NULL_HANDLE, &index);
        if (r == VK_NOT_READY || r == VK_TIMEOUT) {
            if (++ctx.unavailable % 100 == 1) fg_log("No spare image, skipping remaining frames");
            break;
        }
        if (r < 0) return r;
        if ((r = transfer(d, ctx.images[index], NULL, index, 2 + previous * 3 + j))) return r;
        VkPresentInfoKHR mid = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .swapchainCount = 1,
            .pSwapchains = &ctx.chain, .pImageIndices = &index, .waitSemaphoreCount = 1,
            .pWaitSemaphores = &ctx.uploaded[index]};
        mark_frame(batch, &mid, query);
        r = VK(d, QueuePresentKHR)(ctx.queue, &mid);
        if (r < 0) return r;
        ++batch->sent;
    }
    // Always present the application's own image with its original ID,
    // fences and timing metadata, even when inference missed the deadline.
    if ((r = transfer(d, ctx.images[original], NULL, original, previous))) return r;
    real->waitSemaphoreCount = 1;
    real->pWaitSemaphores = &ctx.uploaded[original];
    if (batch->sent) mark_frame(batch, real, query);
    if (!batch->sent && ++ctx.missed % 100 == 0) fg_log("100 more batches missed");
    if (!ctx.window_start) ctx.window_start = now;
    ++ctx.inputs;
    ctx.outputs += batch->sent + 1;
    if (ctx.inputs == 120) {
        double seconds = (now - ctx.window_start) / 1e9;
        char stats[180];
        snprintf(stats, sizeof stats, "paired window: %.1f source fps, %.1f submitted fps, %u DSP busy, %u spare misses",
                 ctx.inputs / seconds, ctx.outputs / seconds, ctx.late, ctx.unavailable);
        fg_log(stats);
        ctx.inputs = ctx.outputs = ctx.late = ctx.unavailable = 0;
        ctx.window_start = now;
    }
    if (ctx.serial > 3) adapt(duration, batch->sent + 1 < (unsigned)ctx.rate, now_ns());
    return VK_SUCCESS;
}

static int active(void) {
    uint64_t now = now_ns();
    if (now >= ctx.poll_at) {
        ctx.poll_at = now + 200000000;
        int requested = profile_multiplier(getenv("LSFGVK_CONFIG"), getenv("SteamAppId"));
        if (requested != ctx.target) {
            ctx.target = requested;
            ctx.failures = 0;
            ctx.retry_at = 0;
            if (requested >= 2) set_rate(requested, "profile", now);
            else {
                if (ctx.running) { fg_async_stop(); fg_close(); }
                ctx.running = 0;
                fg_log("Multiplier OFF: NPU released, original frames only");
            }
        }
        if (ctx.target < 2) return 0;
        unsigned faults = ctx.fault_count;
        int conflict = vela_conflict(&faults);
        int trouble = ctx.observed && faults > ctx.fault_count;
        ctx.observed = 1;
        ctx.fault_count = faults;
        if (conflict || trouble) {
            if (ctx.running) retry("yielding to other NPU work", now);
            return 0;
        }
        if (!ctx.running && now >= ctx.retry_at) {
            if (!fg_open(ctx.size.width, ctx.size.height) || !fg_async_start(ctx.size.width, ctx.size.height)) {
                retry("buffer setup failed, retry scheduled", now);
                return 0;
            }
            ctx.connected = 0;
            ctx.serial = ctx.last_input = ctx.window_start = 0;
            ctx.inputs = ctx.outputs = ctx.late = ctx.unavailable = 0;
            ctx.running = 1;
            fg_log("NPU session starting");
        }
    }
    if (ctx.running && ctx.connected) return 1;
    int ready = ctx.running ? fg_ready() : 0;
    if (ready > 0) ctx.connected = 1;
    if (ready < 0) {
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
