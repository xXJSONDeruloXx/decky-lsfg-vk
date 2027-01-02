// SPDX-License-Identifier: GPL-3.0-or-later
// Offscreen FP32 generator for the isolated game helper.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lsfg_npu_params_int.h"
#include "lsfg_npu.h"

#define LOAD(f) PFN_##f f = (PFN_##f)dlsym(lib,#f); if (!f) return 0
#define VK(call) do { VkResult r=(call); if(r) { fprintf(stderr,"Vulkan line %d: %d\n",__LINE__,r); return 0; } } while(0)
#define INFO(t) .sType=VK_STRUCTURE_TYPE_##t
static int memory_type(VkPhysicalDeviceMemoryProperties *m, uint32_t bits, unsigned flags) {
    for (unsigned i=0;i<m->memoryTypeCount;i++)
        if ((bits & (1u<<i)) && (m->memoryTypes[i].propertyFlags & flags)==flags) return i;
    return -1;
}

#include "live.h"
#include <sys/ioctl.h>
#include <linux/dma-buf.h>
#include <errno.h>

static int sync_cpu(int fd,unsigned flags) {
    if (fd<0) return 1;
    struct dma_buf_sync sync={.flags=flags};
    int rc;
    do rc=ioctl(fd,DMA_BUF_IOCTL_SYNC,&sync); while (rc && errno==EINTR);
    return rc==0;
}

static int copy_result(Live *live,uint8_t *dst,const uint8_t *src,size_t stride,size_t bytes,int j) {
    if (!sync_cpu(live->dma,DMA_BUF_SYNC_START|DMA_BUF_SYNC_WRITE)) return 0;
    rgba(dst+j*bytes,src+(j&1)*stride,bytes,live->bgra);
    return sync_cpu(live->dma,DMA_BUF_SYNC_END|DMA_BUF_SYNC_WRITE);
}

static uint8_t *read_resource(const char *path,unsigned id,size_t expected,const uint8_t **code,size_t *bytes) {
    if (!path) return NULL;
    FILE *f=fopen(path,"rb");
    if (!f) return NULL;
    long size=fseek(f,0,SEEK_END)?0:ftell(f);
    rewind(f);
    uint8_t *dll=size>0 && size<=67108864?malloc(size):NULL;
    if (!dll || fread(dll,1,size,f)!=(size_t)size ||
        lnp_pe_resource(dll,size,id,code,bytes,NULL) ||
        *bytes!=expected || (uintptr_t)*code%4 || memcmp(*code,"\x03\x02\x23\x07",4)) {
        free(dll);
        dll=NULL;
    }
    fclose(f);
    return dll;
}

static uint8_t *load_shader(int is4,const uint8_t **code,size_t *bytes) {
    return read_resource(getenv("DECKY_FG_VK_DLL"),is4?103:1,is4?10188:4944,code,bytes);
}

#include "pyramid.h"

int check_shader(int is4) {
    const uint8_t *code;
    size_t bytes;
    uint8_t *dll=load_shader(is4,&code,&bytes);
    if (!dll) return 0;
    free(dll);
    return 1;
}

