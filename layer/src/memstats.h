/* memstats.h - where the game's memory goes (XMX_LAYER_MEMSTATS=1), a developer tool, off by default
 * (docs/dev/debugging.md), and only in a layer built with the tools (tools.h).
 *
 * The layer follows vkAllocateMemory/vkFreeMemory, the images and buffers (vkCreate*, vkDestroy*, their memory
 * requirements) and their binding (vkBind*Memory, vkBind*Memory2), and writes a summary to the layer log every 10 s
 * (at presents), when a device is destroyed and at exit: per memory type the allocations (dedicated or not), the bound
 * images by usage class and the bound buffers by usage class, in number and bytes, and the 15 largest images. At
 * device creation it logs the memory types and heaps. Off (default): none of these calls goes through the layer.
 * Bound bytes are the objects' memory requirements: placed objects that alias each other (D3D12 heaps) all count. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

#include "tools.h"

typedef void (*xms_log_fn)(const char *fmt, ...);

#if XMX_LAYER_TOOLS
bool xms_enabled(void);
/* a device: its memory properties (logged once), the budget query (NULL if VK_EXT_memory_budget is missing) */
void xms_device(void *dev, VkPhysicalDevice phys, const VkPhysicalDeviceMemoryProperties *mp,
                PFN_vkGetPhysicalDeviceMemoryProperties2 budget, xms_log_fn log);
/* before its destruction: a summary, then its objects are forgotten */
void xms_device_gone(void *dev);
void xms_alloc(void *dev, VkDeviceMemory mem, const VkMemoryAllocateInfo *ai);
void xms_free(VkDeviceMemory mem);
/* req: the memory requirements (NULL if unknown); dedreq: 1 prefers, 2 requires a dedicated allocation */
void xms_image(void *dev, VkImage im, const VkImageCreateInfo *ci, const VkMemoryRequirements *req, unsigned dedreq);
void xms_image_gone(VkImage im);
void xms_buffer(void *dev, VkBuffer b, const VkBufferCreateInfo *ci, const VkMemoryRequirements *req,
                unsigned dedreq);
void xms_buffer_gone(VkBuffer b);
void xms_bind_image(VkImage im, VkDeviceMemory mem, VkDeviceSize off);
void xms_bind_buffer(VkBuffer b, VkDeviceMemory mem, VkDeviceSize off);
/* at every present: the summary when 10 s have passed */
void xms_tick(void);
#else
/* a layer built without the tools: never on */
static inline bool xms_enabled(void) { return false; }
static inline void xms_device(void *dev, VkPhysicalDevice phys, const VkPhysicalDeviceMemoryProperties *mp,
                              PFN_vkGetPhysicalDeviceMemoryProperties2 budget, xms_log_fn log) {}
static inline void xms_device_gone(void *dev) {}
static inline void xms_alloc(void *dev, VkDeviceMemory mem, const VkMemoryAllocateInfo *ai) {}
static inline void xms_free(VkDeviceMemory mem) {}
static inline void xms_image(void *dev, VkImage im, const VkImageCreateInfo *ci, const VkMemoryRequirements *req,
                             unsigned dedreq) {}
static inline void xms_image_gone(VkImage im) {}
static inline void xms_buffer(void *dev, VkBuffer b, const VkBufferCreateInfo *ci, const VkMemoryRequirements *req,
                              unsigned dedreq) {}
static inline void xms_buffer_gone(VkBuffer b) {}
static inline void xms_bind_image(VkImage im, VkDeviceMemory mem, VkDeviceSize off) {}
static inline void xms_bind_buffer(VkBuffer b, VkDeviceMemory mem, VkDeviceSize off) {}
static inline void xms_tick(void) {}
#endif
