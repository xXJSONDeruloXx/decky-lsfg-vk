// SPDX-License-Identifier: GPL-3.0-or-later
// Optional Tier 1 preprocessing. All shader bytes belong to the user's DLLs.
// Only the tested resource layouts are accepted. Unknown versions use NEON.
typedef struct {
    VkCommandPool pool;
    VkCommandBuffer run[2];
    VkPipeline pipeline;
    VkPipelineLayout layout;
    VkShaderModule shader;
    VkDescriptorSetLayout bindings;
    VkDescriptorPool descriptors;
    VkImage images[10];
    VkImageView views[10], input[2];
    VkDeviceMemory memory[10];
    VkBufferImageCopy copy[10];
    unsigned levels;
} Pyramid;

static const lsfg_npu_region *mip_regions(Live *live) {
    const lsfg_npu_msg *x=lsfg_npu_layout(live->npu);
    return live->is4 ? x->l4_mip : x->mip;
}

// Only native SPIR-V layouts are supported. LSFG 4 builds level zero
// with a linear blit and never requires the public DLL's DXBC resource 401.
typedef struct {
    const char *env;
    unsigned resource;
    size_t bytes;
    uint32_t fingerprint;
} MipShader;

static int mip_shader(void *lib,VkDevice dev,Pyramid *p,int l4) {
    static const MipShader scaled31={"DECKY_FG_DLL",304,8196,0x7ae50db2u};
    static const MipShader reduce4={"DECKY_FG_VK_DLL",101,3780,0xb21ccf5du};
    const MipShader *spec=l4?&reduce4:&scaled31;
    LOAD(vkCreateShaderModule);
    const uint8_t *code;
    size_t bytes;
    uint8_t *dll=read_resource(getenv(spec->env),spec->resource,spec->bytes,&code,&bytes);
    if (!dll) return 0;
    // Version fingerprint, not an authenticity check. Binding numbers and
    // the uniform block below are specific to these two SPIR-V modules.
    uint32_t id=2166136261u;
    for (size_t i=0;i<bytes;i++) id=(id^code[i])*16777619u;
    int ok=id==spec->fingerprint &&
        vkCreateShaderModule(dev,&(VkShaderModuleCreateInfo){INFO(SHADER_MODULE_CREATE_INFO),
            .codeSize=bytes,.pCode=(const uint32_t*)code},NULL,&p->shader)==VK_SUCCESS;
    free(dll);
    return ok;
}

