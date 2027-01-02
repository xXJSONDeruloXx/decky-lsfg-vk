/*
 * api.h - Public C ABI for lsfg-vk-layer.
 *
 * MIT LICENSE
 *
 * Copyright (c) 2026 PancakeTAS
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of this software
 * and associated documentation files (the "Software"), to deal in the Software without
 * restriction, including without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or
 * substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING
 * BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
 * NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#ifndef LSFGVK_API_H
#define LSFGVK_API_H

#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LSFGVK_STRUCTURE_TYPE_CREATE_QUERY = 0x4C530000,
    LSFGVK_STRUCTURE_TYPE_CREATE_INFO  = 0x4C530001,
    LSFGVK_STRUCTURE_TYPE_PRESENT_QUERY = 0x4C530002,
    LSFGVK_STRUCTURE_TYPE_PRESENT_INFO  = 0x4C530003,
    LSFGVK_STRUCTURE_TYPE_MAX_ENUM = 0x7FFFFFFF
} LSFGVKStructureType;

/*
 * Information used by MangoHud to cooperative with lsfg-vk
 */
typedef struct {
    bool isPresent;
    /**
     * When true, MangoHud should not attempt to override the present mode of the swapchain,
     * as lsfg-vk's frame pacing relies on vertical synchronization. Furthermore, MangoHud
     * should not attempt to limit the framerate of the application, as it too will interfere
     * with lsfg-vk's frame pacing.
     */
    bool requiresVsync;
} LSFGVKMangoHudInfo;

/*
 * Structure used to query whether lsfg-vk is present when calling down `vkCreateInstance()`.
 */
typedef struct {
    LSFGVKStructureType sType;
    void* pNext;
    LSFGVKMangoHudInfo* mangohud_info;
} LSFGVKCreateQuery;

/*
 * Structure appended by lsfg-vk to the `vkCreateInstance()` pNext chain to indicate that
 * lsfg-vk is present.
 */
typedef struct {
    LSFGVKStructureType sType;
    const void* pNext;
    const LSFGVKMangoHudInfo* mangohud_info;
} LSFGVKCreateInfo;

/*
 * Information used by MangoHud to cooperative with lsfg-vk
 */
typedef struct {
    uint32_t presentTimeCount;
    uint64_t* pTimeDomainIds;
    VkPresentStageFlagsEXT* pPresentStages;
} LSFGVKMangoHudPresentQuery;

/*
 * Structure used to query lsfg-vk present info when calling down `vkQueuePresentKHR()`.
 */
typedef struct {
    LSFGVKStructureType sType;
    void* pNext;
    uint32_t presentCount;
    /*
     * Per-swapchain array of presents submitted by lsfg-vk.
     * With 2x frame generation, one frame will be inserted, and
     * the returned number will be 2.
     */
    uint32_t* pPresents;
    LSFGVKMangoHudPresentQuery* mangohud_present_query;
} LSFGVKPresentQuery;

/*
 * Structure appended by lsfg-vk to the `vkQueuePresentKHR()` pNext chain when presenting.
 */
typedef struct {
    LSFGVKStructureType sType;
    const void* pNext;
    uint32_t presentIndexCount;
    /*
     * Per-swapchain array of present indices added by lsfg-vk to indicate
     * the index of the generated frame being presented. Index 0
     * refers to the first generated frame, the largest received index refers
     * to the real frame, if one is even presented.
     */
    uint32_t* pPresentIndex;
} LSFGVKPresentInfo;

#ifdef __cplusplus
}
#endif

#endif // LSFGVK_API_H
