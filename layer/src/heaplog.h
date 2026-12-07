/* heaplog.h - XMX_LAYER_HEAP_LOG: a capture of what vkd3d-proton does with VK_EXT_descriptor_heap around the shim's
 * placeholder pipelines (heaplog.c), for the layer's descriptor heap support (docs/dev/descriptor-heap-design.md); a
 * developer tool, only in a layer built with the tools (tools.h).
 * Off unless the variable is set; then:
 *   1: placeholder pipelines that vkd3d-proton creates in heap mode are logged with their create info and the first
 *      dispatches of each kernel with the heaps and push data bound at that moment. The layer serves them as it does
 *      without the capture (replace_heap), or leaves them as they are with XMX_LAYER_HEAP_SERVE=0.
 *   2: as 1, and with XMX_LAYER_HEAP_SERVE=0 (or a heap self-test that failed) the self-test placeholder is answered
 *      in heap mode anyway, so that XeSS takes its XMX path in a capture run (its kernels then run as the shim's no-op
 *      placeholders: the image is wrong, by design).
 * The lines go to the layer's log (XMX_LAYER_LOG), or to stderr when that is off. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <vulkan/vulkan.h>

#include "compile.h"
#include "tools.h"

typedef void (*xhl_log_fn)(const char *line);
struct xheaplog;

#if XMX_LAYER_TOOLS
/* 0 off, 1 log, 2 log + answer the self-test in heap mode */
int xhl_mode(void);
void xhl_set_log(xhl_log_fn log);

/* NULL unless XMX_LAYER_HEAP_LOG is set; logs the device's descriptor heap properties */
struct xheaplog *xhl_create(VkDevice device, VkPhysicalDevice phys, PFN_vkGetDeviceProcAddr gdpa,
                            PFN_vkGetPhysicalDeviceProperties2 props2,
                            PFN_vkGetPhysicalDeviceDescriptorSizeEXT desc_size, const VkDeviceCreateInfo *ci,
                            const struct xmx_dev_info *info);
void xhl_destroy(struct xheaplog *h);
/* the commands heaplog.c takes over on a device with the capture on (heap binds, push data, the heap buffers' memory),
 * NULL for any other */
PFN_vkVoidFunction xhl_proc(VkDevice device, const char *name);

/* "set/binding" of the resources a SPIR-V module declares, for the pipeline log */
void xhl_spv_bindings(const uint32_t *code, size_t size, char *out, size_t outlen);

/* a placeholder pipeline was created (kind "kernel" / "canary" / ...); p is remembered for the dispatch log */
void xhl_pipeline(struct xheaplog *h, const VkComputePipelineCreateInfo *ci, const char *kind, const char *hash,
                  const char *spv_bindings, VkPipeline p, VkResult r);
void xhl_pipeline_gone(VkPipeline p);

/* command buffers (the layer's own hooks call these on a device with the capture on) */
void xhl_bind(VkCommandBuffer cb, VkPipeline p);
void xhl_dispatch(VkCommandBuffer cb, const char *what, uint32_t x, uint32_t y, uint32_t z);
void xhl_cmd_reset(VkCommandBuffer cb);
void xhl_cmd_gone(VkCommandBuffer cb);
#else
/* a layer built without the tools: never on (no device gets a struct xheaplog, so the others are never called) */
static inline int xhl_mode(void) { return 0; }
static inline void xhl_set_log(xhl_log_fn log) {}
static inline struct xheaplog *xhl_create(VkDevice device, VkPhysicalDevice phys, PFN_vkGetDeviceProcAddr gdpa,
                                          PFN_vkGetPhysicalDeviceProperties2 props2,
                                          PFN_vkGetPhysicalDeviceDescriptorSizeEXT desc_size,
                                          const VkDeviceCreateInfo *ci, const struct xmx_dev_info *info)
{
   return NULL;
}
static inline void xhl_destroy(struct xheaplog *h) {}
static inline PFN_vkVoidFunction xhl_proc(VkDevice device, const char *name) { return NULL; }
static inline void xhl_spv_bindings(const uint32_t *code, size_t size, char *out, size_t outlen)
{
   if (outlen)
      out[0] = 0;
}
static inline void xhl_pipeline(struct xheaplog *h, const VkComputePipelineCreateInfo *ci, const char *kind,
                                const char *hash, const char *spv_bindings, VkPipeline p, VkResult r) {}
static inline void xhl_pipeline_gone(VkPipeline p) {}
static inline void xhl_bind(VkCommandBuffer cb, VkPipeline p) {}
static inline void xhl_dispatch(VkCommandBuffer cb, const char *what, uint32_t x, uint32_t y, uint32_t z) {}
static inline void xhl_cmd_reset(VkCommandBuffer cb) {}
static inline void xhl_cmd_gone(VkCommandBuffer cb) {}
#endif
