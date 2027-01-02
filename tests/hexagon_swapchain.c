// SPDX-License-Identifier: GPL-3.0-or-later
// Exercise the vkd3d swapchain selection without opening an NPU session.
// Assertions drive the mock presents as well as checking their results.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <stdint.h>

static uint64_t simulated_ns;
static int test_clock(int id, struct timespec *ts) {
    if (!simulated_ns) return clock_gettime(id, ts);
    ts->tv_sec = simulated_ns / 1000000000ULL;
    ts->tv_nsec = simulated_ns % 1000000000ULL;
    return 0;
}
#define clock_gettime test_clock
#include "../native/hexagon/layer.c"

static unsigned test_mib;
static int test_l4;
void fg_resources(unsigned mib,int l4) { test_mib=mib; test_l4=l4; }
static int lending;
static uint64_t image_wait;
void fg_lend_fifo(int enable) { lending=enable; }
void hybrid_buffer(void *p,int fd) { assert(fd==-1); }
static int sessions, opens;
static unsigned flow_w, flow_h;
int fg_open(unsigned w, unsigned h, unsigned fw, unsigned fh) {
    assert(w == 1920 && h == 1080);
    flow_w = fw; flow_h = fh;
    ++opens; ++sessions;
    return 1;
}
static int deny_open;
int fg_ready(void) { return deny_open ? -1 : sessions; }
static unsigned source, extra, displayed[2048], shown, fail, ordinal, late;
static unsigned prev, ready;
static const unsigned *borrowed;
static unsigned borrowed_value;
static uint64_t borrowed_id;
#ifndef DECKY_HYBRID
unsigned fg_hvx_threads(void) { return 4; }
static int selected;
void fg_select_hybrid(int enable) { assert(!sessions); selected=enable; }
#endif
void fg_close(void) { assert(sessions == 1); --sessions; }
int fg_async_start(unsigned w, unsigned h) { prev = ready = 0; return 1; }
void fg_async_stop(void) { borrowed = NULL; }
int fg_exchange(const void *p, void *out, int b, int n, uint64_t id, uint64_t *duration) {
    if (lending) {
        if (simulated_ns) simulated_ns+=4000000;
        else usleep(4000);
    }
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
    assert(n==1 && fence);
    assert(fence==(!si->signalSemaphoreCount ? ctx.read_done :
        *si->pSignalSemaphores==ctx.uploaded[0] ? ctx.restored : ctx.copied));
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

static uint64_t cycle_ns;
static VKAPI_ATTR VkResult VKAPI_CALL refresh_cycle(VkDevice device, VkSwapchainKHR swap, VkRefreshCycleDurationGOOGLE *cycle) {
    cycle->refreshDuration=cycle_ns;
    return VK_SUCCESS;
}

static void check_cadence(void) {
    DisplayClock clock={0};
    DisplaySlot a={0}, b={0};
    uint64_t start=1000000000ULL;
    char modes[]="/tmp/decky-test-XXXXXX";
    int fd=mkstemp(modes);
    assert(fd>=0);
    FILE *log=fdopen(fd,"w");
    assert(log);
    setenv("DECKY_FG_MODE_LOG",modes,1);
    setenv("DECKY_FG_REFRESH_HZ","144",1);
    DisplayClock live={0};
    assert(display_begin(&live,120,start,NULL,NULL,0,1,NULL)==120 && live.hz==144);
    fprintf(log,"OnOutputMode: output: 1920 x 1080 @ 119990 - 1\r\r\nOnOutputMode: output @ 60000 - 1");
    fflush(log);
    assert(display_begin(&live,120,start*2,NULL,NULL,0,1,NULL)==120 && live.hz==120);
    fprintf(log,"\n");
    fclose(log);
    assert(display_begin(&live,120,start*3,NULL,NULL,0,1,NULL)==60);
    unlink(modes);
    assert(display_begin(&live,120,start*4,NULL,NULL,0,1,NULL)==120 && live.hz==144);
    unsetenv("DECKY_FG_MODE_LOG");
    unsetenv("DECKY_FG_REFRESH_HZ");
    cycle_ns=11111111;
    assert(display_begin(&clock,120,start,refresh_cycle,NULL,0,1,NULL)==90);
    VkPresentInfoKHR frame={.swapchainCount=1};
    display_schedule(&clock,&a,&frame,start,1);
    assert(frame.pNext==&a.info && a.time.desiredPresentTime==start);
    frame.pNext=NULL;
    display_schedule(&clock,&b,&frame,start,1);
    assert(b.time.desiredPresentTime==start+cycle_ns && display_capacity(&clock,4,start)==2);
    cycle_ns=8333333;
    assert(display_begin(&clock,120,start+1,refresh_cycle,NULL,0,1,&b.info)==90);
    display_schedule(&clock,&a,&frame,start,1);
    assert(clock.skip && frame.pNext==&b.info);
    assert(display_begin(&clock,120,start*2,refresh_cycle,NULL,0,1,NULL)==120 && !clock.next);
    clock.relative=(RelativeTiming){42,1};
    clock.phase=1;
    frame.pNext=NULL;
    display_schedule(&clock,&a,&frame,start*2,1);
    assert(frame.pNext==&a.times && clock.used==2 && a.ext.timeDomainId==42);
    assert(a.ext.targetTimeDomainPresentStage==1 && a.ext.flags==3 && a.ext.targetTime==8333333 && a.times.pTimingInfos==&a.ext);
    display_begin(&clock,120,start*2+1,refresh_cycle,NULL,0,1,&a.times);
    display_schedule(&clock,&b,&frame,start*2+1,1);
    assert(clock.skip && !clock.used && frame.pNext==&a.times);
    DisplayClock trial={.relative={23,1},.fifo=1,.fps=60,.scheduled=1};
    display_trial(&trial,start);
    trial.submitted=58;
    display_trial(&trial,2*start);
    assert(trial.phase==1);
    trial.submitted=20;
    display_trial(&trial,2*start+600000000ULL);
    assert(trial.phase==3);
    Cadence split={0};
    for(int j=1;j<=12;j++) plan_budget(&split,120,4,18000000,j*18000000ULL,2000000,60);
    assert(split.source_ns==16000000 && split.loop_ns==18000000 && split.native_since);

    const unsigned cases[][3] = {
        // Source, target, expected output with unlimited worker throughput.
        {30,90,90}, {40,90,90}, {15,60,60}, {24,60,60}, {30,60,60}, {40,60,60}, {45,60,60},
        {59,60,60}, {60,60,60}, {90,60,90}, {24,120,96}, {30,120,120},
        {40,120,120}, {45,120,120}, {50,120,120}, {60,120,120}, {90,120,120},
        {120,120,120}, {144,120,144}
    };
    for (unsigned i=0; i<sizeof cases/sizeof cases[0]; ++i) {
        unsigned fps=cases[i][0], target=cases[i][1], total=0;
        Cadence c={0};
        uint64_t now=0;
        for (unsigned j=1; j<=fps*5; ++j) {
            uint64_t t=j*1000000000ULL/fps;
            unsigned want=plan_frames(&c,target,4,t-now,t);
            assert(want<=3);
            total+=1+want;
            now=t;
        }
        assert(total==cases[i][2]*5);
        assert(c.bypass==(fps>=target));
    }
    Cadence c={0};
    // A cap limits each request. Restoring it never repays a backlog.
    for (int j=1;j<=100;j++)
        assert(plan_frames(&c,120,2,25000000,j*25000000ULL)==1);
    assert(plan_frames(&c,120,4,25000000,2525000000ULL)==2);
}

static void check_rates(void) {
    const uint64_t ms = 1000000ULL;
    uint64_t now = ms;
    ctx.target_fps=120;
    ctx.target=4;
    set_rate(4,"test");
    for (int i=0;i<=20;i++) {
        ctx.rates.busy[0]++;
        adapt(50*ms,0,3,0,now+=50*ms);
    }
    assert(ctx.rate==3);
    ctx.target_fps=0;
    memset(ctx.backoff,0,sizeof ctx.backoff);
    ctx.target = 3;
    set_rate(3, "test");
    adapt(50*ms, 0, ctx.rate - 1, 0, now);
    // At 20 FPS a 43ms batch is on time. Even four consecutive misses
    // and a full window at exactly 70% must not cause a reduction.
    for (int i = 0; i < 60; ++i)
        adapt(50*ms, 43*ms, ctx.rate - 1, i % 20 < 6 ? 0 : 2, now += 50*ms);
    assert(ctx.rate == 3);
    for (int i = 0; i < 20; ++i)
        adapt(50*ms, 43*ms, ctx.rate - 1, 1, now += 50*ms);
    assert(ctx.rate == 2);
    // With a 25ms worker, 2x fits at 30 FPS but a 3x retry would not.
    for (int i = 0; i < 360; ++i)
        adapt(33333333, 25*ms, ctx.rate - 1, 1, now += 33333333);
    assert(ctx.rate == 2);
    for (int i = 0; i < 360; ++i)
        adapt(33333333, (ctx.rate - 1) * 14*ms, ctx.rate - 1, ctx.rate - 1, now += 33333333);
    assert(ctx.rate == 3);
    set_rate(2, "test");
    for (int i = 0; i < 200; ++i)
        adapt(50*ms, 21*ms, ctx.rate - 1, 1, now += 50*ms);
    assert(ctx.rate == 2);
    adapt(50*ms, 21*ms, ctx.rate - 1, 1, now += 50*ms);
    assert(ctx.rate == 3);
    ctx.fixed = 1;
    for (int i = 0; i < 240; ++i)
        adapt(50*ms, 80*ms, ctx.rate - 1, 0, now += 50*ms);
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
        adapt(frame, 0, ctx.rate - 1, 0, now += frame);
    assert(ctx.rate == 3);
    const unsigned waits[] = {10, 60, 120, 240, 240};
    for (unsigned j = 0; j < sizeof waits / sizeof waits[0]; ++j) {
        for (int i = 0; i < 100 && ctx.rate == 3; ++i)
            adapt(frame, 25000000, ctx.rate - 1, 1, now += frame);
        assert(ctx.rate == 2);
        uint64_t until = now + waits[j] * 1000000000ULL;
        while (now + frame < until) {
            adapt(frame, 15000000, ctx.rate - 1, 1, now += frame);
            assert(ctx.rate == 2);
        }
        for (int i = 0; i < 60 && ctx.rate == 2; ++i)
            adapt(frame, 15000000, ctx.rate - 1, 1, now += frame);
        assert(ctx.rate == 3);
    }
    for (int i = 0; i < 330; ++i)
        adapt(frame, 26000000, ctx.rate - 1, 2, now += frame);
    assert(ctx.rate == 3 && !ctx.backoff[3].drops && ctx.backoff[4].drops == 1);
    memset(&ctx, 0, sizeof ctx);
}

#ifndef DECKY_HYBRID
static void check_tier_budget(void) {
    TierBudget guard={.restored_at=1000000000ULL};
    tier_fallback(&guard,4000000000ULL,0);
    assert(guard.short_returns==1);
    guard.restored_at=14000000000ULL;
    tier_fallback(&guard,15000000000ULL,0);
    assert(guard.short_returns==2);
    for (int i=1;i<=1200;i++)
        assert(!tier_sample(&guard,1,1920*1080,1440*810,15000000000ULL+i*33333333ULL,33333333,1,0));
    guard=(TierBudget){0};
    tier_fallback(&guard,2000000000ULL,1);
    assert(guard.short_returns==2);
    assert(tier_cooldown(1)==5 && tier_cooldown(2)==10);
    assert(tier_cooldown(3)==20 && tier_cooldown(4)==30 && tier_cooldown(5)==30);
    TierMaps m={0};
    assert(tier_map_failure(&m,FG_MAP_TIMEOUT,1)==0);
    for (unsigned i=1;i<=5;i++)
        assert(tier_map_failure(&m,FG_MAP_TIMEOUT,i+1)==30*(i>4 ? 4 : i));
    m=(TierMaps){0};
    for (unsigned i=1;i<=3;i++) {
        assert(tier_map_failure(&m,FG_MAP_REFUSED,i)==30*i);
        assert(m.until==i+i*30000000000ULL);
    }
    assert(!tier_map_failure(&m,FG_MAP_REFUSED,4) && m.until==UINT64_MAX);
    // Exact threshold checks, including the first and further call floors.
    const unsigned pixels=1920*1080;
    TierIntervals history={41666667,41666667};
    assert(tier_limit_burst(&history,124000000,60,3,2073600,1166400,4)==2);
    assert(tier_limit_burst(&history,41666667,60,3,2073600,1166400,4)==2);
    assert(tier_limit_burst(&history,41666667,60,2,2073600,1166400,4)==2);
    assert(tier_limit_burst(&history,41666667,60,3,960*540,768*432,4)==3);
    assert(tier_limit_burst(&history,66666667,60,3,2073600,1166400,4)==2);
    assert(tier_limit_burst(&history,66666667,60,3,2073600,1166400,4)==3);
    history=(TierIntervals){33333333,33333333};
    assert(tier_limit_burst(&history,80000000,60,2,2073600,1166400,4)==2);
    assert(tier_limit_burst(&history,33333333,120,3,2073600,1166400,4)==3);
    const uint64_t work=tier2_cost(960*540,768*432,1,1,4);
    assert(work==9080000ULL);
    assert(tier2_cost(960*540,768*432,1,3,4)==24240000ULL);
    assert(tier2_cost(pixels,pixels,1,1,4)==23360000ULL);
    assert(tier2_cost(pixels,pixels,1,2,4)==42740000ULL);
    assert(tier2_cost(pixels,pixels,1,1,2)==46360000ULL);
    assert(tier2_cost(pixels,pixels,2,3,4)==33050000ULL);
    uint64_t typical=tier2_cost(pixels,1536*864,1,1,4);
    assert(typical>20700000 && typical<20900000);
    for (int over=0;over<2;over++) {
        TierBudget edge={0};
        uint64_t dt=work*5/4-over;
        int choice=KEEP_TIER;
        for (int j=1;j<=60 && !choice;j++)
            choice=tier_sample(&edge,0,960*540,768*432,j*dt,dt,1,0);
        assert(choice==(over ? USE_HYBRID : KEEP_TIER));
    }
    // Exactly 75% cannot restore. A sustained lower load can.
    TierBudget edge={0};
    uint64_t t=0,dt=(work*4)/3;
    for (int j=0;j<1000;j++) assert(!tier_sample(&edge,1,960*540,768*432,t+=dt,dt,1,0));
    ++dt;
    int restore=0;
    for (int j=0;j<1000 && !restore;j++) restore=tier_sample(&edge,1,960*540,768*432,t+=dt,dt,1,0);
    assert(restore==USE_DSP);
    edge=(TierBudget){.strikes=4};
    for (int j=0;j<1000;j++) assert(!tier_sample(&edge,0,pixels,0,t+=33333333,33333333,1,0));
    assert(!edge.strikes);
    TierBudget b={0};
    uint64_t now=0;
    unsigned full=1920*1080, flow=1440*810;
    for (int i=0;i<40;i++)
        assert(!tier_sample(&b,0,full,flow,now+=33333333,33333333,1,0));
    b=(TierBudget){0};
    int next=KEEP_TIER;
    for (int i=0;i<20 && !next;i++)
        next=tier_sample(&b,0,full,flow,now+=33333333,33333333,3,0);
    assert(next==USE_HYBRID);
    b=(TierBudget){.hz=120,.threads=4};
    for (int i=0;i<19;i++)
        next=tier_sample(&b,0,full,flow,now+=33333333,33333333,1,0);
    assert(next==USE_HYBRID && b.period==16666666);
    b=(TierBudget){.hz=60,.threads=4,.failed_load=610};
    for (int i=0;i<600;i++)
        assert(!tier_sample(&b,1,full,flow,now+=33333333,33333333,1,0));
    for (int i=0;i<360;i++)
        if ((next=tier_sample(&b,1,full,640*360,now+=33333333,33333333,1,0))) break;
    assert(next==USE_DSP);
    b=(TierBudget){.retry_after=now+5000000000ULL};
    for (int i=0;i<300;i++)
        assert(!tier_sample(&b,1,full,flow,now+=33333333,33333333,1,0));
    for (int i=0;i<45;i++)
        if ((next=tier_sample(&b,1,full,flow,now+=33333333,33333333,1,0))) break;
    assert(next==USE_DSP);
    b=(TierBudget){0};
    for (int i=0;i<19;i++)
        next=tier_sample(&b,0,full,flow,now+=33333333,33333333,1,i<5);
    assert(next==USE_HYBRID);
    b=(TierBudget){0};
    for (int i=0;i<100;i++)
        assert(!tier_sample(&b,0,full,flow,now+=16666667,16666667,i%10==0,0));
}
#endif

int main(void) {
#ifndef DECKY_HYBRID
    check_tier_budget();
#endif
    FrameTimes f={0};
    uint64_t timestamp=1;
    frame_record(&f,timestamp);
    for (int i=0;i<99;i++) frame_record(&f,timestamp+=20000000ULL);
    assert(!frame_summary(&f).low_x10);
    frame_record(&f,timestamp+=100000000ULL);
    assert(frame_summary(&f).low_x10==100 && frame_summary(&f).worst_us==100000);
    for (int i=0;i<240;i++) frame_record(&f,timestamp+=25000000ULL);
    assert(frame_summary(&f).low_x10==400 && frame_summary(&f).mean_us==25000);
    frame_record(&f,timestamp+2000000000ULL);
    assert(!f.count);
    check_cadence();
    check_rates();
    check_rate_backoff();
    assert(flow_percent("0.8\n") == 80 && flow_percent("0.749999999\n") == 75);
    assert(flow_percent("0.25") == 25 && flow_percent("1.0") == 100);
    assert(flow_percent("0.1") == 100 && flow_percent("bad") == 100);
    VkExtent2D scaled = flow_extent((VkExtent2D){1280, 720}, 75, 0, 4, 4);
    assert(scaled.width == 960 && scaled.height == 540);
    scaled = flow_extent((VkExtent2D){1280, 720}, 25, 0, 4, 4);
    assert(scaled.width == 455 && scaled.height == 256);
    scaled = flow_extent((VkExtent2D){1920, 1080}, 25, 0, 4, 4);
    assert(scaled.width == 480 && scaled.height == 270);
    scaled=flow_extent((VkExtent2D){1920,1080},100,1,4,4);
    assert(scaled.width==768 && scaled.height==432);
    scaled=flow_extent((VkExtent2D){1920,1080},100,1,8,4);
    assert(scaled.width==1280 && scaled.height==720);
    scaled=flow_extent((VkExtent2D){1600,1000},100,1,4,4);
    assert(scaled.width==768 && scaled.height==480);
    scaled=flow_extent((VkExtent2D){1280,720},50,1,4,4);
    assert(scaled.width==640 && scaled.height==360);
    scaled=flow_extent((VkExtent2D){1920,1080},100,0,8,4);
    assert(scaled.width==1920 && scaled.height==1080);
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
    for (int fps=60; fps<=120; fps+=30) {
        assert(ftruncate(fd,0)==0 && lseek(fd,0,SEEK_SET)==0);
        dprintf(fd,"[[profile]]\nactive_in = [ \"3489700\" ]\nmultiplier = 2\nflow_scale = 0.75\n"
                   "# decky: hexagon_auto = false\n# decky: target_fps = %d\r\n"
                   "[[profile]]\nactive_in = [ \"23\" ]\nmultiplier = 1\n# decky: target_fps = 60\n",fps);
        ctx.poll_at=0;
        assert(active() && !ctx.fixed && ctx.target_fps==fps && ctx.rate==4 && opens==before+1);
        assert(!read_profile(path,"23").target_fps);
    }
#ifndef DECKY_HYBRID
    ctx.rates=(RateWindow){0};
    for (unsigned j=1;j<=61;j++) adapt(50000000,0,j%10==0,0,j*50000000ULL);
    assert(ctx.rate==4);
    setenv("DECKY_FG_HYBRID_SOCKET","test",1);
    for (int busy=0;busy<=1;busy++) {
        ctx.rates=(RateWindow){0};
        for (unsigned j=1;j<=61;j++) {
            ctx.rates.busy[ctx.rates.slot]+=busy;
            adapt(50000000,0,1,0,j*50000000ULL);
        }
        assert(ctx.switch_pending==busy);
    }
    ctx.poll_at=0;
    assert(!active() && !sessions && selected);
    ctx.poll_at=ctx.retry_at=0;
    assert(active() && sessions==1 && ctx.fallback);
    before++;
    ctx.switch_pending=USE_DSP;
    ctx.poll_at=0;
    assert(!active() && !selected && !sessions);
    ctx.poll_at=ctx.retry_at=0;
    assert(active() && sessions==1 && !ctx.fallback);
    before++;
    switch_tier(1,now_ns(),"test DSP error");
    assert(!sessions && selected && ctx.budget.strikes==2);
    ctx.poll_at=ctx.retry_at=0;
    assert(active() && sessions==1 && ctx.fallback);
    retry("test hybrid failure",now_ns());
    assert(!sessions && !selected && !can_switch(now_ns()));
    ctx.poll_at=ctx.retry_at=0;
    assert(active() && sessions==1 && !ctx.fallback);
    before+=2;
    setenv("DECKY_FG_HYBRID_SOCKET","",1);
#endif
    assert(ftruncate(fd,0)==0 && lseek(fd,0,SEEK_SET)==0);
    dprintf(fd,"[[profile]]\nactive_in = [ \"3489700\" ]\nmultiplier = 3\nflow_scale = 0.75\n"
               "# decky: hexagon_auto = false\n# decky: target_fps = 600\n");
    ctx.poll_at=0;
    assert(active() && !ctx.target_fps && ctx.fixed && ctx.rate==3 && opens==before+1);
    retry("test fixed reconnect", now_ns());
    assert(ctx.rate == 3 && !sessions);
    setenv("DECKY_FG_VTCM","8",1);
    setenv("DECKY_FG_HVX","6",1);
    ctx.poll_at=ctx.retry_at=0;
    assert(active() && test_mib==8 && !test_l4);
    setenv("VELA_NPU","2",1);
    ctx.poll_at=0;
    assert(active() && test_mib==4 && ctx.shared_only);
    unsetenv("VELA_NPU");
    retry("test memory fallback",now_ns());
    ctx.shared_only=0;
#ifdef DECKY_HYBRID
    setenv("DECKY_FG_MODEL","4",1);
    setenv("DECKY_FG_DLL31",path,1);
#endif
    deny_open=1;
    ctx.poll_at=ctx.retry_at=0;
    assert(!active() && test_mib==8 && ctx.shared_only);
#ifdef DECKY_HYBRID
    assert(test_l4 && !ctx.fallback31);
    ctx.poll_at=ctx.retry_at=0;
    assert(!active() && test_mib==4 && test_l4 && ctx.fallback31);
#endif
    deny_open=0;
    ctx.poll_at=ctx.retry_at=0;
    assert(active() && !test_l4 && test_mib==4);
    retry("end resource test",now_ns());
    unsetenv("DECKY_FG_MODEL");
    unsetenv("DECKY_FG_DLL31");
    unsetenv("DECKY_FG_VTCM");
    unsetenv("DECKY_FG_HVX");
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
    ctx.restored = (VkFence)(uintptr_t)6;
    ctx.read_done = (VkFence)(uintptr_t)7;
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
    simulated_ns=now_ns();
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
    simulated_ns=0;
    ctx.last_input=now_ns();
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
        adapt(50000000, 60000000, ctx.rate - 1, 0, start + j * 50000000ULL);
    assert(ctx.rate == 4);
    adapt(50000000, 60000000, ctx.rate - 1, 0, start + 3000000000ULL);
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
    // Hot switch from the previous 2x cap to 40 -> 60. The answer from
    // the old mode must not leak into the new cadence.
    simulated_ns=now_ns()+25000000;
    ctx.last_input=simulated_ns-25000000;
    ctx.fifo=0;
    fd=open(path,O_WRONLY|O_TRUNC);
    assert(fd>=0);
    dprintf(fd,"[[profile]]\nactive_in = [ \"3489700\" ]\nmultiplier = 2\n# decky: target_fps = 60\n");
    close(fd);
    ctx.poll_at=0;
    unsigned missed=ctx.missed;
    for (unsigned i=0; i<160; ++i) {
        source=314+i*12;
        assert(QueuePresentKHR(queue,&info)==VK_SUCCESS);
        assert(count==1+i%2 && displayed[shown-1]==302+i*12);
        if (count==2) assert(displayed[shown-2]==296+i*12);
        simulated_ns+=25000000;
    }
    assert(ctx.rate==4 && ctx.missed==missed);
    // At sustained native FPS skip readback, then prime a fresh pair on
    // the way back down. No output from before bypass can be presented.
    for (unsigned i=0; i<120; ++i) {
        source=2234+i*12;
        assert(QueuePresentKHR(queue,&info)==VK_SUCCESS);
        simulated_ns+=10000000;
    }
    assert(ctx.cadence.bypass && displayed[shown-1]==source && borrowed_id<ctx.serial);
    for (unsigned i=0; i<20; ++i) {
        source=3674+i*12;
        simulated_ns+=33333333;
        assert(QueuePresentKHR(queue,&info)==VK_SUCCESS);
    }
    assert(!ctx.cadence.bypass && count==2 && displayed[shown-1]==3674+18*12);
    fd=open(path,O_WRONLY|O_TRUNC);
    assert(fd>=0);
    dprintf(fd,"[[profile]]\nactive_in = [ \"3489700\" ]\nmultiplier = 2\n# decky: target_fps = 120\n");
    close(fd);
    ctx.poll_at=0;
    for (unsigned i=0; i<10; ++i) {
        source=3914+i*12;
        simulated_ns+=33333333;
        assert(QueuePresentKHR(queue,&info)==VK_SUCCESS);
        assert(count==(i ? 4 : 1));
    }
    simulated_ns+=250000000;
    source=3914+10*12;
    assert(QueuePresentKHR(queue,&info)==VK_SUCCESS && count==1 && !ctx.pending_want);
    assert(displayed[shown-1]==source);
    for (unsigned i = 1; i < shown; ++i) assert(displayed[i] >= displayed[i-1]);
    unlink(path);
    puts("PASS: monotonic pixels, first present, late job, 2/3/4x, OFF, reconnect, adaptive 60/90/120 FPS");
    return 0;
}