static int mip_init(Pyramid *p,Live *live,void *lib,VkDevice dev,
                    VkPhysicalDeviceMemoryProperties *mem,unsigned family,VkSampler clamp,
                    VkImage original,unsigned w,unsigned h,VkBuffer buffer,size_t offset,size_t capacity) {
    int l4=live->is4;
    const lsfg_npu_region *regions=mip_regions(live);
    p->levels=l4?lsfg_npu_l4_levels(live->fw,live->fh):LSFG_NPU_LEVELS;
    // The LSFG 4 shader reduces one RGBA image to three successive levels per dispatch.
    unsigned passes=l4?(p->levels-1+2)/3:2;
    unsigned images=l4?1+3*passes:7;
    if (!passes || images>10 || !mip_shader(lib,dev,p,l4)) return 0;

    LOAD(vkCreateDescriptorSetLayout); LOAD(vkCreatePipelineLayout); LOAD(vkCreateComputePipelines);
    LOAD(vkCreateDescriptorPool); LOAD(vkAllocateDescriptorSets); LOAD(vkUpdateDescriptorSets);
    LOAD(vkCreateImage); LOAD(vkGetImageMemoryRequirements); LOAD(vkAllocateMemory);
    LOAD(vkBindImageMemory); LOAD(vkCreateImageView); LOAD(vkCreateCommandPool);
    LOAD(vkAllocateCommandBuffers); LOAD(vkBeginCommandBuffer); LOAD(vkEndCommandBuffer);
    LOAD(vkCmdBindPipeline); LOAD(vkCmdBindDescriptorSets); LOAD(vkCmdPipelineBarrier);
    LOAD(vkCmdBlitImage); LOAD(vkCmdDispatch); LOAD(vkCmdCopyImageToBuffer);

    VkImageSubresourceRange one={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    VkImageViewCreateInfo view={INFO(IMAGE_VIEW_CREATE_INFO),.viewType=VK_IMAGE_VIEW_TYPE_2D,
        .format=VK_FORMAT_R8G8B8A8_UNORM,.image=original,.subresourceRange=one};
    if (!l4) for (unsigned i=0;i<2;i++) {
        view.subresourceRange.baseArrayLayer=i;
        VK(vkCreateImageView(dev,&view,NULL,&p->input[i]));
    }
    view.subresourceRange=one;
    view.format=l4?VK_FORMAT_R8G8B8A8_UNORM:VK_FORMAT_R8_UNORM;
    for (unsigned i=0;i<images;i++) {
        unsigned x=l4?lsfg_npu_l4_size(live->fw,i):live->fw>>i;
        unsigned y=l4?lsfg_npu_l4_size(live->fh,i):live->fh>>i;
        if (!x || !y || (i<p->levels && (regions[i].w!=x || regions[i].h!=y))) return 0;
        VkExtent3D extent={x,y,1};
        VkImageCreateInfo image={INFO(IMAGE_CREATE_INFO),.imageType=VK_IMAGE_TYPE_2D,
            .format=view.format,.extent=extent,.mipLevels=1,.arrayLayers=1,.samples=VK_SAMPLE_COUNT_1_BIT,
            .usage=VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|
                   (l4?VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT:0)};
        VK(vkCreateImage(dev,&image,NULL,&p->images[i]));
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(dev,p->images[i],&req);
        int type=memory_type(mem,req.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (type<0) return 0;
        VK(vkAllocateMemory(dev,&(VkMemoryAllocateInfo){INFO(MEMORY_ALLOCATE_INFO),
           .allocationSize=req.size,.memoryTypeIndex=type},NULL,&p->memory[i]));
        VK(vkBindImageMemory(dev,p->images[i],p->memory[i],0));
        view.image=p->images[i];
        VK(vkCreateImageView(dev,&view,NULL,&p->views[i]));
        // Motion staging and output slots are idle until the DSP has consumed
        // this pyramid. Reuse their bytes without touching either original.
        unsigned pitch=l4?lsfg_npu_l4_pitch(x,4):x;
        size_t size=(size_t)pitch*y;
        if (offset+size>capacity || (i<p->levels && (regions[i].bytes!=1 || regions[i].ch!=(l4?4:1)))) return 0;
        p->copy[i]=(VkBufferImageCopy){.bufferOffset=offset,.bufferRowLength=l4?pitch/4:x,
            .imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},.imageExtent=extent};
        offset=(offset+size+255)&~(size_t)255;
    }

    // LSFG 3.1 uses one 2D input view per history slot and seven separate
    // outputs. LSFG 4 reads element 6 of a seven-view array and writes three.
    static const unsigned bindings31[]={16,32,48,49,50,51,52,53,54,0};
    static const unsigned bindings4[]={3,6,7};
    VkDescriptorSetLayoutBinding bindings[10]={0};
    unsigned count=l4?3:10;
    for (unsigned i=0;i<count;i++) {
        unsigned id=l4?bindings4[i]:bindings31[i];
        VkDescriptorType kind=i==0?VK_DESCRIPTOR_TYPE_SAMPLER:i==1?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
            i==9?VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        bindings[i]=(VkDescriptorSetLayoutBinding){id,kind,l4&&i==1?7:l4&&i==2?3:1,VK_SHADER_STAGE_COMPUTE_BIT,NULL};
    }
    VK(vkCreateDescriptorSetLayout(dev,&(VkDescriptorSetLayoutCreateInfo){INFO(DESCRIPTOR_SET_LAYOUT_CREATE_INFO),
        .bindingCount=count,.pBindings=bindings},NULL,&p->bindings));
    VK(vkCreatePipelineLayout(dev,&(VkPipelineLayoutCreateInfo){INFO(PIPELINE_LAYOUT_CREATE_INFO),
        .setLayoutCount=1,.pSetLayouts=&p->bindings},NULL,&p->layout));
    VK(vkCreateComputePipelines(dev,NULL,1,&(VkComputePipelineCreateInfo){INFO(COMPUTE_PIPELINE_CREATE_INFO),
        .layout=p->layout,.stage={INFO(PIPELINE_SHADER_STAGE_CREATE_INFO),.stage=VK_SHADER_STAGE_COMPUTE_BIT,
        .module=p->shader,.pName="main"}},NULL,&p->pipeline));
    VkDescriptorPoolSize sizes[]={{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,passes},{VK_DESCRIPTOR_TYPE_SAMPLER,passes},
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,passes*7},{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,passes*7}};
    VK(vkCreateDescriptorPool(dev,&(VkDescriptorPoolCreateInfo){INFO(DESCRIPTOR_POOL_CREATE_INFO),
        .maxSets=passes,.poolSizeCount=4,.pPoolSizes=sizes},NULL,&p->descriptors));
    VkDescriptorSet sets[3];
    for (unsigned j=0;j<passes;j++) {
        VK(vkAllocateDescriptorSets(dev,&(VkDescriptorSetAllocateInfo){INFO(DESCRIPTOR_SET_ALLOCATE_INFO),
            .descriptorPool=p->descriptors,.descriptorSetCount=1,.pSetLayouts=&p->bindings},&sets[j]));
        VkDescriptorImageInfo sampler={.sampler=clamp},src[7],dst[7];
        for (unsigned i=0;i<7;i++) {
            src[i]=(VkDescriptorImageInfo){NULL,l4?p->views[j*3]:p->input[j],VK_IMAGE_LAYOUT_GENERAL};
            if (!l4 || i<3) dst[i]=(VkDescriptorImageInfo){NULL,p->views[l4?j*3+1+i:i],VK_IMAGE_LAYOUT_GENERAL};
        }
        VkDescriptorBufferInfo uniform={buffer,0,32};
        VkWriteDescriptorSet writes[10];
        for (unsigned i=0;i<count;i++)
            writes[i]=(VkWriteDescriptorSet){INFO(WRITE_DESCRIPTOR_SET),.dstSet=sets[j],
                .dstBinding=bindings[i].binding,.descriptorType=bindings[i].descriptorType,
                .descriptorCount=bindings[i].descriptorCount,.pBufferInfo=&uniform,
                .pImageInfo=i==0?&sampler:i==1?src:i==9?NULL:dst+i-2};
        vkUpdateDescriptorSets(dev,count,writes,0,NULL);
    }

    VK(vkCreateCommandPool(dev,&(VkCommandPoolCreateInfo){INFO(COMMAND_POOL_CREATE_INFO),
        .queueFamilyIndex=family},NULL,&p->pool));
    VK(vkAllocateCommandBuffers(dev,&(VkCommandBufferAllocateInfo){INFO(COMMAND_BUFFER_ALLOCATE_INFO),
        .commandPool=p->pool,.commandBufferCount=2},p->run));
    for (unsigned cur=0;cur<2;cur++) {
        VkCommandBuffer cmd=p->run[cur];
        VK(vkBeginCommandBuffer(cmd,&(VkCommandBufferBeginInfo){INFO(COMMAND_BUFFER_BEGIN_INFO)}));
        VkImageMemoryBarrier discard[10];
        for (unsigned i=0;i<images;i++)
            discard[i]=(VkImageMemoryBarrier){INFO(IMAGE_MEMORY_BARRIER),.image=p->images[i],
                .oldLayout=VK_IMAGE_LAYOUT_UNDEFINED,.newLayout=VK_IMAGE_LAYOUT_GENERAL,.subresourceRange=one,
                .srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,
                .dstAccessMask=VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT};
        VkMemoryBarrier barrier={INFO(MEMORY_BARRIER),.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT};
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            0,1,&barrier,0,NULL,images,discard);
        if (l4) {
            VkImageBlit blit={.srcSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,cur,1},
                .srcOffsets={{0},{w,h,1}},.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},
                .dstOffsets={{0},{live->fw,live->fh,1}}};
            vkCmdBlitImage(cmd,original,VK_IMAGE_LAYOUT_GENERAL,p->images[0],VK_IMAGE_LAYOUT_GENERAL,
                1,&blit,VK_FILTER_LINEAR);
        }
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,p->pipeline);
        for (unsigned i=0;i<(l4?passes:1);i++) {
            if (l4) {
                barrier.srcAccessMask=i?VK_ACCESS_SHADER_WRITE_BIT:VK_ACCESS_TRANSFER_WRITE_BIT;
                barrier.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
                vkCmdPipelineBarrier(cmd,i?VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT:VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&barrier,0,NULL,0,NULL);
            }
            vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,p->layout,0,1,&sets[l4?i:cur],0,NULL);
            VkExtent3D in=p->copy[i*3].imageExtent;
            unsigned tile=l4?8:64;
            vkCmdDispatch(cmd,(in.width+tile-1)/tile,(in.height+tile-1)/tile,1);
        }
        barrier.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
            0,1,&barrier,0,NULL,0,NULL);
        for (unsigned i=0;i<p->levels;i++)
            vkCmdCopyImageToBuffer(cmd,p->images[i],VK_IMAGE_LAYOUT_GENERAL,buffer,1,&p->copy[i]);
        barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,
            0,1,&barrier,0,NULL,0,NULL);
        VK(vkEndCommandBuffer(cmd));
    }
    return 1;
}

