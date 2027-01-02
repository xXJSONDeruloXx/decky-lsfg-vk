// SPDX-License-Identifier: MIT
#pragma once
#include <string.h>
#include <stdlib.h>
#include <vulkan/vulkan.h>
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
typedef struct {
    VkStructureType sType; void *pNext;
    VkBool32 presentTiming, presentAtAbsoluteTime, presentAtRelativeTime;
} VkPhysicalDevicePresentTimingFeaturesEXT;
typedef struct {
    VkStructureType sType; void *pNext;
    VkBool32 presentTimingSupported, presentAtAbsoluteTimeSupported, presentAtRelativeTimeSupported;
    VkPresentStageFlagsEXT presentStageQueries;
} VkPresentTimingSurfaceCapabilitiesEXT;
typedef struct {
    VkStructureType sType; void *pNext;
    uint32_t timeDomainCount; int32_t *pTimeDomains; uint64_t *pTimeDomainIds;
} VkSwapchainTimeDomainPropertiesEXT;
typedef VkResult (VKAPI_PTR *PFN_vkGetSwapchainTimeDomainPropertiesEXT)(
    VkDevice,VkSwapchainKHR,VkSwapchainTimeDomainPropertiesEXT*,uint64_t*);
#endif

static inline int has_name(const char *const *names, unsigned n, const char *name) {
    for (unsigned i=0;i<n;i++) if (!strcmp(names[i],name)) return 1;
    return 0;
}

// Negotiate WSI separately from device extensions. Keep the caller's
// extension list and feature chain intact, including explicit opt-outs.
static inline int timing_instance(VkInstanceCreateInfo *ci,
                                  const char **names) {
    const char *cap = VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME;
    unsigned n = ci->enabledExtensionCount;
    if (!has_name(ci->ppEnabledExtensionNames,n,VK_KHR_SURFACE_EXTENSION_NAME)) return 0;
    const char *disabled=getenv("VKD3D_DISABLE_EXTENSION");
    if ((disabled && strstr(disabled,"VK_EXT_present_timing")) || n>254) return 0;
    // Linux WSI loader extensions. Do not call global loader commands
    // through the next layer with a null instance.
    memcpy(names,ci->ppEnabledExtensionNames,n*sizeof(*names));
    const char *props=VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
    if (!has_name(names,n,props)) names[n++]=props;
    if (!has_name(names,n,cap)) names[n++]=cap;
    ci->ppEnabledExtensionNames=names;
    ci->enabledExtensionCount=n;
    return 1;
}

static inline int timing_device(VkPhysicalDevice phy, VkDeviceCreateInfo *ci,
        PFN_vkEnumerateDeviceExtensionProperties list, PFN_vkGetPhysicalDeviceFeatures2 features,
        VkPhysicalDevicePresentTimingFeaturesEXT *ext, const char **names) {
    const char *need[]={"VK_KHR_present_id2","VK_KHR_calibrated_timestamps","VK_EXT_present_timing"};
    const char *disabled=getenv("VKD3D_DISABLE_EXTENSION");
    unsigned n=ci->enabledExtensionCount;
    if (!list || !features || n>260 || !has_name(ci->ppEnabledExtensionNames,n,"VK_KHR_swapchain") ||
        has_name(ci->ppEnabledExtensionNames,n,need[2])) return 0;
    for (const VkBaseInStructure *p=(const VkBaseInStructure*)ci->pNext;p;p=p->pNext)
        if ((unsigned)p->sType==1000208000u) return 0;
    VkExtensionProperties props[512];
    uint32_t count=512;
    if (list(phy,NULL,&count,props)!=VK_SUCCESS) return 0;
    memcpy(names,ci->ppEnabledExtensionNames,n*sizeof(*names));
    for (unsigned j=0;j<3;j++) {
        if (disabled && strstr(disabled,need[j])) return 0;
        unsigned k=0;
        while(k<count && strcmp(props[k].extensionName,need[j])) ++k;
        if (k==count || (j==2 && props[k].specVersion<3)) return 0;
        if (!has_name(names,n,need[j])) names[n++]=need[j];
    }
    ext->sType=(VkStructureType)1000208000;
    VkPhysicalDeviceFeatures2 query={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,ext};
    features(phy,&query);
    if (!ext->presentAtRelativeTime || !ext->presentTiming) return 0;
    ext->presentAtAbsoluteTime=VK_FALSE;
    ext->pNext=(void*)ci->pNext;
    ci->pNext=ext;
    ci->enabledExtensionCount=n;
    ci->ppEnabledExtensionNames=names;
    return 1;
}

static inline int timing_surface(PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR query,
        VkPhysicalDevice phy, const VkSwapchainCreateInfoKHR *ci) {
    const char *mode=getenv("MESA_VK_WSI_PRESENT_MODE");
    if (!query || ci->presentMode!=VK_PRESENT_MODE_FIFO_KHR || (ci->flags&0x200u) ||
        (mode && strcmp(mode,"fifo"))) return 0;
    for (const VkBaseInStructure *p=(const VkBaseInStructure*)ci->pNext;p;p=p->pNext)
        if ((unsigned)p->sType==1000275002u) return 0;
    VkPresentTimingSurfaceCapabilitiesEXT ext={(VkStructureType)1000208008};
    VkSurfaceCapabilities2KHR caps={VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR,&ext};
    VkPhysicalDeviceSurfaceInfo2KHR surface={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR,NULL,ci->surface};
    return query(phy,&surface,&caps)==VK_SUCCESS && ext.presentAtRelativeTimeSupported && ext.presentTimingSupported;
}

typedef struct { uint64_t id; int enabled; } RelativeTiming;

static inline RelativeTiming timing_domain(PFN_vkGetSwapchainTimeDomainPropertiesEXT query,
        VkDevice device, VkSwapchainKHR chain) {
    RelativeTiming result={0,0};
    uint64_t ids[16];
#ifdef VK_EXT_present_timing
    VkTimeDomainKHR domains[16];
#else
    int32_t domains[16];
#endif
    VkSwapchainTimeDomainPropertiesEXT props={(VkStructureType)1000208002,NULL,16,domains,ids};
    if (query && query(device,chain,&props,NULL)==VK_SUCCESS) {
        for (unsigned i=0;i<props.timeDomainCount;i++) {
            // Stage-local clocks require an explicit stage even for relative pacing.
            result.id=ids[i];
            result.enabled=1;
            break;
        }
    }
    return result;
}
