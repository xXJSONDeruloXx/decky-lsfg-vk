// SPDX-License-Identifier: GPL-3.0-or-later
// Exercise the vkd3d swapchain selection without opening an NPU session.
#include <assert.h>
#include <unistd.h>
#include <fcntl.h>
#include "../native/hexagon/layer.c"

static int sessions;
int fg_open(unsigned w, unsigned h) { assert(w == 1920 && h == 1080); ++sessions; return 1; }
int fg_ready(void) { return sessions; }
static unsigned source, extra, displayed[64], shown, fail, ordinal, late;
static unsigned prev, ready;
void fg_close(void) { assert(sessions == 1); --sessions; }
int fg_async_start(unsigned w, unsigned h) { prev = ready = 0; return 1; }
void fg_async_stop(void) {}
int fg_exchange(const void *p, void *out, int b, int n, uint64_t id, uint64_t *duration) {
    *duration = 18000000;
    unsigned value = *(const unsigned *)p;
    int count = ready;
    if (fail) return -1;
    if (late) { prev = ready = 0; return -2; }
    for (int i = 0; i < n; ++i)
        ((unsigned *)out)[i] = prev + (value - prev) * (i+1)/(n+1);
    ready = prev ? n : 0;
    prev = value;
    return count;
}
void fg_log(const char *line) { puts(line); }

static VkResult caps(VkPhysicalDevice phy, VkSurfaceKHR surface, VkSurfaceCapabilitiesKHR *out) {
    (void)phy; (void)surface;
    *out = (VkSurfaceCapabilitiesKHR){
        .supportedUsageFlags = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT
    };
    return VK_SUCCESS;
}

static VkResult create(VkDevice dev, const VkSwapchainCreateInfoKHR *ci,
                       const VkAllocationCallbacks *allocator, VkSwapchainKHR *out) {
    (void)dev; (void)allocator; (void)out;
    assert(ci->flags == 704);
    assert(ci->minImageCount == 7 && ci->presentMode == VK_PRESENT_MODE_FIFO_KHR);
    assert(ci->imageUsage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    assert(ci->imageUsage & VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    return VK_ERROR_OUT_OF_DATE_KHR; // Stop before allocating resources.
}

// Mock a one-pixel swapchain. Exercise the actual staging offsets and
// both presents, recording pixel values in submission order.
static VkResult ok(void) { return VK_SUCCESS; }
static void noop(void) {}
static VkResult acquire_image(VkDevice d, VkSwapchainKHR c, uint64_t t, VkSemaphore s, VkFence f, uint32_t *idx) {
    assert(s && s == ctx.acquired && !f);
    *idx = 1;
    return VK_SUCCESS;
}
static void read_image(VkCommandBuffer c, VkImage image, VkImageLayout l, VkBuffer buf,
                       uint32_t n, const VkBufferImageCopy *region) {
    assert(image == ctx.images[0]);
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
    assert(shown < 32);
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

int main(void) {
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
        assert(profile_multiplier(path, "3489700") == 1 + on && !profile_multiplier(path, "34897"));
        ctx.poll_at = 0;
        assert(active() == on && sessions == on);
        assert(active() == on && sessions == on);
    }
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
    VkQueue queue = (VkQueue)&key;
    d.queues = &queue;
    d.queue_count = 1;
    unsigned staging[8], index = 0;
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
        source = n * 10;
        assert(QueuePresentKHR(queue, &info) == VK_SUCCESS);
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
    for (int j = 0; j < 12; ++j) adapt(60000000, 0, now_ns());
    assert(ctx.rate == 3);
    source = 156;
    assert(QueuePresentKHR(queue, &info) == VK_SUCCESS && count == 1);
    source = 168;
    assert(QueuePresentKHR(queue, &info) == VK_SUCCESS && count == 3);
    assert(displayed[shown-3] == 148 && displayed[shown-2] == 152 && displayed[shown-1] == 156);
    fail = 1;
    source = 180;
    assert(QueuePresentKHR(queue, &info) == VK_SUCCESS && count == 1);
    assert(!sessions && ctx.owner == &d && ctx.retry_at > now_ns());
    fail = 0;
    ctx.poll_at = ctx.retry_at = 0;
    source = 192;
    assert(QueuePresentKHR(queue, &info) == VK_SUCCESS && count == 1);
    assert(ctx.running && ctx.target == 4 && ctx.rate == 2);
    for (unsigned i = 1; i < shown; ++i) assert(displayed[i] >= displayed[i-1]);
    unlink(path);
    puts("PASS: monotonic pixels, first present, late job, 2/3/4x, OFF, reconnect");
    return 0;
}