static int process(Live *live,unsigned w,unsigned h,const uint8_t **maps) {
    unsigned fw=live->fw,fh=live->fh;
    int is4=live->is4,last=is4?12:7;
    const uint8_t *code;
    size_t bytes;
    uint8_t *dll=load_shader(is4,&code,&bytes);
    if (!dll) return 0;
    void *lib=dlopen("libvulkan.so.1",RTLD_NOW);
    if (!lib) return 0;
    LOAD(vkCreateInstance); LOAD(vkEnumeratePhysicalDevices); LOAD(vkGetPhysicalDeviceProperties);
    LOAD(vkGetPhysicalDeviceFeatures2); LOAD(vkEnumerateDeviceExtensionProperties);
    LOAD(vkGetPhysicalDeviceQueueFamilyProperties); LOAD(vkGetPhysicalDeviceMemoryProperties);
    LOAD(vkCreateDevice); LOAD(vkGetDeviceQueue); LOAD(vkCreateCommandPool); LOAD(vkAllocateCommandBuffers);
    LOAD(vkBeginCommandBuffer); LOAD(vkCreateBuffer); LOAD(vkGetBufferMemoryRequirements);
    LOAD(vkAllocateMemory); LOAD(vkBindBufferMemory); LOAD(vkMapMemory); LOAD(vkCreateImage);
    LOAD(vkGetImageMemoryRequirements); LOAD(vkBindImageMemory); LOAD(vkCreateImageView);
    LOAD(vkCmdPipelineBarrier); LOAD(vkCmdCopyBufferToImage); LOAD(vkCreateSampler);
    LOAD(vkCreateDescriptorPool); LOAD(vkCreateDescriptorSetLayout); LOAD(vkAllocateDescriptorSets);
    LOAD(vkUpdateDescriptorSets); LOAD(vkCreateShaderModule); LOAD(vkCreatePipelineLayout);
    LOAD(vkCreateComputePipelines); LOAD(vkCmdBindPipeline); LOAD(vkCmdBindDescriptorSets);
    LOAD(vkCmdDispatch); LOAD(vkCmdCopyImageToBuffer); LOAD(vkEndCommandBuffer);
    LOAD(vkCreateFence); LOAD(vkDestroyFence); LOAD(vkWaitForFences); LOAD(vkResetFences);
    LOAD(vkQueueSubmit); LOAD(vkQueueWaitIdle); LOAD(vkDestroyDevice); LOAD(vkDestroyInstance);
    LOAD(vkDestroyPipeline); LOAD(vkDestroyShaderModule); LOAD(vkDestroyPipelineLayout);
    LOAD(vkDestroyDescriptorPool); LOAD(vkDestroyDescriptorSetLayout); LOAD(vkDestroyCommandPool);
    LOAD(vkDestroySampler); LOAD(vkDestroyImageView); LOAD(vkDestroyImage); LOAD(vkFreeMemory);
    LOAD(vkDestroyBuffer); LOAD(vkUnmapMemory);
    VkImage textures[13]={0};
    VkDeviceMemory allocations[13]={0};
    VkInstance ins;
    VkApplicationInfo app={INFO(APPLICATION_INFO),.apiVersion=VK_API_VERSION_1_2};
    VK(vkCreateInstance(&(VkInstanceCreateInfo){INFO(INSTANCE_CREATE_INFO),.pApplicationInfo=&app},NULL,&ins));
    VkPhysicalDevice gpus[8],gpu=NULL;
    uint32_t n=8;
    VK(vkEnumeratePhysicalDevices(ins,&n,gpus));
    for (unsigned i=0;i<n;i++) {
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(gpus[i],&props);
        if (strstr(props.deviceName,"Adreno")) { gpu=gpus[i]; printf("GPU: %s\n",props.deviceName); break; }
    }
    if (!gpu) return 0;
    VkPhysicalDeviceMemoryProperties mem;
    vkGetPhysicalDeviceMemoryProperties(gpu,&mem);
    VkQueueFamilyProperties families[16];
    n=16;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu,&n,families);
    unsigned q=0;
    while(q<n && !(families[q].queueFlags&VK_QUEUE_COMPUTE_BIT)) q++;
    if (q==n) return 0;
    float priority=0.5f;
    VkDeviceQueueCreateInfo qi={INFO(DEVICE_QUEUE_CREATE_INFO),.queueFamilyIndex=q,.queueCount=1,.pQueuePriorities=&priority};
    VkDevice dev;
    // The helper owns this device. Do not change the game's Vulkan features.
    // Round-up dispatches (including 1080p) can include partial workgroups.
    VkExtensionProperties extensions[512];
    uint32_t num=512;
    VK(vkEnumerateDeviceExtensionProperties(gpu,NULL,&num,extensions));
    int robust2=0,compression=0,robust1=0;
    for (unsigned i=0;i<num;i++) {
        const char *name=extensions[i].extensionName;
        robust2|=!strcmp(name,VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);
        robust1|=!strcmp(name,VK_EXT_IMAGE_ROBUSTNESS_EXTENSION_NAME);
        compression|=!strcmp(name,VK_EXT_IMAGE_COMPRESSION_CONTROL_EXTENSION_NAME);
    }
    VkPhysicalDeviceRobustness2FeaturesEXT robust={INFO(PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT)};
    VkPhysicalDeviceImageRobustnessFeatures image={INFO(PHYSICAL_DEVICE_IMAGE_ROBUSTNESS_FEATURES)};
    VkPhysicalDeviceImageCompressionControlFeaturesEXT control={INFO(PHYSICAL_DEVICE_IMAGE_COMPRESSION_CONTROL_FEATURES_EXT)};
    VkPhysicalDeviceFeatures2 supported={INFO(PHYSICAL_DEVICE_FEATURES_2)};
    if (robust2) { robust.pNext=supported.pNext; supported.pNext=&robust; }
    if (robust1) { image.pNext=supported.pNext; supported.pNext=&image; }
    if (compression) { control.pNext=supported.pNext; supported.pNext=&control; }
    vkGetPhysicalDeviceFeatures2(gpu,&supported);
    VkPhysicalDeviceFeatures enabled={
        .robustBufferAccess=supported.features.robustBufferAccess,
        .shaderStorageImageWriteWithoutFormat=supported.features.shaderStorageImageWriteWithoutFormat,
        .shaderStorageImageExtendedFormats=supported.features.shaderStorageImageExtendedFormats,
        .shaderImageGatherExtended=supported.features.shaderImageGatherExtended,
        .shaderSampledImageArrayDynamicIndexing=supported.features.shaderSampledImageArrayDynamicIndexing};
    const char *names[2];
    VkDeviceCreateInfo device={INFO(DEVICE_CREATE_INFO),.queueCreateInfoCount=1,
        .pQueueCreateInfos=&qi,.pEnabledFeatures=&enabled,.ppEnabledExtensionNames=names};
    if (robust.robustImageAccess2) {
        names[device.enabledExtensionCount++]=VK_EXT_ROBUSTNESS_2_EXTENSION_NAME;
        robust.pNext=NULL;
        robust.nullDescriptor=VK_FALSE;
        robust.robustBufferAccess2 &= enabled.robustBufferAccess;
        device.pNext=&robust;
        fg_log("Tier 1 robustImageAccess2 enabled");
    } else if (image.robustImageAccess) {
        names[device.enabledExtensionCount++]=VK_EXT_IMAGE_ROBUSTNESS_EXTENSION_NAME;
        image.pNext=NULL;
        device.pNext=&image;
        fg_log("Tier 1 robustImageAccess enabled");
    } else fg_log("Tier 1 driver lacks optional robust image access");
    // Both passes write complete tiles, including partial groups at the edges.
    const char *cpu=getenv("DECKY_FG_CPU_PYRAMID");
    int want_mip=(robust.robustImageAccess2 || image.robustImageAccess) &&
        (is4 || (enabled.shaderStorageImageExtendedFormats && (fw<w || fh<h))) &&
        !(cpu && !strcmp(cpu,"1"));
    if (is4 && want_mip) {
        LOAD(vkGetPhysicalDeviceFormatProperties);
        VkFormatProperties fmt;
        vkGetPhysicalDeviceFormatProperties(gpu,VK_FORMAT_R8G8B8A8_UNORM,&fmt);
        VkFormatFeatureFlags need=VK_FORMAT_FEATURE_BLIT_SRC_BIT|VK_FORMAT_FEATURE_BLIT_DST_BIT|
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        want_mip=(fmt.optimalTilingFeatures&need)==need;
    }
    VkImageCompressionControlEXT plain={INFO(IMAGE_COMPRESSION_CONTROL_EXT),
        .flags=VK_IMAGE_COMPRESSION_DISABLED_EXT};
    if (control.imageCompressionControl) {
        names[device.enabledExtensionCount++]=VK_EXT_IMAGE_COMPRESSION_CONTROL_EXTENSION_NAME;
        control.pNext=(void*)device.pNext;
        device.pNext=&control;
    }
    VK(vkCreateDevice(gpu,&device,NULL,&dev));
    VkQueue queue;
    vkGetDeviceQueue(dev,q,0,&queue);
    VkCommandPool pool;
    VK(vkCreateCommandPool(dev,&(VkCommandPoolCreateInfo){INFO(COMMAND_POOL_CREATE_INFO),.queueFamilyIndex=q},NULL,&pool));
    VkCommandBuffer cmd;
    VK(vkAllocateCommandBuffers(dev,&(VkCommandBufferAllocateInfo){INFO(COMMAND_BUFFER_ALLOCATE_INFO),.commandPool=pool,.commandBufferCount=1},&cmd));
    VK(vkBeginCommandBuffer(cmd,&(VkCommandBufferBeginInfo){INFO(COMMAND_BUFFER_BEGIN_INFO)}));
    VkBuffer buf;
    // A second readback slot lets the CPU consume output j while the GPU
    // produces j+1. Size the extra slot to the swapchain, not a fixed 1080p.
    size_t stride=((size_t)w*h*4+255)&~(size_t)255;
    size_t capacity=(32<<20)+stride;
    VK(vkCreateBuffer(dev,&(VkBufferCreateInfo){INFO(BUFFER_CREATE_INFO),.size=capacity,
        .usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT},NULL,&buf));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(dev,buf,&req);
    VkDeviceMemory staging;
    unsigned host=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    int type=memory_type(&mem,req.memoryTypeBits,host|VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (type<0) type=memory_type(&mem,req.memoryTypeBits,host);
    if (type<0) return 0;
    VK(vkAllocateMemory(dev,&(VkMemoryAllocateInfo){INFO(MEMORY_ALLOCATE_INFO),.allocationSize=req.size,.memoryTypeIndex=type},NULL,&staging));
    VK(vkBindBufferMemory(dev,buf,staging,0));
    uint8_t *data;
    VK(vkMapMemory(dev,staging,0,capacity,0,(void**)&data));
    struct { float t; uint32_t current,transfer,space; float scale,threshold; } params={0.5f,1,0,0,1,0.5f};
    params.scale=(float)w/fw;
    size_t offsets[13]={0};
    memcpy(data,&params,sizeof params);
    VkDescriptorBufferInfo uniform={buf,0,sizeof params};
    const unsigned bindings4[]={0,1,3,4,44,58,94,106,70,82,108,28,109};
    const unsigned counts4[]={1,1,1,1,10,10,3,3,10,10,1,1,1};
    const unsigned bindings3[]={0,1,3,4,34,44,54,55}, counts3[]={1,1,1,1,7,3,3,1};
    const unsigned *bindings=is4?bindings4:bindings3,*counts=is4?counts4:counts3;
    VkDescriptorSetLayoutBinding layout[13]={0};
    VkWriteDescriptorSet writes[13]={0};
    VkDescriptorImageInfo images[13][10]={0};
    VkImage target=NULL;
    VkBufferImageCopy result={0},regions[13]={0};
    size_t offset=256;
    for (int i=0;i<=last;i++) {
        VkDescriptorType kind=i==0?VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:i<3?VK_DESCRIPTOR_TYPE_SAMPLER:
            i==last?VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        layout[i]=(VkDescriptorSetLayoutBinding){bindings[i],kind,counts[i],VK_SHADER_STAGE_COMPUTE_BIT,NULL};
        writes[i]=(VkWriteDescriptorSet){INFO(WRITE_DESCRIPTOR_SET),.dstBinding=bindings[i],.descriptorCount=counts[i],
            .descriptorType=kind,.pBufferInfo=&uniform,.pImageInfo=images[i]};
        if (!i) continue;
        if (i<3) {
            VkSamplerAddressMode mode=i==1?VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER:VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            VK(vkCreateSampler(dev,&(VkSamplerCreateInfo){INFO(SAMPLER_CREATE_INFO),.magFilter=VK_FILTER_LINEAR,
                .minFilter=VK_FILTER_LINEAR,.addressModeU=mode,.addressModeV=mode,.addressModeW=mode},NULL,&images[i][0].sampler));
            continue;
        }
        unsigned layers=(i==3 || (i>=8 && i<=10))?2:1;
        unsigned div=(i==3 || i==last)?1:i==11?2:4;
        unsigned x=div==1?w:(fw+div-1)/div,y=div==1?h:(fh+div-1)/div,bpp=i==11?1:(i>=8 && i<=10)?2:4;
        VkFormat fmt=i==11?VK_FORMAT_R8_UNORM:bpp==2?VK_FORMAT_R16_SFLOAT:
            div==4?VK_FORMAT_R16G16_SFLOAT:VK_FORMAT_R8G8B8A8_UNORM;
        if (!is4 && div==4) { bpp=8; fmt=VK_FORMAT_R16G16B16A16_SFLOAT; }
        VkImage image;
        VkExtent3D extent={x,y,1};
        VkImageCreateInfo ci={INFO(IMAGE_CREATE_INFO),.imageType=VK_IMAGE_TYPE_2D,.format=fmt,
            .extent=extent,.mipLevels=1,.arrayLayers=layers,.samples=VK_SAMPLE_COUNT_1_BIT,
            .usage=i==last?VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT:
                         VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT};
        // Avoid compression metadata for private images shared between the
        // transfer and compute stages. Leave swapchain images untouched.
        if (control.imageCompressionControl) ci.pNext=&plain;
        if (i==3 && is4 && want_mip) ci.usage|=VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        VkResult created=vkCreateImage(dev,&ci,NULL,&image);
        if (ci.pNext && (created==VK_ERROR_COMPRESSION_EXHAUSTED_EXT ||
                         created==VK_ERROR_FORMAT_NOT_SUPPORTED)) {
            ci.pNext=NULL;
            created=vkCreateImage(dev,&ci,NULL,&image);
        }
        if (created && i==3 && is4 && want_mip) {
            want_mip=0;
            ci.usage&=~VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            created=vkCreateImage(dev,&ci,NULL,&image);
        }
        VK(created);
        if (i==3 && ci.pNext) fg_log("Tier 1 uncompressed original images");
        vkGetImageMemoryRequirements(dev,image,&req);
        VkDeviceMemory backing;
        type=memory_type(&mem,req.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (type<0) return 0;
        VK(vkAllocateMemory(dev,&(VkMemoryAllocateInfo){INFO(MEMORY_ALLOCATE_INFO),.allocationSize=req.size,.memoryTypeIndex=type},NULL,&backing));
        VK(vkBindImageMemory(dev,image,backing,0));
        textures[i]=image;
        allocations[i]=backing;
        VkImageSubresourceRange range={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,layers};
        VkImageView view;
        VK(vkCreateImageView(dev,&(VkImageViewCreateInfo){INFO(IMAGE_VIEW_CREATE_INFO),.image=image,
            .viewType=layers==2?VK_IMAGE_VIEW_TYPE_2D_ARRAY:VK_IMAGE_VIEW_TYPE_2D,.format=fmt,.subresourceRange=range},NULL,&view));
        for (unsigned j=0;j<counts[i];j++) images[i][j]=(VkDescriptorImageInfo){NULL,view,VK_IMAGE_LAYOUT_GENERAL};
        VkImageMemoryBarrier barrier={INFO(IMAGE_MEMORY_BARRIER),.newLayout=VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,
            .image=image,.subresourceRange=range,.dstAccessMask=i==last?VK_ACCESS_SHADER_WRITE_BIT:VK_ACCESS_TRANSFER_WRITE_BIT};
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,0,NULL,0,NULL,1,&barrier);
        VkBufferImageCopy region={.bufferOffset=offset,.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,layers},.imageExtent=extent};
        if (offset+x*y*bpp*layers>capacity-stride) return 0;
        if (i==last) { target=image; result=region; break; }
        offsets[i]=offset;
        regions[i]=region;
        offset=(offset+(size_t)x*y*bpp*layers+255)&~(size_t)255;
    }
    VkDescriptorSetLayout setLayout;
    VK(vkCreateDescriptorSetLayout(dev,&(VkDescriptorSetLayoutCreateInfo){INFO(DESCRIPTOR_SET_LAYOUT_CREATE_INFO),
        .bindingCount=last+1,.pBindings=layout},NULL,&setLayout));
    VkDescriptorPoolSize sizes[]={{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1},{VK_DESCRIPTOR_TYPE_SAMPLER,2},
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,49},{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,1}};
    VkDescriptorPool dp;
    VK(vkCreateDescriptorPool(dev,&(VkDescriptorPoolCreateInfo){INFO(DESCRIPTOR_POOL_CREATE_INFO),.maxSets=1,.poolSizeCount=4,.pPoolSizes=sizes},NULL,&dp));
    VkDescriptorSet set;
    VK(vkAllocateDescriptorSets(dev,&(VkDescriptorSetAllocateInfo){INFO(DESCRIPTOR_SET_ALLOCATE_INFO),
        .descriptorPool=dp,.descriptorSetCount=1,.pSetLayouts=&setLayout},&set));
    for (int i=0;i<=last;i++) writes[i].dstSet=set;
    vkUpdateDescriptorSets(dev,last+1,writes,0,NULL);
    VkPipelineLayout pl;
    VK(vkCreatePipelineLayout(dev,&(VkPipelineLayoutCreateInfo){INFO(PIPELINE_LAYOUT_CREATE_INFO),.setLayoutCount=1,.pSetLayouts=&setLayout},NULL,&pl));
    VkShaderModule module;
    VK(vkCreateShaderModule(dev,&(VkShaderModuleCreateInfo){INFO(SHADER_MODULE_CREATE_INFO),.codeSize=bytes,.pCode=(const uint32_t*)code},NULL,&module));
    free(dll);
    VkPipeline pipe;
    VK(vkCreateComputePipelines(dev,NULL,1,&(VkComputePipelineCreateInfo){INFO(COMPUTE_PIPELINE_CREATE_INFO),.layout=pl,
        .stage={INFO(PIPELINE_SHADER_STAGE_CREATE_INFO),.stage=VK_SHADER_STAGE_COMPUTE_BIT,.module=module,.pName="main"}},NULL,&pipe));
    // Transition each image once. Subsequent submissions preserve the previous
    // original in its array layer. The first output after a gap restores both.
    VK(vkEndCommandBuffer(cmd));
    VK(vkQueueSubmit(queue,1,&(VkSubmitInfo){INFO(SUBMIT_INFO),.commandBufferCount=1,.pCommandBuffers=&cmd},NULL));
    VK(vkQueueWaitIdle(queue));
    VkCommandBuffer passes[6];
    VK(vkAllocateCommandBuffers(dev,&(VkCommandBufferAllocateInfo){INFO(COMMAND_BUFFER_ALLOCATE_INFO),
        .commandPool=pool,.commandBufferCount=6},passes));
    for (int pass=0;pass<6;pass++) {
        cmd=passes[pass];
        VK(vkBeginCommandBuffer(cmd,&(VkCommandBufferBeginInfo){INFO(COMMAND_BUFFER_BEGIN_INFO)}));
        // 0/1 replace that layer, 2 restores the pair, 3..5 synthesize timestamps.
        if (pass<3) {
            VkBufferImageCopy region=regions[3];
            if (pass<2) {
                region.imageSubresource.baseArrayLayer=pass;
                region.imageSubresource.layerCount=1;
                region.bufferOffset+=(size_t)pass*w*h*4;
            }
            vkCmdCopyBufferToImage(cmd,buf,textures[3],VK_IMAGE_LAYOUT_GENERAL,1,&region);
            VK(vkEndCommandBuffer(cmd));
            continue;
        }
        if (!is4 || pass==3)
            for (int i=4;i<last;i++)
                vkCmdCopyBufferToImage(cmd,buf,textures[i],VK_IMAGE_LAYOUT_GENERAL,1,&regions[i]);
        VkMemoryBarrier barrier={INFO(MEMORY_BARRIER),.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,.dstAccessMask=VK_ACCESS_SHADER_READ_BIT};
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&barrier,0,NULL,0,NULL);
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipe);
        vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pl,0,1,&set,0,NULL);
        vkCmdDispatch(cmd,(w+15)/16,(h+15)/16,1);
        barrier.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&barrier,0,NULL,0,NULL);
        result.bufferOffset=offset+(pass==4?stride:0);
        vkCmdCopyImageToBuffer(cmd,target,VK_IMAGE_LAYOUT_GENERAL,buf,1,&result);
        barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&barrier,0,NULL,0,NULL);
        VK(vkEndCommandBuffer(cmd));
    }
    // All synthesis passes use this private queue. A single reusable
    // fence covers the preceding upload and this pass's readback.
    VkFence complete;
    VK(vkCreateFence(dev,&(VkFenceCreateInfo){INFO(FENCE_CREATE_INFO)},NULL,&complete));
    Pyramid mip={0};
    int gpu_mip=want_mip && mip_init(&mip,live,lib,dev,&mem,q,images[2][0].sampler,
                                    textures[3],w,h,buf,offsets[4],capacity);
    if (!gpu_mip) mip_destroy(lib,dev,&mip);
    fg_log(gpu_mip ? (is4 ? "GPU pyramid: Vulkan blit + lsfg-vk.dll 101" :
                            "GPU pyramid: Lossless.dll 304") :
           want_mip ? "GPU pyramid unavailable, using CPU NEON" : "CPU NEON pyramid");
    int resident=0;
    uint8_t *base=live->shared;
    int ready=1,ok=1;
    unsigned frame=0;
    if (!gpu_mip) fg_log("Tier 1 overlapped original upload");
    fg_log(is4?"Tier 1 LSFG 4 ready":"Tier 1 LSFG 3.1 ready");
    if (send(live->sock,&ready,sizeof ready,MSG_NOSIGNAL)!=sizeof ready) return 0;
    for (;;) {
        int request[4];
        if (recv(live->sock,request,sizeof request,0)!=sizeof request) break;
        int count=request[0], bgra=request[1];
        if (count<0 || count>3) { ok=0; break; }
        size_t bytes=(size_t)w*h*4;
        if (live->dma>=0 && ((unsigned)request[2]>=3 || (request[3]!=3 && request[3]!=6))) return 0;
        if (live->dma<0 && (request[2]!=0 || request[3]!=1)) return 0;
        live->shared=base+request[2]*bytes;
        uint8_t *output=base+request[3]*bytes;
        if (!sync_cpu(live->dma,DMA_BUF_SYNC_START|DMA_BUF_SYNC_READ)) return 0;
        // Keep both originals in mapped Vulkan staging, replacing only the older one.
        params.current=frame&1;
        live->bgra=bgra;
        if (gpu_mip) {
            rgba(data+offsets[3]+params.current*bytes,live->shared,bytes,bgra);
            if (!sync_cpu(live->dma,DMA_BUF_SYNC_END|DMA_BUF_SYNC_READ)) return 0;
            if (!is4) {
                // Resource 304 uses a distinct 32-byte block. Its sixth
                // member starts at byte 24 (the first member is a uint2).
                float mip_uniform[8]={[6]=params.scale};
                memcpy(data,mip_uniform,sizeof mip_uniform);
            }
            VkCommandBuffer cmds[]={passes[params.current],mip.run[params.current]};
            VK(vkQueueSubmit(queue,1,&(VkSubmitInfo){INFO(SUBMIT_INFO),.commandBufferCount=2,
                .pCommandBuffers=cmds},complete));
            VK(vkWaitForFences(dev,1,&complete,VK_TRUE,UINT64_MAX));
            VK(vkResetFences(dev,1,&complete));
            mip_copy(&mip,live,data);
        } else pyramid(live,w,h);
        lsfg_npu_msg done={0};
        uint32_t ts=!is4 && count>1?LSFG_NPU_TS(1,count+1):0;
        if (!lsfg_npu_send_ts(live->npu,is4?LSFG_NPU_PLAN_L4:LSFG_NPU_PLAN_MOTION,frame,ts,0,0)) return 0;
        // Send the original to Adreno before waiting on the DSP. The maps
        // and uniforms occupy separate ranges of coherent staging memory.
        if (!gpu_mip) {
            rgba(data+offsets[3]+params.current*bytes,live->shared,bytes,bgra);
            if (!sync_cpu(live->dma,DMA_BUF_SYNC_END|DMA_BUF_SYNC_READ)) return 0;
        }
        int uploading=!gpu_mip && count && frame;
        if (uploading) {
            cmd=passes[resident?params.current:2];
            VK(vkQueueSubmit(queue,1,&(VkSubmitInfo){INFO(SUBMIT_INFO),.commandBufferCount=1,.pCommandBuffers=&cmd},NULL));
        }
        if (!lsfg_npu_recv(live->npu,250,&done) || done.status!=ts) {
            if (uploading) vkQueueWaitIdle(queue);
            fg_log("Hybrid motion failed");
            ok=0;
            break;
        }
        if (!done.has_motion || !frame || (!is4 && done.history<3)) count=0;
        // A warmup response can suppress synthesis. Drain its pending upload
        // before this staging slot or command buffer can be reused.
        if (uploading && !count) VK(vkQueueWaitIdle(queue));
        if (count && is4) {
            for (int k=0;k<11;k++) {
                int level;
                uint32_t channels,bpc;
                lsfg_npu_l4_form(k,&level,&channels,&bpc);
                unsigned x=lsfg_npu_l4_size(fw,level),y=lsfg_npu_l4_size(fh,level);
                unsigned row=x*channels*bpc,pitch=lsfg_npu_l4_pitch(x,channels*bpc);
                const int binding[]={4,5,6,7,8,9,8,9,10,10,11};
                const int layer[]={0,0,0,0,0,0,1,1,0,1,0};
                const VkBufferImageCopy *region=&regions[binding[k]];
                if (x!=region->imageExtent.width || y!=region->imageExtent.height ||
                    layer[k]>=region->imageSubresource.layerCount || row>pitch) {
                    vkQueueWaitIdle(queue);
                    fg_log("Tier 1 motion map dimensions do not match Vulkan texture");
                    return 0;
                }
                uint8_t *dst=data+offsets[binding[k]]+layer[k]*y*row;
                for (unsigned j=0;j<y;j++) memcpy(dst+j*row,maps[k]+j*pitch,row);
            }
        }
        for (int j=0;j<count;j++) {
            if (!is4) {
                if (j) {
                    if (!lsfg_npu_recv(live->npu,250,&done) || done.status!=ts || !done.has_motion)
                        return 0;
                }
                for (int k=0;k<3;k++)
                    memcpy(data+offsets[4+k],maps[k],((fw+3)/4)*((fh+3)/4)*8);
            }
            params.t=(float)(j+1)/(count+1);
            memcpy(data,&params,sizeof params);
            cmd=passes[3+j];
            VK(vkQueueSubmit(queue,1,&(VkSubmitInfo){INFO(SUBMIT_INFO),.commandBufferCount=1,.pCommandBuffers=&cmd},complete));
            // Only the copied maps are read by this submission. The DSP can
            // overwrite its own maps for the next timestamp while Adreno works.
            int sent=1;
            if (!is4 && j+1<count) {
                ts=LSFG_NPU_TS(j+2,count+1);
                sent=lsfg_npu_send_ts(live->npu,LSFG_NPU_PLAN_AGAIN,frame,ts,0,0);
            }
            // The previous submit has completed and its readback slot is
            // distinct from this one. Only the last copy must wait here.
            if (j && !copy_result(live,output,data+offset,stride,bytes,j-1)) {
                vkQueueWaitIdle(queue);
                ok=0;
                break;
            }
            VK(vkWaitForFences(dev,1,&complete,VK_TRUE,UINT64_MAX));
            VK(vkResetFences(dev,1,&complete));
            if (!sent) return 0;
        }
        if (!ok) break;
        if (count && !copy_result(live,output,data+offset,stride,bytes,count-1)) return 0;
        resident=count>0;
        ++frame;
        if (send(live->sock,&count,sizeof count,MSG_NOSIGNAL)!=sizeof count) break;
    }
    mip_destroy(lib,dev,&mip);
    vkDestroyFence(dev,complete,NULL);
    vkDestroyCommandPool(dev,pool,NULL);
    vkDestroyPipeline(dev,pipe,NULL);
    vkDestroyShaderModule(dev,module,NULL);
    vkDestroyPipelineLayout(dev,pl,NULL);
    vkDestroyDescriptorPool(dev,dp,NULL);
    vkDestroyDescriptorSetLayout(dev,setLayout,NULL);
    for (int i=1;i<=2;i++) vkDestroySampler(dev,images[i][0].sampler,NULL);
    for (int i=3;i<=last;i++) {
        vkDestroyImageView(dev,images[i][0].imageView,NULL);
        vkDestroyImage(dev,textures[i],NULL);
        vkFreeMemory(dev,allocations[i],NULL);
    }
    vkUnmapMemory(dev,staging);
    vkDestroyBuffer(dev,buf,NULL);
    vkFreeMemory(dev,staging,NULL);
    vkDestroyDevice(dev,NULL);
    vkDestroyInstance(ins,NULL);
    dlclose(lib);
    return ok;
}