static void mip_copy(const Pyramid *p,Live *live,const uint8_t *data) {
    const lsfg_npu_region *regions=mip_regions(live);
    uint8_t *dst=lsfg_npu_mem(live->npu);
    for (unsigned i=0;i<p->levels;i++) {
        unsigned row=regions[i].w*(live->is4?4:1);
        unsigned pitch=live->is4?lsfg_npu_l4_pitch(regions[i].w,4):row;
        const uint8_t *src=data+p->copy[i].bufferOffset;
        if (row==pitch) {
            memcpy(dst+regions[i].off,src,(size_t)row*regions[i].h);
            continue;
        }
        for (unsigned j=0;j<regions[i].h;j++)
            memcpy(dst+regions[i].off+j*pitch,src+j*pitch,row);
    }
}

// Safe for a partially initialized optional pipeline.
static void mip_destroy(void *lib,VkDevice dev,Pyramid *p) {
#define DROP(fn,obj) do { if (obj) ((PFN_##fn)dlsym(lib,#fn))(dev,obj,NULL); } while (0)
    DROP(vkDestroyCommandPool,p->pool);
    DROP(vkDestroyDescriptorPool,p->descriptors);
    DROP(vkDestroyPipeline,p->pipeline);
    DROP(vkDestroyPipelineLayout,p->layout);
    DROP(vkDestroyShaderModule,p->shader);
    DROP(vkDestroyDescriptorSetLayout,p->bindings);
    for (unsigned i=0;i<2;i++) DROP(vkDestroyImageView,p->input[i]);
    for (unsigned i=0;i<10;i++) {
        DROP(vkDestroyImageView,p->views[i]);
        DROP(vkDestroyImage,p->images[i]);
        DROP(vkFreeMemory,p->memory[i]);
    }
#undef DROP
    *p=(Pyramid){0};
}
