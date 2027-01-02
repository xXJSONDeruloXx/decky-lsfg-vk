// SPDX-License-Identifier: GPL-3.0-or-later
// Headless Adreno test. No display surface or DSP session required.
#undef NDEBUG
#include <assert.h>
#include <dlfcn.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <linux/dma-buf.h>
#include "../native/hexagon/layer.c"

// release() also tears down the worker. This staging test never opens one.
void fg_async_stop(void) {}
void fg_close(void) {}
void fg_select_hybrid(int enable) { assert(!enable); }
void fg_log(const char *line) { puts(line); }

static PFN_vkGetDeviceProcAddr proc;
static VkResult images(VkDevice dev,VkSwapchainKHR sc,uint32_t *n,VkImage *out) {
    *n=3;
    return VK_SUCCESS;
}
static PFN_vkVoidFunction dispatch(VkDevice dev,const char *name) {
    if (!strcmp(name,"vkGetSwapchainImagesKHR")) return (PFN_vkVoidFunction)images;
    return proc(dev,name);
}
static VkResult init(VkDevice dev,void *p) { return VK_SUCCESS; }

int main(void) {
    void *lib=dlopen("libvulkan.so.1",RTLD_NOW);
    assert(lib);
    proc=dlsym(lib,"vkGetDeviceProcAddr");
    Instance i={.next=dlsym(lib,"vkGetInstanceProcAddr")};
    VkApplicationInfo app={.sType=VK_STRUCTURE_TYPE_APPLICATION_INFO,.apiVersion=VK_API_VERSION_1_2};
    VkInstanceCreateInfo ci={.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,.pApplicationInfo=&app};
    assert(!VK(&i,CreateInstance)(&ci,NULL,&i.handle));
    uint32_t n=8;
    VkPhysicalDevice list[8];
    assert(!VK(&i,EnumeratePhysicalDevices)(i.handle,&n,list));
    Device d={.next=dispatch,.init=init,.dma=1};
    for (unsigned j=0;j<n;j++) {
        VkPhysicalDeviceProperties props;
        VK(&i,GetPhysicalDeviceProperties)(list[j],&props);
        if (strstr(props.deviceName,"Adreno")) d.physical=list[j];
    }
    assert(d.physical);
    VK(&i,GetPhysicalDeviceMemoryProperties)(d.physical,&d.memory);
    const char *ext[]={"VK_KHR_external_memory_fd","VK_EXT_external_memory_dma_buf"};
    float priority=0.5;
    VkDeviceQueueCreateInfo qi={.sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,.queueCount=1,.pQueuePriorities=&priority};
    VkDeviceCreateInfo di={.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,.queueCreateInfoCount=1,.pQueueCreateInfos=&qi,
        .enabledExtensionCount=2,.ppEnabledExtensionNames=ext};
    assert(!VK(&i,CreateDevice)(d.physical,&di,NULL,&d.handle));
    assert(prepare(&d,NULL,(VkExtent2D){1920,1080},1) && ctx.exported);
    VkMemoryGetFdInfoKHR info={.sType=VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR,
        .memory=ctx.memory,.handleType=VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    int fd=-1;
    assert(!VK(&d,GetMemoryFdKHR)(d.handle,&info,&fd));
    size_t len=ctx.bytes*STAGING_SLOTS;
    unsigned char *p=mmap(NULL,len,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
    assert(p!=MAP_FAILED);
    unsigned char *base=ctx.mapped;
    uint64_t t=now_ns();
    for (unsigned k=0;k<120;k++) {
        size_t src=(k%3)*ctx.bytes,dst=(3+3*(k%2))*ctx.bytes;
        base[src]=k;
        struct dma_buf_sync sync={.flags=DMA_BUF_SYNC_START|DMA_BUF_SYNC_RW};
        assert(!ioctl(fd,DMA_BUF_IOCTL_SYNC,&sync));
        assert(p[src]==k);
        p[dst]=k+1;
        sync.flags=DMA_BUF_SYNC_END|DMA_BUF_SYNC_RW;
        assert(!ioctl(fd,DMA_BUF_IOCTL_SYNC,&sync));
        assert(base[dst]==k+1);
    }
    printf("PASS: shared staging, sync %.3f ms/pair\n",(now_ns()-t)/120e6);
    munmap(p,len);
    close(fd);
    release();
    VK(&d,DestroyDevice)(d.handle,NULL);
    VK(&i,DestroyInstance)(i.handle,NULL);
}
