/* pace.h - XMX_LAYER_PACE: even spacing of frame generation's images at vkQueuePresentKHR (pace.c), an experiment,
 * only in a layer built with the developer tools (tools.h). */
#pragma once
#include <vulkan/vulkan.h>

#include "tools.h"

struct xpace;

#if XMX_LAYER_TOOLS
/* NULL unless XMX_LAYER_PACE is set (1 = pace, log = measure only) */
struct xpace *xpace_create(VkDevice device, PFN_vkGetDeviceProcAddr gdpa);
void xpace_destroy(struct xpace *p);
/* the layer's vkQueuePresentKHR of a device with pacing */
VkResult xpace_present(struct xpace *p, VkQueue queue, const VkPresentInfoKHR *pi);
/* the queue and swap chain commands pace.c takes over on a device with pacing, NULL for any other */
PFN_vkVoidFunction xpace_proc(VkDevice device, const char *name);
#else
/* a layer built without the tools: never on (no device gets a struct xpace, so xpace_present is never called) */
static inline struct xpace *xpace_create(VkDevice device, PFN_vkGetDeviceProcAddr gdpa) { return NULL; }
static inline void xpace_destroy(struct xpace *p) {}
static inline VkResult xpace_present(struct xpace *p, VkQueue queue, const VkPresentInfoKHR *pi)
{
   return VK_ERROR_UNKNOWN;
}
static inline PFN_vkVoidFunction xpace_proc(VkDevice device, const char *name) { return NULL; }
#endif
