// SPDX-License-Identifier: GPL-3.0-or-later
// Exercise the vkd3d swapchain selection without opening an NPU session.
// Assertions drive the mock presents as well as checking their results.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <unistd.h>
#include <fcntl.h>
#include "../native/hexagon/layer.c"

static int lending;
static uint64_t image_wait;
void fg_lend_fifo(int enable) { lending=enable; }
#ifdef DECKY_HYBRID
void hybrid_buffer(void *p,int fd) { assert(fd==-1); }
#endif
static int sessions, opens;
static unsigned flow_w, flow_h;
int fg_open(unsigned w, unsigned h, unsigned fw, unsigned fh) {
    assert(w == 1920 && h == 1080);
    flow_w = fw; flow_h = fh;
    ++opens; ++sessions;
    return 1;
}
int fg_ready(void) { return sessions; }
static unsigned source, extra, displayed[64], shown, fail, ordinal, late;
static unsigned prev, ready;
static const unsigned *borrowed;
static unsigned borrowed_value;
static uint64_t borrowed_id;
void fg_close(void) { assert(sessions == 1); --sessions; }
int fg_async_start(unsigned w, unsigned h) { prev = ready = 0; return 1; }
void fg_async_stop(void) { borrowed = NULL; }
int fg_exchange(const void *p, void *out, int b, int n, uint64_t id, uint64_t *duration) {
    if (lending) usleep(4000);
    if (borrowed) assert(*borrowed == borrowed_value);
    assert((const unsigned *)p >= (unsigned *)ctx.mapped);
    assert((const unsigned *)p < (unsigned *)ctx.mapped + ORIGINAL_SLOTS);
    assert((unsigned *)out >= (unsigned *)ctx.mapped + ORIGINAL_SLOTS);
    assert((unsigned *)out + n <= (unsigned *)ctx.mapped + STAGING_SLOTS);
    *duration = 18000000;
    unsigned value = *(const unsigned *)p;
    int count = ready;
    if (fail) return -1;
    if (late) {
        prev = ready = 0;
#ifdef DECKY_HYBRID
        return -2;
#else
        return borrowed_id+1==id ? -3 : -2;
#endif
    }
    borrowed = p;
    borrowed_id = id;
    borrowed_value = value;
    for (int i = 0; i < n; ++i)
        ((unsigned *)out)[i] = prev + (value - prev) * (i+1)/(n+1);
    ready = prev ? n : 0;
    prev = value;
    return count;
}
void fg_log(const char *line) { puts(line); }

static unsigned cap_images,expected_images=7;
static int busy_second;
static unsigned retry_calls;
static VkResult caps(VkPhysicalDevice phy, VkSurfaceKHR surface, VkSurfaceCapabilitiesKHR *out) {
    (void)phy; (void)surface;
    *out = (VkSurfaceCapabilitiesKHR){
        .maxImageCount=cap_images,
        .supportedUsageFlags = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT
    };
    return VK_SUCCESS;
}

static VkResult create(VkDevice dev, const VkSwapchainCreateInfoKHR *ci,
                       const VkAllocationCallbacks *allocator, VkSwapchainKHR *out) {
    (void)dev; (void)allocator; (void)out;
    assert(ci->flags == 704);
    assert(ci->minImageCount == expected_images && ci->presentMode == VK_PRESENT_MODE_FIFO_KHR);
    assert(ci->imageUsage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    assert(ci->imageUsage & VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    return VK_ERROR_OUT_OF_DATE_KHR; // Stop before allocating resources.
}

// Mock a one-pixel swapchain. Exercise the actual staging offsets and
// both presents, recording pixel values in submission order.
static VkResult ok(void) { return VK_SUCCESS; }
static void noop(void) {}
static VkResult acquire_image(VkDevice d, VkSwapchainKHR c, uint64_t t, VkSemaphore s, VkFence f, uint32_t *idx) {
    image_wait=t;
    assert(s && s == ctx.acquired && !f);
    if (busy_second && ordinal==1) {
        if (!t) return VK_NOT_READY;
        assert(t<=2000000ULL);
        ++retry_calls;
        if (busy_second==2) return VK_TIMEOUT;
    }
    *idx = 1;
    return VK_SUCCESS;
}
static void read_image(VkCommandBuffer c, VkImage image, VkImageLayout l, VkBuffer buf,
                       uint32_t n, const VkBufferImageCopy *region) {
    assert(image == ctx.images[0]);
    assert(region->bufferOffset < ORIGINAL_SLOTS * ctx.bytes);
    assert((char *)ctx.mapped + region->bufferOffset != (const char *)borrowed);
    memcpy((char *)ctx.mapped + region->bufferOffset, &source, sizeof source);
}
static void write_image(VkCommandBuffer c, VkBuffer buf, VkImage image, VkImageLayout l,
                        uint32_t n, const VkBufferImageCopy *region) {
    memcpy(image == ctx.images[0] ? &source : &extra,
           (char *)ctx.mapped + region->bufferOffset, sizeof source);
}
static VkResult submit(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence fence) {
    assert(n == 1 && fence && fence == ctx.copied);
    if (si->signalSemaphoreCount) {
        if (*si->pSignalSemaphores == ctx.uploaded[0]) {
            assert(!si->waitSemaphoreCount);
            return VK_SUCCESS;
        }
        assert(si->waitSemaphoreCount == 1 && *si->pWaitSemaphores == ctx.acquired);
        assert(*si->pSignalSemaphores == ctx.uploaded[1]);
    }
    return VK_SUCCESS;
}
static VkResult show(VkQueue q, const VkPresentInfoKHR *info) {
    assert(shown < sizeof displayed / sizeof *displayed);
    const LSFGVKPresentInfo *tag = find_info(info->pNext, LSFGVK_STRUCTURE_TYPE_PRESENT_INFO);
    if (*info->pImageIndices) {
        assert(info->waitSemaphoreCount == 1 && *info->pWaitSemaphores == ctx.uploaded[1]);
        assert(tag && *tag->pPresentIndex == ordinal++);
    } else { if (tag) assert(*tag->pPresentIndex == ordinal); ordinal = 0; }
    if (tag) assert(find_info(info->pNext, VK_STRUCTURE_TYPE_PRESENT_TIMINGS_INFO_EXT));
    displayed[shown++] = *info->pImageIndices ? extra : source;
    return VK_SUCCESS;
}

static PFN_vkVoidFunction next(VkDevice dev, const char *name) {
    (void)dev;
#define MOCK(fn, impl) if (!strcmp(name, "vk" #fn)) return (PFN_vkVoidFunction)impl
    MOCK(CreateSwapchainKHR, create);
    MOCK(AcquireNextImageKHR, acquire_image);
    MOCK(CmdCopyImageToBuffer, read_image);
    MOCK(CmdCopyBufferToImage, write_image);
    MOCK(QueuePresentKHR, show);
    MOCK(CmdPipelineBarrier, noop);
    MOCK(QueueSubmit, submit);
    MOCK(WaitForFences, ok);
    MOCK(ResetFences, ok);
    MOCK(ResetCommandBuffer, ok);
    MOCK(BeginCommandBuffer, ok);
    MOCK(EndCommandBuffer, ok);
    abort();
}

static VkResult init(VkDevice dev, void *handle) { (void)dev; (void)handle; abort(); }

static void check_rates(void) {
    const uint64_t ms = 1000000ULL;
    uint64_t now = ms;
    ctx.target = 3;
    set_rate(3, "test");
    adapt(50*ms, 0, 0, now);
    // At 20 FPS a 43ms batch is on time. Even four consecutive misses
    // and a full window at exactly 70% must not cause a reduction.
    for (int i = 0; i < 60; ++i)
        adapt(50*ms, 43*ms, i % 20 < 6 ? 0 : 2, now += 50*ms);
    assert(ctx.rate == 3);
    for (int i = 0; i < 20; ++i)
        adapt(50*ms, 43*ms, 1, now += 50*ms);
    assert(ctx.rate == 2);
    // With a 25ms worker, 2x fits at 30 FPS but a 3x retry would not.
    for (int i = 0; i < 360; ++i)
        adapt(33333333, 25*ms, 1, now += 33333333);
    assert(ctx.rate == 2);
    for (int i = 0; i < 360; ++i)
        adapt(33333333, (ctx.rate - 1) * 14*ms, ctx.rate - 1, now += 33333333);
    assert(ctx.rate == 3);
    set_rate(2, "test");
    for (int i = 0; i < 200; ++i)
        adapt(50*ms, 21*ms, 1, now += 50*ms);
    assert(ctx.rate == 2);
    adapt(50*ms, 21*ms, 1, now += 50*ms);
    assert(ctx.rate == 3);
    ctx.fixed = 1;
    for (int i = 0; i < 240; ++i)
        adapt(50*ms, 80*ms, 0, now += 50*ms);
    assert(ctx.rate == 3);
    memset(&ctx, 0, sizeof ctx);
}

static void check_rate_backoff(void) {
    const uint64_t frame = 33333333ULL;
    uint64_t now = frame;
    ctx.target = 4;
    set_rate(4, "test");
    // Replay a failed 4x and repeated half-delivery at 3x. At 2x the
    // 15 ms worker always predicts enough headroom to try 3x again.
    while (ctx.rate == 4 && now < 5ULL * 1000000000)
        adapt(frame, 0, 0, now += frame);
    assert(ctx.rate == 3);
    const unsigned waits[] = {10, 60, 120, 240, 240};
    for (unsigned j = 0; j < sizeof waits / sizeof waits[0]; ++j) {
        for (int i = 0; i < 100 && ctx.rate == 3; ++i)
            adapt(frame, 25000000, 1, now += frame);
        assert(ctx.rate == 2);
        uint64_t until = now + waits[j] * 1000000000ULL;
        while (now + frame < until) {
            adapt(frame, 15000000, 1, now += frame);
            assert(ctx.rate == 2);
        }
        for (int i = 0; i < 60 && ctx.rate == 2; ++i)
            adapt(frame, 15000000, 1, now += frame);
        assert(ctx.rate == 3);
    }
    for (int i = 0; i < 330; ++i)
        adapt(frame, 26000000, 2, now += frame);
    assert(ctx.rate == 3 && !ctx.backoff[3].drops && ctx.backoff[4].drops == 1);
    memset(&ctx, 0, sizeof ctx);
}

int main(void) {
    check_rates();
    check_rate_backoff();
    assert(flow_percent("0.8\n") == 80 && flow_percent("0.749999999\n") == 75);
    assert(flow_percent("0.25") == 25 && flow_percent("1.0") == 100);
    assert(flow_percent("0.1") == 100 && flow_percent("bad") == 100);
    VkExtent2D scaled = flow_extent((VkExtent2D){1280, 720}, 75);
    assert(scaled.width == 960 && scaled.height == 540);
    scaled = flow_extent((VkExtent2D){1280, 720}, 25);
    assert(scaled.width == 455 && scaled.height == 256);
    scaled = flow_extent((VkExtent2D){1920, 1080}, 25);
    assert(scaled.width == 480 && scaled.height == 270);
    char path[] = "/tmp/decky-profile-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    setenv("SteamAppId", "3489700", 1);
    setenv("LSFGVK_CONFIG", path, 1);
    ctx.size = (VkExtent2D){1920, 1080};
    for (int i = 0; i < 4; i++) {
        int on = i % 2;
        assert(ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0);
        dprintf(fd, "[[profile]]\nactive_in = [ \"13489700\" ]\nmultiplier = %d\n"
                    "[[profile]]\nactive_in = [ \"23\", \"3489700\" ]\nmultiplier = %d\n",
                2 - on, 1 + on);
        assert(read_profile(path, "3489700").multiplier == 1 + on && !read_profile(path, "34897").multiplier);
        ctx.poll_at = 0;
        assert(active() == on && sessions == on);
        assert(active() == on && sessions == on);
    }
    assert(flow_w == 1920 && flow_h == 1080);
    int before = opens;
    assert(ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0);
    dprintf(fd, "[[profile]]\nactive_in = [ \"3489700\" ]\nmultiplier = 2\nflow_scale = 0.75\n"
                "[[profile]]\nactive_in = [ \"23\" ]\nflow_scale = 0.4\n");
    ctx.poll_at = 0;
    assert(active() && opens == before);
    ctx.poll_at = ctx.resize_at = 0;
    assert(active() && opens == before + 1 && sessions == 1);
    assert(flow_w == 1440 && flow_h == 810);
    ctx.poll_at = 0;
    assert(active() && opens == before + 1);
    assert(!ctx.fixed);
    assert(ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0);
    dprintf(fd, "[[profile]]\nactive_in = [ \"3489700\" ]\nmultiplier = 3\nflow_scale = 0.75\n"
                "# decky: hexagon_auto = false\n[[profile]]\nactive_in = [ \"23\" ]\nmultiplier = 3\n");
    ctx.poll_at = 0;
    assert(active() && ctx.fixed && ctx.rate == 3 && opens == before + 1);
    assert(!read_profile(path, "23").fixed);
    retry("test fixed reconnect", now_ns());
    assert(ctx.rate == 3 && !sessions);
    close(fd);
    unlink(path);
    ctx.poll_at = 0;
    assert(!active() && !sessions);
    assert(supported_flags(704));
    assert(supported_flags(704 | VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR));
    assert(!supported_flags(704 | VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR));
    assert(!supported_flags(704 | VK_SWAPCHAIN_CREATE_SPLIT_INSTANCE_BIND_REGIONS_BIT_KHR));
    void *key = &devices;
    Device d = {.handle = (VkDevice)&key, .next = next, .init = init, .queue_count = 2, .surfaceCaps = caps};
    devices = &d;
    VkSwapchainCreateInfoKHR ci = {.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .imageFormat = VK_FORMAT_B8G8R8A8_UNORM, .imageExtent = {1920, 1080},
        .minImageCount = 3, .imageArrayLayers = 1, .flags = 704, .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT};
    VkSwapchainKHR chain;
    assert(CreateSwapchainKHR(d.handle, &ci, NULL, &chain) == VK_ERROR_OUT_OF_DATE_KHR);
#ifndef DECKY_HYBRID
    for (int k=0;k<3;k++) {
        fd=open(path,O_CREAT|O_WRONLY|O_TRUNC,0600);
        assert(fd>=0);
        dprintf(fd,"[[profile]]\nactive_in = [ \"3489700\" ]\nmultiplier = 3\npreserve_swapchain_image_count = %s\n",k==2?"true":"false");
        close(fd);
        cap_images=k==1?6:0;
        expected_images=k==2?3:k==1?6:8;
        assert(CreateSwapchainKHR(d.handle,&ci,NULL,&chain)==VK_ERROR_OUT_OF_DATE_KHR);
    }
    unlink(path);
#endif
    VkQueue queue = (VkQueue)&key;
    d.queues = &queue;
    d.queue_count = 1;
    unsigned staging[STAGING_SLOTS], index = 0;
    ctx.owner = &d;
    ctx.count = 3;
    ctx.acquired = (VkSemaphore)(uintptr_t)2;
    ctx.uploaded[1] = (VkSemaphore)(uintptr_t)3;
    ctx.copied = (VkFence)(uintptr_t)4;
    ctx.timing = 1;
    ctx.mapped = staging;
    ctx.bytes = sizeof(unsigned);
    ctx.uploaded[0] = (VkSemaphore)(uintptr_t)5;
    ctx.images[1] = (VkImage)(uintptr_t)1;
    ctx.poll_at = UINT64_MAX;
    ctx.target = ctx.rate = 2;
    ctx.running = sessions = 1;
    uint32_t count = 0, stage = 1;
    uint64_t domain = 3;
    LSFGVKMangoHudPresentQuery hud = {1, &domain, &stage};
    LSFGVKPresentQuery query = {LSFGVK_STRUCTURE_TYPE_PRESENT_QUERY, NULL, 1, &count, &hud};
    VkPresentInfoKHR info = {.pNext = &query, .swapchainCount = 1, .pSwapchains = &ctx.chain, .pImageIndices = &index};
    for (unsigned n = 1; n <= 6; ++n) {
        if (n==5) {
            ctx.completed=1;
            ctx.fifo=1;
#ifdef DECKY_HYBRID
            ctx.last_input=now_ns()-26000000ULL;
            ctx.worker_ns=24000000ULL;
#else
            ctx.last_input=now_ns()-16666667ULL;
            ctx.worker_ns=16200000ULL;
#endif
        }
        source = n * 10;
        assert(QueuePresentKHR(queue, &info) == VK_SUCCESS);
#ifndef DECKY_HYBRID
        if (n==5) assert(ctx.extended_sent==1);
#endif
        if (n==5) assert(lending && image_wait<=1100000ULL);
        if (n==6) assert(!lending && image_wait==2000000ULL);
        assert(count == (n <= 2 ? 1 : 2));
    }
    unsigned expected[] = {10, 10, 15, 20, 25, 30, 35, 40, 45, 50};
    assert(shown == 10 && !memcmp(expected, displayed, sizeof expected));
    for (unsigned n = 7; n <= 10; ++n) {
        late = n == 7;
        source = n * 10;
        assert(QueuePresentKHR(queue, &info) == VK_SUCCESS);
        assert(count == (n == 10 ? 2 : 1) && displayed[shown-1] == (n-1)*10);
    }
    ctx.poll_at = 0;
    source = 110;
    assert(QueuePresentKHR(queue, &info) == VK_SUCCESS && count == 1);
    assert(displayed[shown-1] == 110 && !sessions);
    fd = open(path, O_CREAT | O_WRONLY, 0600);
    assert(fd >= 0);
    dprintf(fd, "[[profile]]\nactive_in = [ \"3489700\" ]\nmultiplier = 4\n");
    close(fd);
    ctx.poll_at = 0;
    for (unsigned i = 0; i < 3; ++i) {
        source = 120 + 12 * i;
        assert(QueuePresentKHR(queue, &info) == VK_SUCCESS);
    }
    unsigned four[] = {123,126,129,132};
    assert(count == 4 && !memcmp(displayed+shown-4, four, sizeof four));
    uint64_t start = now_ns();
    for (int j = 0; j < 60; ++j)
        adapt(50000000, 60000000, 0, start + j * 50000000ULL);
    assert(ctx.rate == 4);
    adapt(50000000, 60000000, 0, start + 3000000000ULL);
    assert(ctx.rate == 3);
    source = 156;
    assert(QueuePresentKHR(queue, &info) == VK_SUCCESS && count == 1);
#ifndef DECKY_HYBRID
    busy_second=1;
#endif
    source = 168;
    assert(QueuePresentKHR(queue, &info) == VK_SUCCESS && count == 3);
    assert(displayed[shown-3] == 148 && displayed[shown-2] == 152 && displayed[shown-1] == 156);
#ifndef DECKY_HYBRID
    assert(retry_calls==1 && ctx.spare_saved==1 && ctx.spare_retries==1);
    busy_second=2;
    source=171;
    assert(QueuePresentKHR(queue,&info)==VK_SUCCESS && count==2);
    assert(retry_calls==2 && ctx.spare_saved==1 && ctx.spare_retries==2);
    assert(displayed[shown-1]==168);
    ctx.fifo=0;
    source=174;
    assert(QueuePresentKHR(queue,&info)==VK_SUCCESS && count==2);
    assert(retry_calls==2 && displayed[shown-1]==171);
    busy_second=0;
    ctx.fifo=1;
#endif
    fail = 1;
    source = 180;
    assert(QueuePresentKHR(queue, &info) == VK_SUCCESS && count == 1);
    assert(!sessions && ctx.owner == &d && ctx.retry_at > now_ns());
    fail = 0;
    ctx.poll_at = ctx.retry_at = 0;
    source = 192;
    assert(QueuePresentKHR(queue, &info) == VK_SUCCESS && count == 1);
    assert(ctx.running && ctx.target == 4 && ctx.rate == 2);
    // A delayed worker may still be reading the very first input even when
    // the presenter has advanced by many frames. Resume only on a fresh pair.
    for (unsigned i = 1; i <= 11; ++i) {
        late = i <= 8;
        source = 192 + i * 10;
        assert(QueuePresentKHR(queue, &info) == VK_SUCCESS && displayed[shown-1] == 182 + i * 10);
        assert(count == (i == 11 ? 2 : 1));
        if (late) assert(*borrowed == 192);
    }
    assert(displayed[shown-2] == 287);
    for (unsigned i = 1; i < shown; ++i) assert(displayed[i] >= displayed[i-1]);
    unlink(path);
    puts("PASS: monotonic pixels, first present, late job, 2/3/4x, OFF, reconnect");
    return 0;
}
