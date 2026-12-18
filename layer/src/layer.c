/* layer.c - VK_LAYER_XESS_xmx: the shim's XeSS kernels on XMX with an unpatched ANV (Mesa 26.1, 26.3 and 27.0-devel,
 * see layouts.h).
 *
 * What the patched driver does inside ANV, this layer does on top of it:
 *  - recognise the shim's placeholder compute shaders (placeholder.c) in the SPIR-V from vkd3d-proton;
 *  - for a placeholder pipeline, compile the kernel (-noLoadPayload, compile.c), put a prologue in front of it
 *    (prologue.c), wrap it into the driver's own serialized form taken from a template shader (anvbin.c), and create
 *    a real pipeline from that through VK_KHR_pipeline_binary; its layout is vkd3d's plus one set of the layer's;
 *  - at every dispatch of such a pipeline, fill the layer's set from vkd3d's descriptor heap - surface k is heap
 *    index push_constant[table k] + element - and bind it;
 *  - vkd3d-proton's VK_EXT_descriptor_heap mode (its default from 3.2 on; replace_heap): the placeholder pipeline has
 *    no layout, only a descriptor mapping. The kernel is compiled with bindless surfaces, and its prologue computes
 *    each surface's handle from vkd3d-proton's push data and the resource heap's offset that ANV puts into the inline
 *    data, so that a dispatch needs nothing from the layer. Its binary is built from a heap-mode template
 *    (template_heap.comp). XMX_LAYER_HEAP_SERVE=0 leaves such placeholders as they are (debugging);
 *  - answer the shim's self-test placeholder (anv_canary) once its own check on this device has passed (in heap mode
 *    also the heap template's), so that the shim uses XeSS' XMX path only when the layer can serve it;
 *  - a Vulkan game with XeSS (vkwrap/, the package's vulkan-1.dll): the same placeholders, made by vkwrap from XeSS'
 *    CM shader modules, in pipeline layouts without sets; their descriptors come from XeSS' descriptor push, which
 *    vkwrap passes on as vkCmdPushDescriptorSetKHR with no layout and set XMX_VK_PUSH_SET (kept here, never passed
 *    on), surface k = the k-th pushed resource. The self-test also writes layer_canary, which vkwrap waits for.
 * On this project's patched driver (its prog_data is longer, layouts.h) the layer serves only the Vulkan path: the
 * driver injects a D3D12 game's kernels itself but has no use for XeSS' descriptor push.
 * GPUs served: Xe3 and Xe2 (gens.h); every kernel is compiled for 128 GRF: on Xe2 the register count an unpatched
 * driver gives its threads, on Xe3 the faster choice. XMX_LAYER_FORCE_GRF=256 gives Xe3 the kernels' own count (in a
 * layer built with the developer tools, tools.h, as are XMX_LAYER_PROF, XMX_LAYER_PACE, the profiling tools and the
 * heap capture XMX_LAYER_HEAP_LOG).
 * Enabled with VK_LOADER_LAYERS_ENABLE=VK_LAYER_XESS_xmx (and VK_ADD_LAYER_PATH); log: XMX_LAYER_LOG=1 or a path. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <sys/utsname.h>
#include <threads.h>
#include <unistd.h>

#include <vulkan/vk_layer.h>
#include <vulkan/vulkan.h>

#include "../third_party/blake3/blake3.h"
#include "anvbin.h"
#include "cmk.h"
#include "compile.h"
#include "drawprof.h"
#include "engine.h"
#include "fill.h"
#include "fill_spv.h"
#include "fsr.h"
#include "gens.h"
#include "heaplog.h"
#include "layouts.h"
#include "map.h"
#include "memstats.h"
#include "pace.h"
#include "placeholder.h"
#include "prof.h"
#include "prologue.h"
#include "submit.h"
#define XSUB_CMDS_DECL   /* XSUB_NCMDS: the watchers themselves are included further down */
#include "submit_cmds.inc"
#undef XSUB_CMDS_DECL
#include "template_heap_spv.h"
#include "template_spv.h"

#define EXPORT __attribute__((visibility("default")))
#define NSURF_BINDINGS 32
#define SAMPLER_BINDING 32
#define SETS_PER_POOL 64
#define XMX_PC_BYTES 256   /* the push constants a command buffer keeps for the dispatches */

/* ---- log ---- */
static FILE *log_file;
static once_flag log_once = ONCE_FLAG_INIT;
static mtx_t log_mtx;
static void
log_init(void)
{
   mtx_init(&log_mtx, mtx_plain);
   const char *e = getenv("XMX_LAYER_LOG");
   if (e && *e && strcmp(e, "0"))
      log_file = strchr(e, '/') ? fopen(e, "a") : stderr;
}
static void __attribute__((format(printf, 1, 2)))
xlog(const char *fmt, ...)
{
   call_once(&log_once, log_init);
   if (!log_file)
      return;
   mtx_lock(&log_mtx);
   va_list ap;
   va_start(ap, fmt);
   fprintf(log_file, "xmx-layer[%d]: ", (int)getpid());
   vfprintf(log_file, fmt, ap);
   fputc('\n', log_file);
   fflush(log_file);
   va_end(ap);
   mtx_unlock(&log_mtx);
}

/* heaplog.c's lines (XMX_LAYER_HEAP_LOG): into the layer's log, or to stderr when that is off */
static void
xlog_line(const char *line)
{
   call_once(&log_once, log_init);
   FILE *f = log_file ? log_file : stderr;
   mtx_lock(&log_mtx);
   fprintf(f, "xmx-layer[%d]: %s\n", (int)getpid(), line);
   fflush(f);
   mtx_unlock(&log_mtx);
}

/* ---- objects ---- */
#define DKEY(h) ((uint64_t)(uintptr_t)(*(void **)(h)))
#define HKEY(h) ((uint64_t)(h))

static struct xmap instances, devices, physdevs, modules, set_layouts, pipe_layouts, pipelines, cmdbufs, cmdpools;
/* XMX_LAYER_DRAWPROF: shader module -> SPIR-V hash (the value itself), pipeline -> struct xdp_pipe, command pool ->
 * its queue family + 1 (the value itself) */
static struct xmap modhash, dpipes, poolfam;
/* XMX_LAYER_DRAWPROF_CMDS_TRACE: buffer -> struct xtrbuf, image -> struct xtrimg */
static struct xmap trbufs, trimgs;
/* XMX_LAYER_FSR=fixed (fsr.h): graphics pipeline with the dynamic shading rate (the application's handle) -> struct
 * xfsr_pipe, shader module with a graphics stage -> struct xfsr_mod, hash of a module's SPIR-V -> struct xfsr_code
 * (those with that hash); pipeline layout, and pipeline library, that a kept create info names -> struct xfsr_held;
 * pipeline layout, and pipeline library, created with allocation callbacks -> its device. fsr_pipes is looked up at
 * every graphics bind, without a lock (struct xlmap). */
static struct xlmap fsr_pipes = XLMAP_INIT;
static struct xmap fsr_mods, fsr_codes, fsr_layouts, fsr_libs, fsr_cb_layouts, fsr_cb_libs;
static mtx_t fsr_mtx;   /* the kept SPIR-V and the references of what is held */
/* XMX_LAYER_FILL=cs (fill.h): buffer that a fill can be replaced for -> struct xfill_buf; query pool of pipeline
 * statistics that count compute shader invocations -> its device (fill_statpools: how many there are) */
static struct xmap fill_bufs, fill_qpools;
static atomic_uint fill_statpools;
static once_flag maps_once = ONCE_FLAG_INIT;
static void
maps_init(void)
{
   xmap_init(&instances); xmap_init(&devices); xmap_init(&physdevs); xmap_init(&modules);
   xmap_init(&set_layouts); xmap_init(&pipe_layouts); xmap_init(&pipelines); xmap_init(&cmdbufs);
   xmap_init(&cmdpools); xmap_init(&modhash); xmap_init(&dpipes); xmap_init(&poolfam);
   xmap_init(&trbufs); xmap_init(&trimgs);
   xmap_init(&fsr_mods); xmap_init(&fsr_codes); xmap_init(&fsr_layouts);
   xmap_init(&fsr_libs); xmap_init(&fsr_cb_layouts); xmap_init(&fsr_cb_libs);
   xmap_init(&fill_bufs); xmap_init(&fill_qpools);
   mtx_init(&fsr_mtx, mtx_plain);
}

struct xinstance {
   VkInstance handle;
   PFN_vkGetInstanceProcAddr gipa;
   PFN_vkDestroyInstance DestroyInstance;
   PFN_vkEnumerateDeviceExtensionProperties EnumerateDeviceExtensionProperties;
   PFN_vkGetPhysicalDeviceProperties2 GetPhysicalDeviceProperties2;
   PFN_vkGetPhysicalDeviceFeatures2 GetPhysicalDeviceFeatures2;
   PFN_vkGetPhysicalDeviceQueueFamilyProperties GetPhysicalDeviceQueueFamilyProperties;
   PFN_vkGetPhysicalDeviceMemoryProperties GetPhysicalDeviceMemoryProperties;
   /* The application's Vulkan engine name ("": none given), and which of the three modes are wanted for this
    * instance, i.e. have their functions handed out for it (engine.h). sub: XMX_LAYER_SUBMIT_BARRIER says drop, or
    * is unset with that as its default, and the engine is vkd3d. fsr_want, fill_want: XMX_LAYER_FSR says fixed /
    * XMX_LAYER_FILL says cs, for any engine, or the variable is unset and the engine is vkd3d (xfsr_wanted,
    * xfill_wanted). Whether a wanted mode acts on a device is the device's (xdevice.sub, fsr, fill). */
   char engine[32];
   bool sub, fsr_want, fill_want;
};

#define DEVICE_FNS(X) \
   X(DestroyDevice) X(CreateShaderModule) X(DestroyShaderModule) X(CreateComputePipelines) X(DestroyPipeline) \
   X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) X(CreatePipelineLayout) X(DestroyPipelineLayout) \
   X(AllocateCommandBuffers) X(FreeCommandBuffers) X(BeginCommandBuffer) X(ResetCommandBuffer) \
   X(ResetCommandPool) X(DestroyCommandPool) X(CmdBindPipeline) X(CmdBindDescriptorSets) X(CmdPushConstants) \
   X(CmdDispatch) X(CmdDispatchBase) X(CmdDispatchIndirect) X(CreateDescriptorPool) X(DestroyDescriptorPool) \
   X(ResetDescriptorPool) X(AllocateDescriptorSets) X(UpdateDescriptorSets) X(CreateSampler) X(DestroySampler) \
   X(CreatePipelineBinariesKHR) X(GetPipelineBinaryDataKHR) X(DestroyPipelineBinaryKHR) \
   X(CreateQueryPool) X(DestroyQueryPool) X(CmdResetQueryPool) X(CmdWriteTimestamp) X(GetQueryPoolResults) \
   X(QueuePresentKHR) X(EndCommandBuffer) X(CmdPushDescriptorSetKHR) \
   X(GetBufferMemoryRequirements) X(MapMemory) X(GetBufferDeviceAddress) X(WriteSamplerDescriptorsEXT)
/* also fetched for every device, for the buffer of heap mode's static samplers (heap_sampler): members of the profiling
 * tools' tables below (OBJ_FNS, MS_HOOKED), which fetch them only while one of those tools is on */
#define HEAP_FNS(X) X(CreateBuffer) X(DestroyBuffer) X(AllocateMemory) X(FreeMemory) X(BindBufferMemory)

/* The profiling tools (drawprof.h, memstats.h, docs/dev/debugging.md), off by default and only in a layer built with
 * the developer tools (tools.h): X(function, its alias or ""). While a tool's variable is set, its functions are
 * fetched by their own names, else by the aliases, and their hooks are handed out under either name the driver has
 * (tool_hook); with none set, or in a layer built without them, none of these goes through the layer.
 * XMX_LAYER_DRAWPROF: the draws, the graphics pipelines and the command pools (for their queue families) */
#define DP_FNS(X) \
   X(CreateGraphicsPipelines, "") X(CreateCommandPool, "") X(CmdDraw, "") X(CmdDrawIndexed, "") \
   X(CmdDrawIndirect, "") X(CmdDrawIndexedIndirect, "") X(CmdDrawIndirectCount, "vkCmdDrawIndirectCountKHR") \
   X(CmdDrawIndexedIndirectCount, "vkCmdDrawIndexedIndirectCountKHR") X(CmdDrawMultiEXT, "") \
   X(CmdDrawMultiIndexedEXT, "") X(CmdDrawIndirectByteCountEXT, "") X(CmdDrawMeshTasksEXT, "") \
   X(CmdDrawMeshTasksIndirectEXT, "") X(CmdDrawMeshTasksIndirectCountEXT, "") X(CmdExecuteGeneratedCommandsEXT, "")
/* XMX_LAYER_DRAWPROF_CMDS: the commands timed besides draws and dispatches; DPC_HOOKED adds those of DEVICE_FNS */
#define DPC_FNS(X) \
   X(CmdPipelineBarrier, "") X(CmdPipelineBarrier2, "vkCmdPipelineBarrier2KHR") \
   X(CmdBeginRendering, "vkCmdBeginRenderingKHR") X(CmdEndRendering, "vkCmdEndRenderingKHR") \
   X(CmdEndRendering2KHR, "vkCmdEndRendering2EXT") X(CmdBeginRenderPass, "") \
   X(CmdBeginRenderPass2, "vkCmdBeginRenderPass2KHR") X(CmdNextSubpass, "") \
   X(CmdNextSubpass2, "vkCmdNextSubpass2KHR") X(CmdEndRenderPass, "") X(CmdEndRenderPass2, "vkCmdEndRenderPass2KHR") \
   X(CmdClearAttachments, "") X(CmdClearColorImage, "") X(CmdClearDepthStencilImage, "") X(CmdCopyBuffer, "") \
   X(CmdCopyBuffer2, "vkCmdCopyBuffer2KHR") X(CmdCopyImage, "") X(CmdCopyImage2, "vkCmdCopyImage2KHR") \
   X(CmdCopyBufferToImage, "") X(CmdCopyBufferToImage2, "vkCmdCopyBufferToImage2KHR") X(CmdCopyImageToBuffer, "") \
   X(CmdCopyImageToBuffer2, "vkCmdCopyImageToBuffer2KHR") X(CmdBlitImage, "") \
   X(CmdBlitImage2, "vkCmdBlitImage2KHR") X(CmdResolveImage, "") X(CmdResolveImage2, "vkCmdResolveImage2KHR") \
   X(CmdFillBuffer, "") X(CmdUpdateBuffer, "") X(CmdCopyQueryPoolResults, "") \
   X(CmdWriteTimestamp2, "vkCmdWriteTimestamp2KHR") X(CmdSetEvent, "") X(CmdSetEvent2, "vkCmdSetEvent2KHR") \
   X(CmdResetEvent, "") X(CmdResetEvent2, "vkCmdResetEvent2KHR") X(CmdWaitEvents, "") \
   X(CmdWaitEvents2, "vkCmdWaitEvents2KHR") X(CmdExecuteCommands, "") X(CmdBeginConditionalRenderingEXT, "") \
   X(CmdEndConditionalRenderingEXT, "") X(CmdBuildAccelerationStructuresKHR, "") \
   X(CmdCopyAccelerationStructureKHR, "") X(CmdWriteAccelerationStructuresPropertiesKHR, "") \
   X(CmdTraceRaysKHR, "") X(CmdTraceRaysIndirectKHR, "") X(CmdTraceRaysIndirect2KHR, "") \
   X(CmdPreprocessGeneratedCommandsEXT, "") X(CmdBeginQuery, "") X(CmdEndQuery, "")
#define DPC_HOOKED(X) DPC_FNS(X) X(CmdResetQueryPool, "") X(CmdWriteTimestamp, "")
/* XMX_LAYER_DRAWPROF_CMDS_TRACE and XMX_LAYER_MEMSTATS: the buffers and images */
#define OBJ_FNS(X) X(CreateBuffer, "") X(DestroyBuffer, "") X(CreateImage, "") X(DestroyImage, "")
/* XMX_LAYER_MEMSTATS: the memory calls hooked, then the requirement queries the layer makes itself */
#define MS_HOOKED(X) \
   X(AllocateMemory, "") X(FreeMemory, "") X(BindImageMemory, "") X(BindImageMemory2, "vkBindImageMemory2KHR") \
   X(BindBufferMemory, "") X(BindBufferMemory2, "vkBindBufferMemory2KHR")
#define MS_FNS(X) \
   MS_HOOKED(X) X(GetImageMemoryRequirements2, "vkGetImageMemoryRequirements2KHR") \
   X(GetBufferMemoryRequirements2, "vkGetBufferMemoryRequirements2KHR")
/* XMX_LAYER_FSR=fixed (fsr.h; in every build of the layer, off by default): the graphics pipelines, the render pass
 * instances of dynamic rendering and vkCmdExecuteCommands. Members of the tools' tables above, fetched and hooked
 * under either name while that variable says fixed, with vkCmdSetFragmentShadingRateKHR (fsr_hook). */
#define FSR_FNS(X) \
   X(CreateGraphicsPipelines, "") X(CmdBeginRendering, "vkCmdBeginRenderingKHR") \
   X(CmdEndRendering, "vkCmdEndRenderingKHR") X(CmdEndRendering2KHR, "vkCmdEndRendering2EXT") \
   X(CmdExecuteCommands, "")
/* XMX_LAYER_FILL=cs (fill.h; in every build of the layer, off by default): the fills, the buffers, the command pools
 * (for their queue families), and what decides whether a dispatch may stand in for a fill: conditional rendering and
 * the pipeline statistics queries. FILL_FNS: members of the tools' tables above; FILL_MORE: the others (X(function,
 * alias, struct member)); both fetched and hooked under either name while that variable says cs (fill_hook).
 * vkCreateQueryPool and vkDestroyQueryPool (DEVICE_FNS) are hooked then too. */
#define FILL_FNS(X) \
   X(CreateCommandPool, "") X(CreateBuffer, "") X(DestroyBuffer, "") X(CmdFillBuffer, "") \
   X(CmdBeginConditionalRenderingEXT, "") X(CmdEndConditionalRenderingEXT, "") X(CmdBeginQuery, "") \
   X(CmdEndQuery, "")
#define FILL_MORE(X) \
   X(CmdPushConstants2, "vkCmdPushConstants2KHR") X(CmdBeginConditionalRendering2EXT, "") \
   X(CmdBeginQueryIndexedEXT, "") X(CmdEndQueryIndexedEXT, "")

/* vkwrap (the vulkan-1.dll of a Vulkan game with XeSS) hands XeSS' vkCmdPushXeSSDescriptorsINTEL over as
 * vkCmdPushDescriptorSetKHR with no layout and this set number: the descriptors of the next dispatches, for the layer */
#define XMX_VK_PUSH_SET 0x58455353u   /* "XESS" */

/* XMX_LAYER_PROF: time stamps of a command buffer, two per dispatch of a replaced kernel */
#define PROF_QUERIES 256
/* XMX_LAYER_DRAWPROF: time stamps of a primary command buffer, two per call (twice as many with
 * XMX_LAYER_DRAWPROF_CMDS) */
#define DP_QUERIES 16384

struct xlayer_set;   /* the layer's descriptor set layout for one mutable type list + flags */
struct xtemplate;

struct xdevice {
   uint64_t key;                /* the loader's dispatch key of the device */
   VkDevice handle;
   VkPhysicalDevice phys;
   struct xinstance *inst;
   PFN_vkGetDeviceProcAddr gdpa;
#define X(n) PFN_vk##n n;
   DEVICE_FNS(X)
#undef X
   bool binaries;               /* pipeline binaries enabled by the layer */
   const struct anv_layout *L;  /* the serialized-shader layout of this driver (layouts.h), NULL if unknown */
   struct anv_layout Lp;        /* L with the patched driver's prog_data size, once a template showed it (L = &Lp) */
   struct anv_layout Lf;        /* L of a build with the performance series, once a template showed it (L = &Lf):
                                 * an unpatched driver for everything the layer does, never Lp */
   bool ok;                     /* the self-test passed: placeholders are served */
   bool tested;
   mtx_t mtx;
   struct xmx_dev_info info;
   const struct xmx_gen *gen;   /* gens.h; NULL: a GPU the layer does not serve */
   VkSampler default_sampler;  /* XeSS' own: linear, clamp, normalised */
   struct xlayer_set *lsets;    /* list */
   struct xtemplate *templates; /* list */
   char dir[512];               /* the prefix's kernel folder */
   bool prof;                   /* XMX_LAYER_PROF */
   bool dp;                     /* XMX_LAYER_DRAWPROF (drawprof.h) */
   bool dpc;                    /* XMX_LAYER_DRAWPROF_CMDS (with dp) */
   bool dpt;                    /* XMX_LAYER_DRAWPROF_CMDS_TRACE (with dpc) */
   bool ms;                     /* XMX_LAYER_MEMSTATS (memstats.h) */
   uint32_t dp_queries;         /* XMX_LAYER_DRAWPROF: the time stamps of a primary command buffer's recording */
   uint32_t dp_families;        /* bit f: queue family f has graphics or compute, so its command buffers are timed */
#define X(n, a) PFN_vk##n n;
   DP_FNS(X) DPC_FNS(X) OBJ_FNS(X) MS_FNS(X)
#undef X
   int prof_mode;               /* 1 per dispatch, 2 per run (prof.h) */
   int prof_run;                /* the slot of the runs in mode 2 */
   double ts_period;            /* ns per time stamp tick */
   uint64_t ts_mask;            /* the valid bits of a time stamp */
   struct xpace *pace;          /* XMX_LAYER_PACE (pace.c), NULL if off */
   struct xheaplog *heaplog;    /* XMX_LAYER_HEAP_LOG (heaplog.c), NULL if off */
   /* kernels in vkd3d-proton's VK_EXT_descriptor_heap mode (bindless, see replace_heap) */
   struct xmx_dev_info info_bl; /* info, compiling bindless kernels (CMLB) */
   bool heap_tested, heap_ok;   /* the heap self-test (heap_self_test) was run / has passed */
   uint8_t *heap_data;          /* its exported binary */
   size_t heap_n;
   struct anvbin heap_bin;
   uint8_t heap_so;             /* inline id of ANV's heap.surfaces_offset */
   VkBuffer smp_buf;            /* the layer's SAMPLER_STATEs for static samplers (heap mode) */
   VkDeviceMemory smp_mem;
   uint8_t *smp_map;
   VkDeviceAddress smp_va;
   VkSamplerCreateInfo smp_ci[16];
   unsigned nsmp;
   /* XMX_LAYER_FSR=fixed (fsr.h; set, or the default for this application) and a device it applies to; fsr_strict:
    * MUL of 1x1 and 1x1 is 1x1 here (fragmentShadingRateStrictMultiplyCombiner). fsr_why, fill_why, sub_why: for a
    * mode that is wanted (xinstance) and does nothing on this device, the reason its own log line gives; else NULL.
    * no_dflt: a mode whose switch is unset does not act on this device, because it has this project's patched
    * driver (x_CreateDevice, engine.h). fsr_want, fill_want: the mode's functions are handed out for this device
    * (xinstance's, but for a default that does not act here) */
   bool fsr, fsr_strict, no_dflt, fsr_want, fill_want;
   const char *fsr_why, *fill_why, *sub_why;
   PFN_vkCmdSetFragmentShadingRateKHR CmdSetFragmentShadingRateKHR;
   /* XMX_LAYER_FILL=cs (fill.h; set, or the default for this application) and a device it applies to: the layer's
    * fill pipeline and its layout (16 bytes of compute push constants, no descriptor set), the smallest fill that is
    * replaced, the most groups one dispatch may have, and bit f: queue family f has graphics and compute */
   bool fill;
   VkPipeline fill_pipe;
   VkPipelineLayout fill_layout;
   uint64_t fill_min;
   uint32_t fill_max_groups;
   uint32_t fill_families;
#define X(n, a) PFN_vk##n n;
   FILL_MORE(X)
#undef X
   /* XMX_LAYER_SUBMIT_BARRIER=drop (submit.h). sub: the mode applies to this device. sub_families: bit f, queue
    * family f has graphics or compute. sub_marked: the command buffers that hold nothing but the full barrier
    * (0: a free slot; entries are below sub_hi; sub_nmarked: how many there are). sub_blind: the application has a
    * command buffer command the layer's build does not know, so no further command buffer is taken for one.
    * sub_QueueSubmit...: what the layer hands out for the three submission commands without this mode
    * (XMX_LAYER_PACE's wrappers, else the next layer's functions), sub_next: the same for every command of
    * xsub_cmds (submit_cmds.inc). Both are set for every device of an instance with xinstance.sub, also where the
    * mode does not apply: the layer's functions can reach an application through vkGetInstanceProcAddr. */
   bool sub;
   uint32_t sub_families;
   _Atomic(uintptr_t) sub_marked[XSUB_SLOTS];
   atomic_uint sub_hi, sub_nmarked;
   atomic_bool sub_blind;
   PFN_vkQueueSubmit sub_QueueSubmit;
   PFN_vkQueueSubmit2 sub_QueueSubmit2, sub_QueueSubmit2KHR;
   PFN_vkVoidFunction sub_next[XSUB_NCMDS];
};

/* XMX_LAYER_FILL=cs: a buffer created with the device address usage, not sparse */
struct xfill_buf {
   struct xdevice *dev;            /* first: x_DestroyDevice purges by it */
   VkDeviceSize size;
   _Atomic(VkDeviceAddress) va;    /* vkGetBufferDeviceAddress, asked at the buffer's first replaced fill (0: not yet) */
};

/* XMX_LAYER_DRAWPROF_CMDS_TRACE: a buffer's and an image's creation parameters */
struct xtrbuf {
   struct xdevice *dev;
   VkDeviceSize size;
   VkBufferUsageFlags2 usage;
};

struct xtrimg {
   struct xdevice *dev;
   VkFormat format;
   VkExtent3D extent;
   uint32_t mips, layers;
   VkSampleCountFlagBits samples;
   VkImageUsageFlags usage;
};

struct xsetlayout {
   struct xdevice *dev;                    /* first in every per-handle struct: x_DestroyDevice purges by it */
   VkDescriptorSetLayoutCreateFlags flags;
   uint32_t heap_binding, heap_count;      /* the MUTABLE binding with >= 1000 descriptors, ~0 if none */
   VkDescriptorType mut_types[8];
   uint32_t nmut;
   uint32_t sampler_heap_binding;          /* SAMPLER binding with >= 1000 descriptors, ~0 if none */
   VkSampler static_sampler;               /* first immutable sampler, or 0 */
   unsigned nstatic;
};

struct xpipelayout {
   struct xdevice *dev;
   uint32_t nsets;
   VkDescriptorSetLayout sets[8];
   uint32_t npc;
   VkPushConstantRange pc[8];
   uint32_t push_size;
   VkPipelineLayout ext[1];   /* the layout with the layer's set appended (created on demand) */
   struct xlayer_set *ext_set;
};

struct xlayer_set {
   struct xlayer_set *next;
   VkDescriptorSetLayoutCreateFlags flags;
   VkDescriptorType mut_types[8];
   uint32_t nmut;
   VkDescriptorSetLayout layout;
};

struct xtemplate {
   struct xtemplate *next;
   VkDescriptorSetLayout set_layout;
   uint32_t set_index;
   uint8_t *data;
   size_t n;
   struct anvbin bin;
};

/* a replaced pipeline: what each dispatch needs */
struct xkernel {
   struct xdevice *dev;
   VkPipelineLayout layout;     /* vkd3d's layout + the layer's set */
   uint32_t set_index;          /* the layer's set */
   VkDescriptorSetLayout lset;
   struct xlayer_set *ls;
   uint32_t heap_set, heap_binding, heap_count;
   uint32_t nsurf, table_off[24], elem[24];
   bool sampler;
   bool vkpush;                 /* a Vulkan game's kernel: its descriptors come from the XeSS push (vkwrap), not a heap */
   bool heap;                   /* VK_EXT_descriptor_heap mode: the kernel finds its surfaces itself, nothing per dispatch */
   int sampler_mode;            /* 0 static, 1 heap, 2 default, 3 the push's */
   VkSampler static_sampler;
   uint32_t sampler_heap_set, sampler_heap_binding, sampler_pc_off;
   char hash[17];
   int prof;                    /* its slot in prof.c, -1 if none */
};

/* the layer's command buffers of a command pool (the application synchronises the pool, so the list needs no lock) */
struct xcmdpool {
   struct xdevice *dev;
   VkCommandPool handle;
   struct xcmd *cmds;
   struct xcmdpool *next;       /* x_DestroyDevice's list */
};

struct xcmd {
   VkCommandBuffer handle;
   struct xcmdpool *pool;
   struct xcmd *prev, *next;    /* in pool->cmds */
   struct xdevice *dev;
   struct xkernel *bound;
   VkDescriptorSet sets[8];
   uint8_t pc[XMX_PC_BYTES];
   /* the layer's descriptor pools of this command buffer, reset when it is begun again */
   VkDescriptorPool pools[64];
   unsigned npools;
   uint64_t pools_full;         /* bit i: pools[i] ran out since the last reset */
   struct xlayer_set *pool_ls[64];
   /* the last XeSS descriptor push (Vulkan games, vkwrap): resources in kernel order, the first sampler */
   uint32_t vk_n;
   VkDescriptorType vk_type[NSURF_BINDINGS];
   VkDescriptorImageInfo vk_img[NSURF_BINDINGS];
   VkDescriptorBufferInfo vk_buf[NSURF_BINDINGS];
   VkSampler vk_sampler;
   bool vk_pushed;
   /* XMX_LAYER_PROF (primary command buffers): the time stamps recorded since the last begin */
   bool primary;
   VkQueryPool qp;
   uint32_t nq;
   unsigned qlost;
   int qk[PROF_QUERIES / 2];
   bool in_run;                 /* mode 2: a run's first time stamp is written, its last not yet */
   /* XMX_LAYER_DRAWPROF: its pool's queue family + 1 (0: not known), the bound pipelines and the time stamps of this
    * recording (dok: a primary command buffer begun while recording, on a queue family that is timed) */
   uint32_t family1;
   struct xdp_pipe *dgfx, *dcmp;
   VkQueryPool dqp;
   uint32_t dnq;
   unsigned dlost;
   bool dok;
   struct xdp_pipe **dk;        /* dev->dp_queries / 2 */
   /* XMX_LAYER_DRAWPROF_CMDS: the command buffer's own pair in slots 0 and 1 (dcb 1: begun, 2: ended too); dnots: no
    * time stamp may go here (a render pass instance with multiview or with secondary command buffer contents only,
    * or between a suspension and its resumption); drflags: the flags of the current vkCmdBeginRendering */
   uint8_t dcb;
   bool dnots;
   VkRenderingFlags drflags;
   /* XMX_LAYER_DRAWPROF_CMDS_TRACE: the number of this recording of the command buffer (1, 2, ... over all of
    * them), its traced calls so far, and the first slots of the traced calls with a pair (logged at the harvest) */
   uint32_t dseq, dtri;
   struct dpt_pair { uint32_t slot, i; } *dtr;
   uint32_t dtrn, dtrcap;
   /* XMX_LAYER_FSR=fixed: the shading rate state (fsr.h), the bound graphics pipeline as the application named it and
    * its entry (looked up again once a pipeline was destroyed since: fsr_gone), and this recording's counts for the
    * log (XFSR_C_*) */
   struct xfsr_cmd fsr;
   VkPipeline fsr_app;
   struct xfsr_pipe *fsr_e;
   unsigned fsr_gone;
   uint32_t fsr_n[XFSR_C_N];
   /* XMX_LAYER_FILL=cs: what a replaced fill has to put back, and what forbids replacing one. cs_app: the compute
    * pipeline the application bound last in this recording (the driver's, until the layer binds its fill pipeline);
    * pc_low: the application pushed compute push constants in the bytes the fill pipeline's own take (0 to 15; pc
    * above has them); fill_cond: conditional rendering is active; fill_statq: active pipeline statistics queries
    * that count compute shader invocations */
   VkPipeline cs_app;
   bool pc_low;
   bool fill_cond;
   uint32_t fill_statq;
   /* XMX_LAYER_SUBMIT_BARRIER=drop: XSUB_C_* (submit.h), and its slot in the device's sub_marked while MARKED */
   uint8_t sub_state, sub_slot;
};

/* The device of a handle. Called by every hooked command, so the last device found is kept: a game has one. */
static _Atomic(struct xdevice *) last_dev;
static struct xdevice *
dev_of(void *h)
{
   const uint64_t k = DKEY(h);
   struct xdevice *d = atomic_load_explicit(&last_dev, memory_order_acquire);
   if (d && d->key == k)
      return d;
   d = xmap_get(&devices, k);
   if (d)
      atomic_store_explicit(&last_dev, d, memory_order_release);
   return d;
}

/* The layer's state of a command buffer, also on every hooked command: each recording thread keeps the last one it
 * looked up. Freeing command buffers bumps cmd_epoch, which empties every thread's cache. */
static atomic_uint cmd_epoch;
static _Thread_local struct { VkCommandBuffer cb; struct xcmd *c; unsigned epoch; } cmd_cache;
static struct xcmd *
cmd_of(VkCommandBuffer cb)
{
   const unsigned e = atomic_load_explicit(&cmd_epoch, memory_order_acquire);
   if (cmd_cache.cb == cb && cmd_cache.epoch == e)
      return cmd_cache.c;
   struct xcmd *c = xmap_get(&cmdbufs, (uint64_t)(uintptr_t)cb);
   cmd_cache.cb = cb;
   cmd_cache.c = c;
   cmd_cache.epoch = e;
   return c;
}

/* ---- XMX_LAYER_FSR=fixed (fsr.h): pipelines with the dynamic shading rate, their shader code, their layouts ---- */

/* The SPIR-V of a shader module with a graphics stage, kept once per content: a dynamic variant is created long after
 * the application's call, when its modules may be gone (vkd3d-proton destroys them right after the pipeline). */
struct xfsr_code {
   struct xfsr_code *next;   /* others with the same hash */
   uint64_t hash;
   uint32_t refs;            /* modules and kept create infos */
   unsigned flags;           /* xfsr_spv_flags */
   size_t size;              /* bytes */
   uint32_t code[];
};

struct xfsr_mod {
   struct xdevice *dev;      /* first: x_DestroyDevice purges by it */
   struct xfsr_code *code;
};

/* A pipeline layout or a pipeline library that kept create infos name (key: its handle, in fsr_layouts or fsr_libs).
 * The application may destroy a layout as soon as its pipelines exist, and drivers let it destroy a library once the
 * pipeline is linked, but the dynamic variant is created later from both. So the layer holds them: while an entry
 * needs one, the application's destruction is only noted, and the layer destroys the driver's object when the last
 * entry lets go. Only objects made without allocation callbacks are held (fsr_plan_one). */
struct xfsr_held {
   struct xdevice *dev;      /* first: fsr_device_gone purges by it */
   struct xmap *map;         /* &fsr_layouts or &fsr_libs */
   uint64_t key;
   uint32_t refs;
   bool gone;                /* the application destroyed it */
};

/* a graphics pipeline, or a library of one, that the application created with the dynamic shading rate */
struct xfsr_pipe {
   struct xdevice *dev;
   VkPipeline app;                  /* the application's handle: the fixed variant, or the pipeline as made */
   _Atomic(VkPipeline) dyn;         /* XFSR_PIPE_VAR: the dynamic variant, created on first need */
   atomic_bool failed;              /* ... which could not be created */
   atomic_uint refs;                /* the application's handle, and each pipeline linked from this library */
   uint8_t kind;                    /* XFSR_PIPE_VAR or XFSR_PIPE_PASS (left as made) */
   uint8_t what;                    /* XFSR_FIXED_* (VAR) or the xfsr_reason (PASS), for the log */
   bool prim;                       /* may write a primitive shading rate */
   mtx_t mtx;                       /* the creation of dyn */
   struct xfsr_saved *saved;        /* VAR: the create info, until dyn exists or cannot */
   struct xfsr_held *layout;        /* ... and its layout, held as long */
   uint32_t nlibs;                  /* VAR: the libraries it links; of each, as long as this entry lives, either */
   struct xfsr_pipe **parents;      /* its entry (a reference), if the library has the dynamic rate too, */
   struct xfsr_held **held;         /* or the library itself: dyn is linked from it, and so is what links dyn */
};

static atomic_uint fsr_gone;        /* bumped when a pipeline leaves fsr_pipes: command buffers look theirs up again */

static uint64_t
fsr_hash(const uint32_t *w, size_t words)
{
   uint64_t h = 0x9e3779b97f4a7c15ull ^ words;
   for (size_t i = 0; i < words; i++) {
      h = (h ^ w[i]) * 0xff51afd7ed558ccdull;
      h ^= h >> 32;
   }
   return h == 0 || h == ~(uint64_t)0 ? 1 : h;   /* not the map's two reserved keys */
}

/* XMX_LAYER_FSR_KEEP: the most memory in MiB kept for dynamic variants, the SPIR-V of shader modules and the copies of
 * create infos (default 512: a benchmark run of Forza Horizon 6 keeps 246 MiB, and it grows with the number of
 * pipelines a game creates). From there on no more code is kept, and new pipelines with the dynamic shading rate are left as the
 * application made them ("kept code at its cap" in the log): the driver compiles their fragment shaders for coarse
 * pixels, as without the layer. What is kept goes when the pipelines go, and below the cap new ones get fixed variants
 * again. */
static uint64_t
fsr_keep_cap(void)
{
   static atomic_uint_fast64_t cap;   /* bytes + 1, 0 until read */
   uint_fast64_t c = atomic_load_explicit(&cap, memory_order_relaxed);
   if (!c) {
      const char *s = getenv("XMX_LAYER_FSR_KEEP");
      unsigned long long mib = 512;
      char *end;
      if (s && s[0] >= '0' && s[0] <= '9') {
         const unsigned long long v = strtoull(s, &end, 10);
         if (!*end && v <= 1048576)
            mib = v;
      }
      c = ((uint_fast64_t)mib << 20) + 1;
      atomic_store_explicit(&cap, c, memory_order_relaxed);
   }
   return c - 1;
}

/* true (and a line in the log the first time) when what is kept has reached the cap */
static bool
fsr_over_cap(void)
{
   const uint64_t kept = atomic_load_explicit(&xfsr_stats.code.bytes, memory_order_relaxed) +
                         atomic_load_explicit(&xfsr_stats.saved.bytes, memory_order_relaxed);
   if (kept < fsr_keep_cap())
      return false;
   static atomic_flag said = ATOMIC_FLAG_INIT;
   if (!atomic_flag_test_and_set(&said))
      xlog("fsr: what is kept for dynamic variants has reached %.1f MiB (XMX_LAYER_FSR_KEEP, default 512): from now "
           "on, pipelines with the dynamic shading rate are left as the application makes them", kept / 1048576.0);
   return true;
}

/* the kept copy of a module's code, with a reference; NULL: not SPIR-V with a graphics stage, no memory, or new code
 * over the cap */
static struct xfsr_code *
fsr_code_get(const uint32_t *code, size_t bytes)
{
   const size_t words = bytes / 4;
   const unsigned fl = xfsr_spv_flags(code, words);
   if (!(fl & XFSR_SPV_OK) || !(fl & XFSR_SPV_GRAPHICS))
      return NULL;
   const uint64_t h = fsr_hash(code, words);
   mtx_lock(&fsr_mtx);
   struct xfsr_code *const head = xmap_get(&fsr_codes, h), *c = head;
   while (c && (c->size != words * 4 || memcmp(c->code, code, words * 4)))
      c = c->next;
   if (!c && !fsr_over_cap() && (c = malloc(sizeof(*c) + words * 4))) {
      c->next = head;
      c->hash = h;
      c->refs = 0;
      c->flags = fl;
      c->size = words * 4;
      memcpy(c->code, code, words * 4);
      xmap_put(&fsr_codes, h, c);
      xfsr_keep(&xfsr_stats.code, c->size);
   }
   if (c)
      c->refs++;
   mtx_unlock(&fsr_mtx);
   return c;
}

static void
fsr_code_put(struct xfsr_code *c)
{
   mtx_lock(&fsr_mtx);
   if (--c->refs == 0) {
      struct xfsr_code *h = xmap_get(&fsr_codes, c->hash);
      if (h != c) {
         while (h->next != c)
            h = h->next;
         h->next = c->next;
      } else if (c->next) {
         xmap_put(&fsr_codes, c->hash, c->next);
      } else {
         xmap_take(&fsr_codes, c->hash);
      }
      xfsr_unkeep(&xfsr_stats.code, c->size);
      free(c);
   }
   mtx_unlock(&fsr_mtx);
}

/* a shader module was created / is destroyed */
static void
fsr_module_gone(VkShaderModule m)
{
   struct xfsr_mod *e = xmap_take(&fsr_mods, HKEY(m));
   if (e) {
      fsr_code_put(e->code);
      free(e);
   }
}

static void
fsr_module(struct xdevice *d, VkShaderModule m, const VkShaderModuleCreateInfo *ci)
{
   if (xmap_get(&fsr_mods, HKEY(m)))
      fsr_module_gone(m);   /* a stale entry of a reused handle */
   struct xfsr_code *c = fsr_code_get(ci->pCode, ci->codeSize);
   struct xfsr_mod *e = c ? malloc(sizeof(*e)) : NULL;
   if (!e) {
      if (c)
         fsr_code_put(c);
      return;
   }
   e->dev = d;
   e->code = c;
   xmap_put(&fsr_mods, HKEY(m), e);
}

/* xfsr_save's access to the code of a stage: of its module, or of the VkShaderModuleCreateInfo chained to it */
static void *
fsr_stage_code(void *user, const VkPipelineShaderStageCreateInfo *st, unsigned *flags)
{
   struct xfsr_code *c = NULL;
   if (st->module != VK_NULL_HANDLE) {
      mtx_lock(&fsr_mtx);
      const struct xfsr_mod *m = xmap_get(&fsr_mods, HKEY(st->module));
      if (m) {
         c = m->code;
         c->refs++;
      }
      mtx_unlock(&fsr_mtx);
   } else {
      for (const VkBaseInStructure *s = st->pNext; s && !c; s = s->pNext)
         if (s->sType == VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO)
            c = fsr_code_get(((const VkShaderModuleCreateInfo *)s)->pCode,
                             ((const VkShaderModuleCreateInfo *)s)->codeSize);
   }
   if (c)
      *flags = c->flags;
   return c;
}

static void
fsr_stage_code_put(void *user, void *code)
{
   fsr_code_put(code);
}

static const struct xfsr_code_ops fsr_code_ops = { fsr_stage_code, fsr_stage_code_put, NULL };

/* holds a layout (map = &fsr_layouts) or a library (&fsr_libs) for an entry; NULL: no memory */
static struct xfsr_held *
fsr_hold(struct xdevice *d, struct xmap *map, uint64_t key)
{
   if (!key)
      return NULL;
   mtx_lock(&fsr_mtx);
   struct xfsr_held *r = xmap_get(map, key);
   if (!r && (r = calloc(1, sizeof(*r)))) {
      r->dev = d;
      r->map = map;
      r->key = key;
      xmap_put(map, key, r);
   }
   if (r)
      r->refs++;
   mtx_unlock(&fsr_mtx);
   return r;
}

/* an entry lets go of what *slot holds; the last one destroys it if the application already has */
static void
fsr_unhold(struct xfsr_held **slot)
{
   mtx_lock(&fsr_mtx);
   struct xfsr_held *r = *slot;
   *slot = NULL;
   const bool last = r && --r->refs == 0;
   if (last)
      xmap_take(r->map, r->key);
   mtx_unlock(&fsr_mtx);
   if (!last)
      return;
   if (r->gone && r->map == &fsr_libs)
      r->dev->DestroyPipeline(r->dev->handle, (VkPipeline)r->key, NULL);
   else if (r->gone)
      r->dev->DestroyPipelineLayout(r->dev->handle, (VkPipelineLayout)r->key, NULL);
   free(r);
}

/* The application destroys a pipeline layout or a pipeline library. True: an entry holds it, and the layer destroys
 * the driver's object when the last one lets go (without allocation callbacks, as it was created). */
static bool
fsr_held_gone(struct xmap *map, uint64_t key)
{
   mtx_lock(&fsr_mtx);
   struct xfsr_held *r = xmap_get(map, key);
   if (r)
      r->gone = true;
   mtx_unlock(&fsr_mtx);
   return r != NULL;
}

/* gives up the kept create info of an entry (e->mtx held, or nobody else has the entry) */
static void
fsr_drop_saved(struct xfsr_pipe *e)
{
   struct xfsr_saved *const s = e->saved;
   if (s) {
      e->saved = NULL;
      xfsr_unkeep(&xfsr_stats.saved, s->bytes);
      xfsr_saved_free(s);
   }
   fsr_unhold(&e->layout);
}

static void fsr_pipe_unref(struct xdevice *d, struct xfsr_pipe *e);

/* gives up what an entry has of the libraries it links (nobody else has the entry) */
static void
fsr_drop_libs(struct xdevice *d, struct xfsr_pipe *e)
{
   for (uint32_t i = 0; i < e->nlibs; i++) {
      if (e->parents[i])
         fsr_pipe_unref(d, e->parents[i]);
      fsr_unhold(&e->held[i]);
   }
   free(e->parents);   /* one block with held */
   e->parents = NULL;
   e->held = NULL;
   e->nlibs = 0;
}

static void
fsr_pipe_unref(struct xdevice *d, struct xfsr_pipe *e)
{
   if (atomic_fetch_sub(&e->refs, 1) != 1)
      return;
   /* the dynamic variant before the libraries it is linked from */
   const VkPipeline dyn = atomic_load(&e->dyn);
   if (dyn)
      d->DestroyPipeline(d->handle, dyn, NULL);
   fsr_drop_saved(e);
   fsr_drop_libs(d, e);
   mtx_destroy(&e->mtx);
   free(e);
}

/* The pipeline of a kept create info: its stages get modules made from the kept code, its libraries with an entry
 * are replaced by their dynamic variants. *mods (ncode of them) are to be destroyed after the pipeline was created. */
static bool
fsr_saved_prepare(struct xdevice *d, struct xfsr_saved *s, struct xfsr_pipe *const *parents, VkShaderModule **mods)
{
   VkPipelineShaderStageCreateInfo *st = (VkPipelineShaderStageCreateInfo *)s->ci.pStages;
   *mods = calloc(s->ncode ? s->ncode : 1, sizeof(**mods));
   if (!*mods)
      return false;
   for (uint32_t i = 0; i < s->ncode; i++) {
      const struct xfsr_code *c = s->code[i];
      const VkShaderModuleCreateInfo mi = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, c->size, c->code };
      if (d->CreateShaderModule(d->handle, &mi, NULL, &(*mods)[i]) != VK_SUCCESS)
         return false;
      st[i].module = (*mods)[i];
   }
   for (uint32_t i = 0; parents && i < s->nlibs; i++)
      if (parents[i]) {
         s->libs[i] = atomic_load(&parents[i]->dyn);
         if (s->libs[i] == VK_NULL_HANDLE)
            return false;
      }
   return true;
}

static void
fsr_saved_done(struct xdevice *d, const struct xfsr_saved *s, VkShaderModule *mods)
{
   for (uint32_t i = 0; mods && i < s->ncode; i++)
      if (mods[i])
         d->DestroyShaderModule(d->handle, mods[i], NULL);
   free(mods);
}

/* The dynamic variant of a pipeline, created at its first need: the pipeline as the application asked for it. NULL
 * if it cannot be created (logged once): the fixed variant then stays bound, and the draw is shaded at 1x1. */
static VkPipeline
fsr_get_dyn(struct xdevice *d, struct xfsr_pipe *e)
{
   VkPipeline p = atomic_load_explicit(&e->dyn, memory_order_acquire);
   if (p || e->kind != XFSR_PIPE_VAR || atomic_load_explicit(&e->failed, memory_order_acquire))
      return p;
   /* the libraries it links first, before this entry's lock is taken (theirs never need it) */
   bool ok = true;
   for (uint32_t i = 0; i < e->nlibs; i++)
      if (e->parents[i] && !fsr_get_dyn(d, e->parents[i]))
         ok = false;
   mtx_lock(&e->mtx);
   p = atomic_load(&e->dyn);
   if (!p && e->saved) {
      VkShaderModule *mods = NULL;
      VkResult r = VK_ERROR_INITIALIZATION_FAILED;
      struct timespec t0, t1;
      clock_gettime(CLOCK_MONOTONIC, &t0);
      xfsr_saved_lazy(e->saved);
      if (ok && fsr_saved_prepare(d, e->saved, e->parents, &mods))
         r = d->CreateGraphicsPipelines(d->handle, VK_NULL_HANDLE, 1, &e->saved->ci, NULL, &p);
      fsr_saved_done(d, e->saved, mods);
      clock_gettime(CLOCK_MONOTONIC, &t1);
      const uint64_t ns = (uint64_t)((t1.tv_sec - t0.tv_sec) * 1000000000ll + (t1.tv_nsec - t0.tv_nsec));
      if (r == VK_SUCCESS && p) {
         atomic_store_explicit(&e->dyn, p, memory_order_release);
         const uint64_t n = atomic_fetch_add(&xfsr_stats.dyn_made, 1) + 1;
         atomic_fetch_add(&xfsr_stats.dyn_ns, ns);
         if (n <= 64 || !(n & (n - 1)) || !(n & 255))
            xlog("fsr: dynamic variant %llu: of %s 0x%llx, created in %.1f ms", (unsigned long long)n,
                 e->what == XFSR_FIXED_LIBRARY ? "library" : "pipeline", (unsigned long long)HKEY(e->app), ns / 1e6);
      } else {
         p = VK_NULL_HANDLE;
         atomic_store_explicit(&e->failed, true, memory_order_release);
         atomic_fetch_add(&xfsr_stats.dyn_failed, 1);
         xlog("fsr: the dynamic variant of %s 0x%llx cannot be created (%s, result %d): where it is needed, the "
              "pipeline shades at 1x1 instead of the rate the application set",
              e->what == XFSR_FIXED_LIBRARY ? "library" : "pipeline", (unsigned long long)HKEY(e->app),
              ok ? "the driver refused it" : "a library it links has none", r);
      }
      fsr_drop_saved(e);
   }
   mtx_unlock(&e->mtx);
   return p;
}

/* The entry of a pipeline (NULL: none, the pipeline has a static rate), on every graphics bind: a lookup without a
 * lock, so that recording threads do not wait for each other (struct xlmap). */
static struct xfsr_pipe *
fsr_of(VkPipeline p)
{
   return xlmap_get(&fsr_pipes, HKEY(p));
}

/* what one create info of a vkCreateGraphicsPipelines call becomes */
struct fsr_plan {
   struct xfsr_pipe *e;                    /* its entry, if the pipeline is created (NULL: a static rate) */
   VkPipelineDynamicStateCreateInfo dyn;   /* the fixed variant's dynamic state */
   VkDynamicState *dyn_mem;
   uint8_t why;                            /* the xfsr_reason it is left as made for, XFSR_OK for a fixed variant */
   void *relink;                           /* left as made but linked from fixed variants: its chain (xfsr_relink) */
   bool stuck;                             /* ... which could not be made: linked from the fixed variants */
   bool cb_lib;                            /* a library made with allocation callbacks */
};

/* Decides what becomes of one create info. Returns 1 if *mod (a copy of *ci) was changed, 0 if not, and -1 if there
 * is no memory for the pipeline's entry: it must not be created then, the layer could not follow its rate. */
static int
fsr_plan_one(struct xdevice *d, const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *alloc,
             struct fsr_plan *pl, VkGraphicsPipelineCreateInfo *mod)
{
   struct xfsr_info in;
   xfsr_classify(ci, &in);
   pl->cb_lib = alloc && (in.flags & VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR);
   const uint32_t nlibs = in.libs ? in.libs->libraryCount : 0;
   /* the libraries it links that have the dynamic rate: fixed variants (var) or left as made (pass); cb: one of the
    * others was made with allocation callbacks */
   bool var = false, pass = false, prim = false, cb = false;
   for (uint32_t i = 0; i < nlibs; i++) {
      const struct xfsr_pipe *l = fsr_of(in.libs->pLibraries[i]);
      if (l) {
         var |= l->kind == XFSR_PIPE_VAR;
         pass |= l->kind != XFSR_PIPE_VAR;
         prim |= l->prim;
      } else if (xmap_get(&fsr_cb_libs, HKEY(in.libs->pLibraries[i]))) {
         cb = true;
      }
   }
   /* Its own shading rate state decides, else its libraries'. A static rate: as made, and no entry. (A static rate
    * of its own with a dynamic one in a library is not valid; with fixed variants linked the result is static.) */
   if (in.rate ? !in.dyn_rate : !(var || pass))
      return 0;
   struct xfsr_pipe *e = calloc(1, sizeof(*e));
   if (!e)
      return -1;
   e->dev = d;
   atomic_init(&e->refs, 1);
   mtx_init(&e->mtx, mtx_plain);
   pl->e = e;

   /* The layout and the libraries of a kept create info are held for the dynamic variant (struct xfsr_held), which
    * the layer can only do with objects made without allocation callbacks. */
   enum xfsr_reason why = alloc ? XFSR_R_ALLOCATOR : xfsr_check(ci, &in);
   if (why == XFSR_OK && (cb || (ci->layout != VK_NULL_HANDLE && xmap_get(&fsr_cb_layouts, HKEY(ci->layout)))))
      why = XFSR_R_ALLOCATOR;
   if (why == XFSR_OK && pass)
      why = XFSR_R_PART;
   if (why == XFSR_OK && fsr_over_cap())
      why = XFSR_R_CAP;
   struct xfsr_saved *s = NULL;
   if (why == XFSR_OK || var) {
      enum xfsr_reason w = XFSR_OK;
      s = xfsr_save(ci, &in, &fsr_code_ops, &w);
      if (why == XFSR_OK)
         why = w;
   }
   if (why == XFSR_OK && s->ci.layout != VK_NULL_HANDLE &&
       !(e->layout = fsr_hold(d, &fsr_layouts, HKEY(s->ci.layout))))
      why = XFSR_R_MEMORY;
   if (why == XFSR_OK && nlibs && !(e->parents = calloc(nlibs, sizeof(*e->parents) + sizeof(*e->held))))
      why = XFSR_R_MEMORY;
   if (why == XFSR_OK && nlibs) {
      e->held = (struct xfsr_held **)(e->parents + nlibs);
      e->nlibs = nlibs;
      for (uint32_t i = 0; i < nlibs; i++) {
         struct xfsr_pipe *l = fsr_of(in.libs->pLibraries[i]);
         if (l) {
            atomic_fetch_add(&l->refs, 1);
            e->parents[i] = l;
         } else if (!(e->held[i] = fsr_hold(d, &fsr_libs, HKEY(in.libs->pLibraries[i])))) {
            why = XFSR_R_MEMORY;
         }
      }
   }
   if (why == XFSR_OK && in.dyn_rate && !xfsr_dyn_fixed(ci->pDynamicState, &pl->dyn, &pl->dyn_mem))
      why = XFSR_R_MEMORY;
   if (why == XFSR_OK) {
      /* the fixed variant now: without the dynamic state its rate is the static default, 1x1 KEEP KEEP (a chained
       * static rate was checked to say the same); the libraries it links are fixed variants already */
      e->kind = XFSR_PIPE_VAR;
      e->what = (in.flags & VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR) ? XFSR_FIXED_LIBRARY
                : nlibs                                           ? XFSR_FIXED_LINKED
                                                                  : XFSR_FIXED_COMPLETE;
      e->prim = prim || s->prim;
      e->saved = s;
      xfsr_keep(&xfsr_stats.saved, s->bytes);
      if (!in.dyn_rate)
         return 0;   /* only links: nothing of its own to change */
      mod->pDynamicState = &pl->dyn;
      return 1;
   }
   /* left as the application made it */
   e->kind = XFSR_PIPE_PASS;
   e->what = (uint8_t)why;
   pl->why = (uint8_t)why;
   fsr_unhold(&e->layout);
   fsr_drop_libs(d, e);
   free(pl->dyn_mem);
   pl->dyn_mem = NULL;
   xfsr_saved_free(s);
   if (!var)
      return 0;
   /* It links fixed variants of libraries that the application made with the dynamic rate. As made, it is linked
    * from their dynamic variants, created now: the create info is the application's, with those in the place of the
    * fixed variants (xfsr_relink). The entry keeps the libraries' entries, and so their variants, while it lives. */
   VkPipeline *libs = NULL;
   bool nomem = false;
   pl->relink = xfsr_relink(ci->pNext, &libs, &nomem);
   if (pl->relink && !(e->parents = calloc(nlibs, sizeof(*e->parents) + sizeof(*e->held))))
      nomem = true;
   if (nomem)
      return -1;
   bool ok = pl->relink != NULL;
   if (ok) {
      e->held = (struct xfsr_held **)(e->parents + nlibs);
      e->nlibs = nlibs;
   }
   for (uint32_t i = 0; ok && i < nlibs; i++) {
      struct xfsr_pipe *l = fsr_of(in.libs->pLibraries[i]);
      if (l && l->kind == XFSR_PIPE_VAR) {
         atomic_fetch_add(&l->refs, 1);
         e->parents[i] = l;
         ok = (libs[i] = fsr_get_dyn(d, l)) != VK_NULL_HANDLE;
      }
   }
   if (ok) {
      mod->pNext = pl->relink;
      return 1;
   }
   /* That cannot be done: a chained structure before the libraries whose size the layer does not know, or a variant
    * the driver refused. The pipeline is linked from the fixed variants, as the application's create info says
    * (counted and logged). If they are all of its shading rate state, its rate is 1x1 whatever is set: for the layer
    * a fixed variant without a dynamic one. If it has the dynamic rate as state of its own, or links a library left
    * as made, that part takes the rate state: it stays a pipeline left as made, which gets the state the application
    * sets (only the parts from the fixed variants shade at 1x1). */
   fsr_drop_libs(d, e);
   free(pl->relink);
   pl->relink = NULL;
   pl->stuck = true;
   if (in.dyn_rate || pass)
      return 0;
   e->kind = XFSR_PIPE_VAR;
   e->what = XFSR_FIXED_LINKED;
   e->prim = prim;
   atomic_store(&e->failed, true);
   return 0;
}

/* after the driver's call: the entry of a created pipeline, or nothing of a failed one */
static void
fsr_plan_done(struct xdevice *d, struct fsr_plan *pl, VkPipeline p)
{
   struct xfsr_pipe *e = pl->e;
   free(pl->dyn_mem);
   free(pl->relink);
   if (pl->cb_lib && p != VK_NULL_HANDLE)
      xmap_put(&fsr_cb_libs, HKEY(p), d);
   if (!e)
      return;
   if (p == VK_NULL_HANDLE) {
      fsr_pipe_unref(d, e);
      return;
   }
   e->app = p;
   atomic_fetch_add_explicit(&xfsr_stats.seen, 1, memory_order_relaxed);
   if (pl->why == XFSR_OK) {
      atomic_fetch_add_explicit(&xfsr_stats.fixed[e->what], 1, memory_order_relaxed);
   } else {
      const uint64_t n = atomic_fetch_add_explicit(&xfsr_stats.left[pl->why], 1, memory_order_relaxed);
      if (n < 4)
         xlog("fsr: pipeline 0x%llx left as the application made it: %s", (unsigned long long)HKEY(p),
              xfsr_reason_name(pl->why));
      if (pl->stuck && atomic_fetch_add(&xfsr_stats.stuck, 1) < 16)
         xlog("fsr: pipeline 0x%llx links fixed variants and could not be linked from their dynamic variants: %s",
              (unsigned long long)HKEY(p), e->kind == XFSR_PIPE_VAR ? "it shades at 1x1 whatever rate is set"
              : "their parts shade at 1x1, the rest of it gets the rate state the application sets");
   }
   /* old: the entry of a handle whose destruction the layer did not see */
   struct xfsr_pipe *old = xlmap_put(&fsr_pipes, HKEY(p), e);
   if (old) {
      atomic_fetch_add(&fsr_gone, 1);
      fsr_pipe_unref(d, old);
   }
}

static VkResult
fsr_create(struct xdevice *d, VkPipelineCache cache, uint32_t n, const VkGraphicsPipelineCreateInfo *cis,
           const VkAllocationCallbacks *alloc, VkPipeline *out)
{
   struct fsr_plan one, *pl = n == 1 ? &one : malloc(n * sizeof(*pl));
   VkGraphicsPipelineCreateInfo mod1, *mod = n == 1 ? &mod1 : malloc(n * sizeof(*mod));
   int changed = pl && mod ? 0 : -1;
   if (changed == 0) {
      memset(pl, 0, n * sizeof(*pl));
      memcpy(mod, cis, n * sizeof(*mod));
   }
   for (uint32_t i = 0; changed >= 0 && i < n; i++) {
      const int c = fsr_plan_one(d, &cis[i], alloc, &pl[i], &mod[i]);
      changed = c < 0 ? -1 : changed | c;
   }
   VkResult r = VK_ERROR_OUT_OF_HOST_MEMORY;
   if (changed >= 0) {
      r = d->CreateGraphicsPipelines(d->handle, cache, n, changed ? mod : cis, alloc, out);
   } else {
      /* no memory for an entry: a pipeline without one could not be followed, so none is created */
      for (uint32_t i = 0; i < n; i++)
         out[i] = VK_NULL_HANDLE;
   }
   for (uint32_t i = 0; pl && mod && i < n; i++)
      fsr_plan_done(d, &pl[i], out[i]);
   if (n != 1) {
      free(pl);
      free(mod);
   }
   return r;
}

/* The application destroys a pipeline: its entry goes with the application's reference. True: it is a library that
 * entries hold, and the layer destroys the driver's object when the last of them lets go. */
static bool
fsr_pipeline_gone(struct xdevice *d, VkPipeline p)
{
   xmap_take(&fsr_cb_libs, HKEY(p));
   struct xfsr_pipe *e = xlmap_take(&fsr_pipes, HKEY(p));
   if (!e)
      return fsr_held_gone(&fsr_libs, HKEY(p));
   atomic_fetch_add(&fsr_gone, 1);
   fsr_pipe_unref(d, e);
   return false;
}

/* a graphics pipeline is bound */
static void
fsr_bind(struct xdevice *d, struct xcmd *c, VkCommandBuffer cb, VkPipeline p)
{
   struct xfsr_pipe *e = fsr_of(p);
   struct xfsr_act a = xfsr_on_bind(&c->fsr, e ? e->kind : XFSR_PIPE_STATIC, e && e->prim, d->fsr_strict);
   c->fsr_app = p;
   c->fsr_e = e;
   c->fsr_gone = atomic_load_explicit(&fsr_gone, memory_order_acquire);
   VkPipeline q = p;
   if (a.bind == 2 && !(q = fsr_get_dyn(d, e))) {
      xfsr_stay_fixed(&c->fsr);
      a.set = false;
      q = p;
   }
   d->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, q);
   if (a.set)
      d->CmdSetFragmentShadingRateKHR(cb, &c->fsr.size, c->fsr.ops);
   if (e)
      c->fsr_n[e->kind != XFSR_PIPE_VAR ? XFSR_C_BIND_PASS : q == p ? XFSR_C_BIND_FIXED : XFSR_C_BIND_DYN]++;
}

/* Before the bound pipeline's entry is used again: if a pipeline was destroyed since the bind, it is looked up
 * again, and a command buffer whose pipeline is gone has none bound (it cannot be drawn with either). */
static void
fsr_bound(struct xcmd *c)
{
   const unsigned g = atomic_load_explicit(&fsr_gone, memory_order_acquire);
   if (c->fsr.kind == XFSR_PIPE_STATIC || c->fsr_gone == g)
      return;
   c->fsr_gone = g;
   if (fsr_of(c->fsr_app) != c->fsr_e) {
      c->fsr_e = NULL;
      xfsr_on_execute(&c->fsr);
   }
}

/* what a change of the state or of the render pass instance asks for */
static void
fsr_act(struct xdevice *d, struct xcmd *c, VkCommandBuffer cb, struct xfsr_act a)
{
   if (a.bind == 2) {
      const VkPipeline q = fsr_get_dyn(d, c->fsr_e);
      if (q) {
         d->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, q);
         static atomic_uint said;
         if (atomic_fetch_add(&said, 1) < 32)
            xlog("fsr: pipeline 0x%llx switched to its dynamic variant: rate %ux%u, combiner operations %d %d, "
                 "primitive rate %d, attachment %d", (unsigned long long)HKEY(c->fsr_app), c->fsr.size.width,
                 c->fsr.size.height, c->fsr.ops[0], c->fsr.ops[1], c->fsr.prim, c->fsr.att);
         c->fsr_n[XFSR_C_TO_DYN]++;
      } else {
         xfsr_stay_fixed(&c->fsr);
         a.set = false;
      }
   } else if (a.bind == 1) {
      d->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, c->fsr_app);
      c->fsr_n[XFSR_C_TO_FIXED]++;
   }
   if (a.set)
      d->CmdSetFragmentShadingRateKHR(cb, &c->fsr.size, c->fsr.ops);
}

/* a command buffer's counts into the totals (when it is begun again, reset or freed) */
static void
fsr_flush(struct xcmd *c)
{
   for (unsigned i = 0; i < XFSR_C_N; i++)
      if (c->fsr_n[i]) {
         atomic_fetch_add_explicit(&xfsr_stats.cmd[i], c->fsr_n[i], memory_order_relaxed);
         c->fsr_n[i] = 0;
      }
}

/* the counters into the log: every 10 s while they change (at a present), and when a device is destroyed */
static void
fsr_log_stats(bool now)
{
   static atomic_uint_fast64_t next, last;
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC_COARSE, &ts);
   const uint64_t t = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
   uint_fast64_t due = atomic_load_explicit(&next, memory_order_relaxed);
   if (!now && (t < due || !atomic_compare_exchange_strong(&next, &due, t + 10000000000ull)))
      return;
   char line[1200];
   const uint64_t sum = xfsr_stats_line(line, sizeof(line));
   if (atomic_exchange(&last, sum) != sum || now)
      xlog("%s", line);
}

/* ---- self-test and templates ---- */
static VkPipeline
create_from_binary(struct xdevice *d, const uint8_t *data, size_t n, VkPipelineLayout layout, VkResult *res)
{
   VkPipelineBinaryKeyKHR key = { VK_STRUCTURE_TYPE_PIPELINE_BINARY_KEY_KHR, 0, 32 };
   blake3_hasher bh;
   blake3_hasher_init(&bh);
   blake3_hasher_update(&bh, "xess-xmx layer", 14);
   blake3_hasher_update(&bh, data, n);
   blake3_hasher_finalize(&bh, key.key, 32);   /* unique by content */
   VkPipelineBinaryDataKHR bd = { n, (void *)data };
   VkPipelineBinaryKeysAndDataKHR kd = { 1, &key, &bd };
   VkPipelineBinaryCreateInfoKHR bci = { VK_STRUCTURE_TYPE_PIPELINE_BINARY_CREATE_INFO_KHR, 0, &kd, 0, 0 };
   VkPipelineBinaryKHR bin;
   VkPipelineBinaryHandlesInfoKHR hi = { VK_STRUCTURE_TYPE_PIPELINE_BINARY_HANDLES_INFO_KHR, 0, 1, &bin };
   *res = d->CreatePipelineBinariesKHR(d->handle, &bci, NULL, &hi);
   if (*res)
      return VK_NULL_HANDLE;
   VkPipelineBinaryInfoKHR pbi = { VK_STRUCTURE_TYPE_PIPELINE_BINARY_INFO_KHR, 0, 1, &bin };
   /* no layout: a pipeline of vkd3d-proton's VK_EXT_descriptor_heap mode (the binary's bind map is a heap one) */
   VkPipelineCreateFlags2CreateInfo f2 = { VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO, &pbi,
                                           VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT };
   VkComputePipelineCreateInfo ci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                      layout ? (const void *)&pbi : (const void *)&f2, 0,
                                      { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0,
                                        VK_SHADER_STAGE_COMPUTE_BIT, VK_NULL_HANDLE, "main", 0 },
                                      layout, VK_NULL_HANDLE, -1 };
   VkPipeline p = VK_NULL_HANDLE;
   *res = d->CreateComputePipelines(d->handle, VK_NULL_HANDLE, 1, &ci, NULL, &p);
   d->DestroyPipelineBinaryKHR(d->handle, bin, NULL);
   return *res ? VK_NULL_HANDLE : p;
}

/* the layer's set layout for a heap's mutable type list and flags (d->mtx held) */
static struct xlayer_set *
layer_set(struct xdevice *d, const VkDescriptorType *types, uint32_t ntypes, VkDescriptorSetLayoutCreateFlags flags)
{
   flags &= VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
   for (struct xlayer_set *l = d->lsets; l; l = l->next)
      if (l->flags == flags && l->nmut == ntypes && !memcmp(l->mut_types, types, ntypes * sizeof(*types)))
         return l;
   struct xlayer_set *l = calloc(1, sizeof(*l));
   l->flags = flags;
   l->nmut = ntypes;
   memcpy(l->mut_types, types, ntypes * sizeof(*types));
   VkMutableDescriptorTypeListEXT lists[NSURF_BINDINGS + 1];
   VkDescriptorSetLayoutBinding b[NSURF_BINDINGS + 1];
   for (int i = 0; i < NSURF_BINDINGS; i++) {
      b[i] = (VkDescriptorSetLayoutBinding){ i, VK_DESCRIPTOR_TYPE_MUTABLE_EXT, 1, VK_SHADER_STAGE_COMPUTE_BIT, 0 };
      lists[i] = (VkMutableDescriptorTypeListEXT){ ntypes, l->mut_types };
   }
   b[NSURF_BINDINGS] = (VkDescriptorSetLayoutBinding){ SAMPLER_BINDING, VK_DESCRIPTOR_TYPE_SAMPLER, 1,
                                                       VK_SHADER_STAGE_COMPUTE_BIT, 0 };
   lists[NSURF_BINDINGS] = (VkMutableDescriptorTypeListEXT){ 0, 0 };
   VkMutableDescriptorTypeCreateInfoEXT mci = { VK_STRUCTURE_TYPE_MUTABLE_DESCRIPTOR_TYPE_CREATE_INFO_EXT, 0,
                                                NSURF_BINDINGS + 1, lists };
   VkDescriptorSetLayoutCreateInfo ci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &mci, flags,
                                          NSURF_BINDINGS + 1, b };
   if (d->CreateDescriptorSetLayout(d->handle, &ci, NULL, &l->layout)) {
      free(l);
      return NULL;
   }
   l->next = d->lsets;
   d->lsets = l;
   return l;
}

/* the template SPIR-V with its descriptor set number changed to `set` */
static uint32_t *
template_for_set(uint32_t set, size_t *n)
{
   *n = sizeof(xmx_template_spv);
   uint32_t *w = malloc(*n);
   memcpy(w, xmx_template_spv, *n);
   for (size_t i = 5; i < *n / 4;) {
      const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
      if (!wc)
         break;
      if (op == 71 && wc >= 4 && w[i + 2] == 34)   /* OpDecorate <id> DescriptorSet <n> */
         w[i + 3] = set;
      i += wc;
   }
   return w;
}

/* the template exported through a pipeline binary for (layout, set index) (d->mtx held) */
static struct xtemplate *
template_get(struct xdevice *d, VkPipelineLayout layout, struct xlayer_set *ls, uint32_t set_index)
{
   for (struct xtemplate *t = d->templates; t; t = t->next)
      if (t->set_layout == ls->layout && t->set_index == set_index)
         return t;
   size_t n;
   uint32_t *spv = template_for_set(set_index, &n);
   VkShaderModuleCreateInfo smci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, n, spv };
   VkPipelineCreateFlags2CreateInfoKHR f2 = { VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO_KHR, 0,
                                              VK_PIPELINE_CREATE_2_CAPTURE_DATA_BIT_KHR };
   VkComputePipelineCreateInfo ci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, &f2, 0,
                                      { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, &smci, 0,
                                        VK_SHADER_STAGE_COMPUTE_BIT, VK_NULL_HANDLE, "main", 0 },
                                      layout, VK_NULL_HANDLE, -1 };
   VkPipeline p;
   VkResult r = d->CreateComputePipelines(d->handle, VK_NULL_HANDLE, 1, &ci, NULL, &p);
   free(spv);
   if (r) {
      xlog("template pipeline (set %u) failed: %d", set_index, r);
      return NULL;
   }
   VkPipelineBinaryCreateInfoKHR bci = { VK_STRUCTURE_TYPE_PIPELINE_BINARY_CREATE_INFO_KHR, 0, 0, p, 0 };
   VkPipelineBinaryKHR bin[2];
   VkPipelineBinaryHandlesInfoKHR hi = { VK_STRUCTURE_TYPE_PIPELINE_BINARY_HANDLES_INFO_KHR, 0, 0, 0 };
   r = d->CreatePipelineBinariesKHR(d->handle, &bci, NULL, &hi);
   if (r || hi.pipelineBinaryCount != 1) {
      d->DestroyPipeline(d->handle, p, NULL);
      xlog("template binaries: %d (%u)", r, hi.pipelineBinaryCount);
      return NULL;
   }
   hi.pPipelineBinaries = bin;
   r = d->CreatePipelineBinariesKHR(d->handle, &bci, NULL, &hi);
   d->DestroyPipeline(d->handle, p, NULL);
   if (r)
      return NULL;
   VkPipelineBinaryDataInfoKHR di = { VK_STRUCTURE_TYPE_PIPELINE_BINARY_DATA_INFO_KHR, 0, bin[0] };
   VkPipelineBinaryKeyKHR key = { VK_STRUCTURE_TYPE_PIPELINE_BINARY_KEY_KHR };
   size_t dn = 0;   /* the size query must not see a stale size (26.1.2 copies into a NULL buffer otherwise) */
   r = d->GetPipelineBinaryDataKHR(d->handle, &di, &key, &dn, NULL);
   uint8_t *data = r ? NULL : malloc(dn);
   if (data)
      r = d->GetPipelineBinaryDataKHR(d->handle, &di, &key, &dn, data);
   d->DestroyPipelineBinaryKHR(d->handle, bin[0], NULL);
   if (r || !data) {
      free(data);
      return NULL;
   }
   struct xtemplate *t = calloc(1, sizeof(*t));
   char err[200];
   /* 26.1.2: the data is the serialized shader with no leading bytes, aligned from its start (probe, stage 3) */
   bool parsed;
   if (d->L == &d->Lp || d->L == &d->Lf) {
      /* an earlier template showed which build of its Mesa version this driver is */
      parsed = anvbin_parse(d->L, data, dn, 0, 0, 0, &t->bin, err, sizeof(err));
   } else {
      /* The first template tells (anvbin_detect, layouts.h): Mesa as released; this project's patched driver, the
       * same layout with prog_data longer by its C-for-Metal fields (its own kernel injection only takes vkd3d's
       * descriptor heap, so the layer serves XeSS' Vulkan path there too); or a build with this project's
       * performance series, whose push ranges are longer. The last is an unpatched driver in every other respect
       * and gets a slot of its own: d->L == &d->Lp asks for the patched driver all over this file. */
      struct anv_layout lb;
      const enum anvbin_build build = anvbin_detect(d->L, data, dn, 0, &lb, &t->bin, err, sizeof(err));
      parsed = build != ANVBIN_BUILD_NONE;
      if (anvbin_build_is_patched_driver(build)) {
         d->Lp = lb;
         d->L = &d->Lp;
         xlog("template (set %u): the patched driver's layout (prog_data %u bytes)", set_index, lb.pd_size);
      } else if (build == ANVBIN_BUILD_PERF) {
         d->Lf = lb;
         d->L = &d->Lf;
         xlog("template (set %u): the layout of a build with the performance series (push ranges %u bytes)",
              set_index, lb.push_ranges_size);
      }
      if (parsed)
         t->bin.L = d->L;
   }
   if (!parsed) {
      xlog("template (set %u) does not parse: %s", set_index, err);
      free(data);
      free(t);
      return NULL;
   }
   size_t wn;
   uint8_t *w = anvbin_write(&t->bin, &wn);
   const bool same = w && wn == dn && !memcmp(w, data, dn);
   free(w);
   if (!same) {
      xlog("template (set %u): re-serialization differs, layout table does not match this driver", set_index);
      free(data);
      free(t);
      return NULL;
   }
   {
      /* what the driver put into the template's binding table, per set */
      unsigned per_set[256] = { 0 }, minb = ~0u, maxb = 0;
      for (unsigned i = 0; i < t->bin.surface_count; i++) {
         const uint8_t *e = t->bin.surf + i * 16;
         uint32_t bnd;
         memcpy(&bnd, e + BINDING_OFF_binding, 4);
         per_set[e[BINDING_OFF_set]]++;
         if (e[BINDING_OFF_set] == set_index) {
            minb = bnd < minb ? bnd : minb;
            maxb = bnd > maxb ? bnd : maxb;
         }
      }
      char sets[256] = "";
      for (unsigned s = 0; s < 256; s++)
         if (per_set[s])
            snprintf(sets + strlen(sets), sizeof(sets) - strlen(sets), " set%u:%u", s, per_set[s]);
      xlog("template (set %u): %zu bytes, layout type %u, %u surfaces (%s), set %u bindings %u..%u, %u samplers, "
           "used sets %#x/%#x, mask %#x", set_index, dn, t->bin.layout_type, t->bin.surface_count, sets, set_index,
           minb, maxb, t->bin.sampler_count, t->bin.used_surface_sets, t->bin.used_sampler_sets, t->bin.binding_mask);
   }
   t->set_layout = ls->layout;
   t->set_index = set_index;
   t->data = data;
   t->n = dn;
   t->next = d->templates;
   d->templates = t;
   return t;
}

/* vkd3d's layout + the layer's set (d->mtx held) */
static VkPipelineLayout
ext_layout(struct xdevice *d, struct xpipelayout *pl, struct xlayer_set *ls)
{
   if (pl->ext[0] && pl->ext_set == ls)
      return pl->ext[0];
   if (pl->ext[0])
      return VK_NULL_HANDLE;   /* one layer set per layout: a second heap type list is not expected */
   VkDescriptorSetLayout sets[8];
   memcpy(sets, pl->sets, pl->nsets * sizeof(sets[0]));
   sets[pl->nsets] = ls->layout;
   VkPipelineLayoutCreateInfo ci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, 0, 0, pl->nsets + 1, sets,
                                     pl->npc, pl->pc };
   if (d->CreatePipelineLayout(d->handle, &ci, NULL, &pl->ext[0]))
      return VK_NULL_HANDLE;
   pl->ext_set = ls;
   return pl->ext[0];
}

/* The self-test: this driver is one whose layout the layer knows, the template round-trips, and a pipeline can be
 * made from a binary the layer wrote. Only then is the shim's self-test answered. */
static void
self_test(struct xdevice *d)
{
   mtx_lock(&d->mtx);
   if (d->tested) {
      mtx_unlock(&d->mtx);
      return;
   }
   d->tested = true;
   VkPhysicalDeviceDriverProperties drv = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
   VkPhysicalDeviceProperties2 p2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &drv };
   d->inst->GetPhysicalDeviceProperties2(d->phys, &p2);
   d->L = drv.driverID == VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA ? anv_layout_for(drv.driverInfo) : NULL;
   const bool known = d->L != NULL;
   if (!d->binaries || !known || !d->gen) {
      xlog("self-test: not served (%s, %s 0x%04x%s, pipeline binaries %s)", drv.driverInfo,
           p2.properties.deviceName, p2.properties.deviceID, d->gen ? "" : ": not an Xe2 / Xe3 GPU",
           d->binaries ? "on" : "off");
      mtx_unlock(&d->mtx);
      return;
   }
   static const VkDescriptorType deftypes[] = { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,
                                                VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER };
   struct xlayer_set *ls = layer_set(d, deftypes, 4, 0);
   VkPipelineLayout pl = VK_NULL_HANDLE;
   if (ls) {
      VkPipelineLayoutCreateInfo ci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, 0, 0, 1, &ls->layout };
      d->CreatePipelineLayout(d->handle, &ci, NULL, &pl);
   }
   struct xtemplate *t = pl ? template_get(d, pl, ls, 0) : NULL;
   VkResult r = VK_ERROR_UNKNOWN;
   if (t) {
      VkPipeline p = create_from_binary(d, t->data, t->n, pl, &r);
      if (p)
         d->DestroyPipeline(d->handle, p, NULL);
   }
   if (pl)
      d->DestroyPipelineLayout(d->handle, pl, NULL);
   d->ok = t && r == VK_SUCCESS;
   xlog("self-test %s: %s, template %s, pipeline from binary %d", d->ok ? "passed" : "FAILED", drv.driverInfo,
        t ? "round-trips" : "unusable", r);
   if (d->ok && d->L == &d->Lp && !strcmp(d->gen->name, "xe2")) {
      /* the patched driver on Xe2 runs XeSS' Vulkan kernels itself, at their own 256 GRF (vkwrap's driver mode):
       * the layer's 128-GRF ones would only be slower there */
      d->ok = false;
      xlog("self-test: not served on the patched driver on %s (the driver runs the kernels at full GRF)", d->gen->name);
   }
   mtx_unlock(&d->mtx);
}

/* ---- descriptor set layouts / pipeline layouts ---- */
static VKAPI_ATTR VkResult VKAPI_CALL
x_CreateDescriptorSetLayout(VkDevice device, const VkDescriptorSetLayoutCreateInfo *ci,
                            const VkAllocationCallbacks *alloc, VkDescriptorSetLayout *out)
{
   struct xdevice *d = dev_of(device);
   VkResult r = d->CreateDescriptorSetLayout(device, ci, alloc, out);
   if (r)
      return r;
   struct xsetlayout *l = calloc(1, sizeof(*l));
   l->dev = d;
   l->flags = ci->flags;
   l->heap_binding = l->sampler_heap_binding = ~0u;
   const VkMutableDescriptorTypeCreateInfoEXT *mci = NULL;
   for (const VkBaseInStructure *s = ci->pNext; s; s = s->pNext)
      if (s->sType == VK_STRUCTURE_TYPE_MUTABLE_DESCRIPTOR_TYPE_CREATE_INFO_EXT)
         mci = (const void *)s;
   for (uint32_t i = 0; i < ci->bindingCount; i++) {
      const VkDescriptorSetLayoutBinding *b = &ci->pBindings[i];
      if (b->descriptorType == VK_DESCRIPTOR_TYPE_MUTABLE_EXT && b->descriptorCount >= 1000 &&
          l->heap_binding == ~0u) {
         l->heap_binding = b->binding;
         l->heap_count = b->descriptorCount;
         if (mci && i < mci->mutableDescriptorTypeListCount) {
            const VkMutableDescriptorTypeListEXT *ml = &mci->pMutableDescriptorTypeLists[i];
            l->nmut = ml->descriptorTypeCount < 8 ? ml->descriptorTypeCount : 8;
            memcpy(l->mut_types, ml->pDescriptorTypes, l->nmut * sizeof(VkDescriptorType));
         }
      }
      if (b->descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER && b->descriptorCount >= 1000 && !b->pImmutableSamplers &&
          l->sampler_heap_binding == ~0u)
         l->sampler_heap_binding = b->binding;
      if (b->pImmutableSamplers && (b->descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER ||
                                    b->descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)) {
         if (!l->nstatic)
            l->static_sampler = b->pImmutableSamplers[0];
         l->nstatic += b->descriptorCount;
      }
   }
   xmap_put(&set_layouts, HKEY(*out), l);
   return r;
}

static VKAPI_ATTR void VKAPI_CALL
x_DestroyDescriptorSetLayout(VkDevice device, VkDescriptorSetLayout l, const VkAllocationCallbacks *alloc)
{
   struct xdevice *d = dev_of(device);
   if (l)
      free(xmap_take(&set_layouts, HKEY(l)));
   d->DestroyDescriptorSetLayout(device, l, alloc);
}

static VKAPI_ATTR VkResult VKAPI_CALL
x_CreatePipelineLayout(VkDevice device, const VkPipelineLayoutCreateInfo *ci, const VkAllocationCallbacks *alloc,
                       VkPipelineLayout *out)
{
   struct xdevice *d = dev_of(device);
   VkResult r = d->CreatePipelineLayout(device, ci, alloc, out);
   /* XMX_LAYER_FSR=fixed: one made with allocation callbacks cannot be held for a dynamic variant (fsr_plan_one) */
   if (!r && alloc && d->fsr)
      xmap_put(&fsr_cb_layouts, HKEY(*out), d);
   if (r || ci->setLayoutCount > 7 || ci->pushConstantRangeCount > 8)
      return r;
   struct xpipelayout *pl = calloc(1, sizeof(*pl));
   if (!pl)
      return r;
   pl->dev = d;
   pl->nsets = ci->setLayoutCount;
   if (pl->nsets)   /* (the arrays may be NULL when their count is 0) */
      memcpy(pl->sets, ci->pSetLayouts, pl->nsets * sizeof(VkDescriptorSetLayout));
   pl->npc = ci->pushConstantRangeCount;
   if (pl->npc)
      memcpy(pl->pc, ci->pPushConstantRanges, pl->npc * sizeof(VkPushConstantRange));
   for (uint32_t i = 0; i < pl->npc; i++)
      if (pl->pc[i].offset + pl->pc[i].size > pl->push_size)
         pl->push_size = pl->pc[i].offset + pl->pc[i].size;
   xmap_put(&pipe_layouts, HKEY(*out), pl);
   return r;
}

static VKAPI_ATTR void VKAPI_CALL
x_DestroyPipelineLayout(VkDevice device, VkPipelineLayout l, const VkAllocationCallbacks *alloc)
{
   struct xdevice *d = dev_of(device);
   struct xpipelayout *pl = l ? xmap_take(&pipe_layouts, HKEY(l)) : NULL;
   /* the extended layout stays alive while replaced pipelines may still use it: released with the device */
   free(pl);
   /* XMX_LAYER_FSR=fixed: while kept create infos name it, the layer keeps the driver's layout (struct xfsr_held) */
   if (l && d->fsr) {
      xmap_take(&fsr_cb_layouts, HKEY(l));
      if (fsr_held_gone(&fsr_layouts, HKEY(l)))
         return;
   }
   d->DestroyPipelineLayout(device, l, alloc);
}

/* ---- shader modules ---- */
struct xmodule {
   struct xdevice *dev;
   struct xmx_placeholder ph;
   char bind[192];              /* XMX_LAYER_HEAP_LOG: the resources its SPIR-V declares */
};

static bool
hash_known(const char *hash, void *user)
{
   const struct xdevice *d = user;
   char p[700];
   snprintf(p, sizeof(p), "%s/%s.spv", d->dir, hash);
   return access(p, R_OK) == 0;
}

static void
classify_code(struct xdevice *d, const uint32_t *code, size_t size, struct xmx_placeholder *ph)
{
   struct xmx_spv_info info;
   memset(ph, 0, sizeof(*ph));
   if (!code || size < 20 || size > XMX_PH_MAX_SPV_BYTES || !xmx_spv_scan(code, size / 4, &info) || !info.has_magic)
      return;
   xmx_classify(&info, d->dir[0] ? d->dir : NULL, d->dir[0] ? hash_known : NULL, d, ph);
}

static VKAPI_ATTR VkResult VKAPI_CALL
x_CreateShaderModule(VkDevice device, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *alloc,
                     VkShaderModule *out)
{
   struct xdevice *d = dev_of(device);
   VkResult r = d->CreateShaderModule(device, ci, alloc, out);
   if (r)
      return r;
   struct xmx_placeholder ph;
   classify_code(d, ci->pCode, ci->codeSize, &ph);
   if (ph.kind != XMX_PH_NONE) {
      struct xmodule *m = malloc(sizeof(*m));
      m->dev = d;
      m->ph = ph;
      m->bind[0] = 0;
      if (d->heaplog)
         xhl_spv_bindings(ci->pCode, ci->codeSize, m->bind, sizeof(m->bind));
      free(xmap_take(&modules, HKEY(*out)));
      xmap_put(&modules, HKEY(*out), m);
   } else if (xmap_get(&modules, HKEY(*out))) {
      free(xmap_take(&modules, HKEY(*out)));   /* a stale entry of a reused handle */
   }
   if (d->dp)
      xmap_put(&modhash, HKEY(*out), (void *)(uintptr_t)xdp_hash(ci->pCode, ci->codeSize));
   if (d->fsr)
      fsr_module(d, *out, ci);
   return r;
}

static VKAPI_ATTR void VKAPI_CALL
x_DestroyShaderModule(VkDevice device, VkShaderModule m, const VkAllocationCallbacks *alloc)
{
   struct xdevice *d = dev_of(device);
   if (m)
      free(xmap_take(&modules, HKEY(m)));
   if (m && d->dp)
      xmap_take(&modhash, HKEY(m));
   if (m && d->fsr)
      fsr_module_gone(m);
   d->DestroyShaderModule(device, m, alloc);
}

/* ---- XMX_LAYER_DRAWPROF: pipelines by the SPIR-V of their stages ---- */
static uint64_t
dp_stage_hash(const VkPipelineShaderStageCreateInfo *st)
{
   if (st->module != VK_NULL_HANDLE)
      return (uint64_t)(uintptr_t)xmap_get(&modhash, HKEY(st->module));
   for (const VkBaseInStructure *s = st->pNext; s; s = s->pNext)
      if (s->sType == VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO) {
         const VkShaderModuleCreateInfo *m = (const void *)s;
         return xdp_hash(m->pCode, m->codeSize);
      }
   return 0;
}

static void
dp_note(struct xdevice *d, VkPipeline p, uint64_t vs, uint64_t fs, uint64_t oth, uint64_t cs)
{
   struct xdp_pipe *e = p ? xdp_pipe_new(d, vs, fs, oth, cs) : NULL;
   if (!e)
      return;
   /* XMX_LAYER_DRAWPROF_TRACE=<hash prefix>: the creation of a pipeline with such a stage is logged (and its binds) */
   e->trace = xdp_traced(vs) || xdp_traced(fs) || xdp_traced(oth) || xdp_traced(cs);
   if (e->trace)
      xlog("drawprof trace: pipeline 0x%llx (device %p) vs %016llx fs %016llx oth %016llx cs %016llx",
           (unsigned long long)HKEY(p), (void *)d->handle, (unsigned long long)vs, (unsigned long long)fs,
           (unsigned long long)oth, (unsigned long long)cs);
   xmap_put(&dpipes, HKEY(p), e);   /* replaces a destroyed pipeline's entry (kept in the report list) */
}

/* the drawprof entry of a pipeline a command buffer binds, NULL if none */
static struct xdp_pipe *
dp_bind(struct xcmd *c, VkPipeline p)
{
   struct xdp_pipe *e = xmap_get(&dpipes, HKEY(p));
   if (e && e->trace) {
      static atomic_uint binds;
      const unsigned b = atomic_fetch_add(&binds, 1);
      char fam[12] = "?";
      if (c->family1)
         snprintf(fam, sizeof(fam), "%u", c->family1 - 1);
      if (b < 20 || !(b & (b - 1)))
         xlog("drawprof trace: bind #%u of 0x%llx in command buffer %p (primary %d, timed %d, queue family %s)", b + 1,
              (unsigned long long)HKEY(p), (void *)c->handle, c->primary, c->dok, fam);
   }
   return e;
}

static VKAPI_ATTR VkResult VKAPI_CALL
x_CreateGraphicsPipelines(VkDevice device, VkPipelineCache cache, uint32_t n, const VkGraphicsPipelineCreateInfo *cis,
                          const VkAllocationCallbacks *alloc, VkPipeline *out)
{
   struct xdevice *d = dev_of(device);
   /* XMX_LAYER_FSR=fixed: those with the dynamic shading rate are created as fixed variants (fsr_create) */
   VkResult r = d->fsr ? fsr_create(d, cache, n, cis, alloc, out)
                       : d->CreateGraphicsPipelines(device, cache, n, cis, alloc, out);
   if (!d->dp || r < 0)
      return r;
   for (uint32_t i = 0; i < n; i++) {
      uint64_t vs = 0, fs = 0, oth = 0;
      for (uint32_t s = 0; s < cis[i].stageCount; s++) {
         const uint64_t h = dp_stage_hash(&cis[i].pStages[s]);
         switch (cis[i].pStages[s].stage) {
         case VK_SHADER_STAGE_VERTEX_BIT: vs = h; break;
         case VK_SHADER_STAGE_FRAGMENT_BIT: fs = h; break;
         default: oth = oth * 31 + h; break;
         }
      }
      /* graphics pipeline libraries: the linked pipeline has the stages of its parts */
      for (const VkBaseInStructure *s = cis[i].pNext; s; s = s->pNext)
         if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR) {
            const VkPipelineLibraryCreateInfoKHR *li = (const void *)s;
            for (uint32_t l = 0; l < li->libraryCount; l++) {
               const struct xdp_pipe *e = xmap_get(&dpipes, HKEY(li->pLibraries[l]));
               if (!e)
                  continue;
               vs = vs ? vs : e->vs;
               fs = fs ? fs : e->fs;
               oth = oth ? oth : e->oth;
            }
         }
      dp_note(d, out[i], vs, fs, oth, 0);
   }
   return r;
}

/* ---- pipelines ---- */
static atomic_uint replaced_count;   /* replaced pipelines alive: none, no lookup on a compute bind */

/* The replaced kernel of a pipeline (NULL for any other), on every compute bind: each recording thread keeps the
 * last lookups. Every change of `pipelines` bumps pipe_epoch after it, which empties every thread's cache, so a
 * destroyed pipeline's handle reused for another pipeline is looked up again. */
static atomic_uint pipe_epoch;
#define PIPE_CACHE 8
static _Thread_local struct { VkPipeline p; struct xkernel *k; unsigned epoch; } pipe_cache[PIPE_CACHE];
static struct xkernel *
kernel_of(VkPipeline p)
{
   const unsigned e = atomic_load_explicit(&pipe_epoch, memory_order_acquire);
   const unsigned s = (unsigned)((HKEY(p) * 0x9e3779b97f4a7c15ull) >> 61) & (PIPE_CACHE - 1);
   if (pipe_cache[s].p == p && pipe_cache[s].epoch == e)
      return pipe_cache[s].k;
   struct xkernel *k = xmap_get(&pipelines, HKEY(p));
   pipe_cache[s].p = p;
   pipe_cache[s].k = k;
   pipe_cache[s].epoch = e;
   return k;
}

/* ---- vkd3d-proton's VK_EXT_descriptor_heap mode: its descriptor mappings (docs/dev/descriptor-heap-design.md) ----
 * A placeholder pipeline in that mode has no layout. Descriptor table t of the root signature is "set t" of the stage's
 * mapping, its descriptor k binding k, at heap byte offset heapOffset + push[pushOffset] * heapIndexStride +
 * k * heapArrayStride (HEAP_WITH_PUSH_INDEX); images take the lower half of vkd3d-proton's descriptor, buffers the raw
 * SSBO in the upper half (a mapping of their own). */

/* a pipeline created in that mode: VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT, or no layout and a descriptor mapping
 * in its stage */
static bool
heap_pipeline(const VkComputePipelineCreateInfo *ci)
{
   for (const VkBaseInStructure *s = ci->pNext; s; s = s->pNext)
      if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO &&
          (((const VkPipelineCreateFlags2CreateInfo *)s)->flags & VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT))
         return true;
   if (ci->layout == VK_NULL_HANDLE)
      for (const VkBaseInStructure *s = ci->stage.pNext; s; s = s->pNext)
         if (s->sType == VK_STRUCTURE_TYPE_SHADER_DESCRIPTOR_SET_AND_BINDING_MAPPING_INFO_EXT)
            return true;
   return false;
}

static const VkShaderDescriptorSetAndBindingMappingInfoEXT *
heap_mapping_info(const VkComputePipelineCreateInfo *ci)
{
   for (const VkBaseInStructure *s = ci->stage.pNext; s; s = s->pNext)
      if (s->sType == VK_STRUCTURE_TYPE_SHADER_DESCRIPTOR_SET_AND_BINDING_MAPPING_INFO_EXT)
         return (const void *)s;
   return NULL;
}

#define HEAP_IMG_BITS (VK_SPIRV_RESOURCE_TYPE_SAMPLED_IMAGE_BIT_EXT | VK_SPIRV_RESOURCE_TYPE_READ_ONLY_IMAGE_BIT_EXT | \
                       VK_SPIRV_RESOURCE_TYPE_READ_WRITE_IMAGE_BIT_EXT)
#define HEAP_BUF_BITS (VK_SPIRV_RESOURCE_TYPE_READ_ONLY_STORAGE_BUFFER_BIT_EXT | \
                       VK_SPIRV_RESOURCE_TYPE_READ_WRITE_STORAGE_BUFFER_BIT_EXT)

/* the mapping of (set, binding) for resources of `bits`; NULL if none */
static const VkDescriptorSetAndBindingMappingEXT *
heap_find(const VkShaderDescriptorSetAndBindingMappingInfoEXT *mi, uint32_t set, uint32_t binding, uint32_t bits)
{
   for (uint32_t i = 0; i < mi->mappingCount; i++) {
      const VkDescriptorSetAndBindingMappingEXT *m = &mi->pMappings[i];
      if (m->descriptorSet == set && binding >= m->firstBinding &&
          (m->bindingCount == UINT32_MAX || binding - m->firstBinding < m->bindingCount) && (m->resourceMask & bits))
         return m;
   }
   return NULL;
}

/* a mapping the heap prologue can follow: a push-index table whose index is a dword of the 256 bytes of push data and
 * whose stride is a power of two (a shift); why says what is wrong otherwise */
static bool
heap_push_index_ok(const VkDescriptorSetAndBindingMappingEXT *m, char *why, size_t whylen)
{
   if (!m || m->source != VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_PUSH_INDEX_EXT) {
      snprintf(why, whylen, m ? "mapping not HEAP_WITH_PUSH_INDEX (source %d)" : "no mapping for its table",
               m ? (int)m->source : 0);
      return false;
   }
   const VkDescriptorMappingSourcePushIndexEXT *pi = &m->sourceData.pushIndex;
   const uint32_t st = pi->heapIndexStride;
   if (pi->pushOffset % 4 || pi->pushOffset >= 256 || !st || (st & (st - 1))) {
      snprintf(why, whylen, "push offset %u, stride %u", pi->pushOffset, st);
      return false;
   }
   return true;
}

/* The self-test placeholder's pipeline layout, as replace() needs it for a kernel: 2 = vkd3d-proton's classic heap (a
 * MUTABLE binding of >= 1000 descriptors) and its one descriptor table in the push constants (the shim's test root
 * signature: one table of one UAV); 3 = vkd3d-proton's VK_EXT_descriptor_heap mode, that table a push-index mapping of
 * set 0 as replace_heap() needs it; 1 = no sets and no push constants (vkwrap's test: XeSS' Vulkan push); 0 = none of
 * these, e.g. vkd3d-proton on VK_EXT_descriptor_buffer (its heap layout carries DESCRIPTOR_BUFFER_BIT), whose kernels
 * the layer could not bind. */
static int
canary_layout(const VkComputePipelineCreateInfo *ci)
{
   if (heap_pipeline(ci)) {
      const VkShaderDescriptorSetAndBindingMappingInfoEXT *mi = heap_mapping_info(ci);
      char why[100];
      return mi && heap_push_index_ok(heap_find(mi, 0, 0, HEAP_BUF_BITS), why, sizeof(why)) ? 3 : 0;
   }
   const struct xpipelayout *pl = xmap_get(&pipe_layouts, HKEY(ci->layout));
   if (!pl)
      return 0;
   if (pl->nsets == 0)
      return pl->push_size == 0 ? 1 : 0;
   for (uint32_t s = 0; s < pl->nsets; s++) {
      const struct xsetlayout *l = xmap_get(&set_layouts, HKEY(pl->sets[s]));
      if (l && l->heap_binding != ~0u && !(l->flags & VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT))
         return pl->push_size >= 4 ? 2 : 0;
   }
   return 0;
}

/* heap mode, below */
static bool heap_serve_on(void);
static bool heap_self_test(struct xdevice *d);

static void
answer_canary(struct xdevice *d, const VkComputePipelineCreateInfo *ci, const struct xmx_placeholder *ph)
{
   self_test(d);
   if (!d->ok || !d->dir[0] || (ph->kind == XMX_PH_CANARY && !ph->canary_ok))
      return;
   int lay = canary_layout(ci);
   const char *heap_why = NULL;   /* a placeholder in heap mode that is not answered: why */
   if (lay == 3) {
      /* VK_EXT_descriptor_heap mode: the kernels are served by replace_heap once the heap self-test has passed */
      if (!heap_serve_on()) {
         heap_why = "heap mode is off (XMX_LAYER_HEAP_SERVE=0)";
      } else if (!heap_self_test(d)) {
         heap_why = "the heap self-test failed";
      } else {
         /* Kernels this mode could not serve in an earlier run: their marker was set aside while the game ran on the
          * classic heap (x_CreateDevice). It still holds here, but the shim, which looked for it before it made this
          * placeholder, did not find it. No answer then, so that XeSS does not create kernels that would run as no-op
          * placeholders; the marker is back where the shim looks. IGDEXT_IGNORE_FAILED, the shim's switch to go on in
          * spite of the marker, counts here too. */
         const unsigned n = xmx_failed_heap_back(d->dir);
         const char *ign = getenv("IGDEXT_IGNORE_FAILED");
         if (n && !(ign && *ign)) {
            xlog("self-test placeholder in vkd3d-proton's VK_EXT_descriptor_heap mode NOT answered: %u kernel(s) could "
                 "not be served in this mode in an earlier run (" XMX_FAILED_FILE ", set aside while the game ran on "
                 "the classic heap, is back). XeSS uses its DP4a path", n);
            return;
         }
         if (n)
            xlog(XMX_FAILED_FILE " is back (%u kernel(s) that could not be served in vkd3d-proton's "
                 "VK_EXT_descriptor_heap mode in an earlier run); IGDEXT_IGNORE_FAILED is set", n);
      }
      lay = heap_why ? 0 : 2;
      if (lay)
         xlog("self-test placeholder in vkd3d-proton's VK_EXT_descriptor_heap mode: heap self-test passed");
   } else if (!lay && heap_pipeline(ci)) {
      heap_why = "its descriptor mapping has no push-index table for a buffer in set 0";
   }
   if (!lay && heap_why && d->heaplog && xhl_mode() >= 2) {
      /* a capture run only: the kernels are not replaced in heap mode, they run as the shim's no-op placeholders */
      lay = 2;
      xlog("self-test placeholder in VK_EXT_descriptor_heap mode answered for a capture (XMX_LAYER_HEAP_LOG=2, %s): "
           "XeSS takes its XMX path, its kernels stay the shim's placeholders (wrong image)", heap_why);
   }
   if (!lay && heap_why) {
      xlog("self-test placeholder in vkd3d-proton's VK_EXT_descriptor_heap mode NOT answered: %s. XeSS uses its DP4a "
           "path", heap_why);
      return;
   }
   if (!lay) {
      const struct xpipelayout *pl = xmap_get(&pipe_layouts, HKEY(ci->layout));
      xlog("self-test placeholder NOT answered: its pipeline layout (%d sets, %u bytes of push constants) has no "
           "vkd3d-style descriptor heap - VKD3D_DISABLE_EXTENSIONS=VK_EXT_descriptor_buffer set? XeSS uses its DP4a "
           "path", pl ? (int)pl->nsets : -1, pl ? pl->push_size : 0);
      return;
   }
   char mark[600];
   FILE *f;
   xmx_mkdirs(d->dir);   /* a new prefix has no C:\igdext_kernels yet: the shim makes it only after the self-test */
   if (lay == 2) {   /* the shim (D3D12) reads this one; vkwrap's Vulkan test only gets the layer's own mark */
      snprintf(mark, sizeof(mark), "%s/anv_canary", d->dir);
      f = fopen(mark, "w");
      if (f) {
         fprintf(f, "xess-xmx layer recognised the self-test placeholder (unpatched driver)\n");
         fclose(f);
         xlog("self-test placeholder answered (%s)", mark);
      }
   }
   /* the layer's own mark: vkwrap (Vulkan games) needs the layer, whose descriptor push the patched driver lacks */
   snprintf(mark, sizeof(mark), "%s/layer_canary", d->dir);
   f = fopen(mark, "w");
   if (f) {
      fprintf(f, "xess-xmx layer: XeSS' Vulkan descriptor push served\n");
      fclose(f);
   }
}

/* a kernel the layer cannot serve: as with a failed compile, compile_failed.txt makes the shim use XeSS' generic
 * paths from its next launch on (once per kernel, mode and process). The line ends in " layer": recompiling would not
 * help, so the patched driver's retry (anv_cm_retry_failed) keeps it instead of compiling it again and lifting the
 * marker.
 * heap: refused in vkd3d-proton's VK_EXT_descriptor_heap mode (replace_heap). That says nothing about the classic
 * heap or about the patched driver, so the line ends in " heap" instead, as a failed bindless compile's does
 * (compile.h): a marker of such lines alone is set aside while the game runs on the classic heap (x_CreateDevice)
 * and put back in heap mode (answer_canary); the patched driver's retry, which knows " layer" only, compiles the
 * kernel its own way and takes the line out. */
static mtx_t failed_mtx;
static once_flag failed_once = ONCE_FLAG_INIT;
static void failed_init(void) { mtx_init(&failed_mtx, mtx_plain); }

static void
mark_failed(struct xdevice *d, const struct xmx_placeholder *ph, bool heap)
{
   static char seen[128][18];
   static unsigned nseen;
   char key[18];
   snprintf(key, sizeof(key), "%s%s", ph->hash, heap ? "h" : "");
   call_once(&failed_once, failed_init);
   mtx_lock(&failed_mtx);
   bool known = false;
   for (unsigned i = 0; i < nseen && !known; i++)
      known = !strcmp(seen[i], key);
   if (!known && nseen < 128)
      snprintf(seen[nseen++], sizeof(seen[0]), "%s", key);
   mtx_unlock(&failed_mtx);
   if (known || !d->dir[0])
      return;
   xmx_failed_mark(d->dir, ph->kind == XMX_PH_LEGACY_KERNEL ? ph->dyn_id : -1, ph->hash, heap ? "heap" : "layer");
}

/* the replacement pipeline of a kernel placeholder; VK_NULL_HANDLE if it cannot be made (then the placeholder is
 * created as it is, and the kernel is marked failed for the shim's next launch). Not marked: a device the self-test
 * did not pass (the shim gets no self-test answer and does not use XMX at all) and the patched driver's own kernels. */
static VkPipeline
replace(struct xdevice *d, const VkComputePipelineCreateInfo *ci, const struct xmx_placeholder *ph)
{
   self_test(d);
   if (!d->ok)
      return VK_NULL_HANDLE;
   struct xpipelayout *pl = xmap_get(&pipe_layouts, HKEY(ci->layout));
   if (!pl) {
      xlog("kernel %s: unknown pipeline layout", ph->hash);
      mark_failed(d, ph, false);
      return VK_NULL_HANDLE;
   }
   if (d->L == &d->Lp && pl->nsets != 0)
      return VK_NULL_HANDLE;   /* patched driver: a D3D12 game's kernel, which the driver injects itself */
   char name[32];
   if (ph->kind == XMX_PH_LEGACY_KERNEL)
      snprintf(name, sizeof(name), "dyn_%d", ph->dyn_id);
   else
      snprintf(name, sizeof(name), "%s", ph->hash);
   uint8_t *img = NULL;
   size_t in;
   if (!xmx_kernel_get(&d->info, d->dir, ph->dyn_id, name, ph->hash, &img, &in)) {
      xlog("kernel %s: compile failed", ph->hash);
      return VK_NULL_HANDLE;
   }
   struct xmx_cml k;
   xmx_cml_parse(img, in, &k);
   struct xkernel *kr = calloc(1, sizeof(*kr));
   kr->dev = d;
   snprintf(kr->hash, sizeof(kr->hash), "%s", ph->hash);
   kr->prof = d->prof ? xprof_kernel(ph->hash) : -1;
   const uint32_t nsurf = xmx_rd32(k.hdr + XMX_H_NSURF);
   kr->sampler = (xmx_rd32(k.hdr + XMX_H_BARRIERS) & 0x80000000u) != 0;
   /* vkd3d-proton's heap and static sampler in the layout */
   const struct xsetlayout *heap = NULL;
   kr->heap_set = ~0u;
   unsigned nstatic = 0;
   kr->sampler_heap_set = ~0u;
   for (uint32_t s = 0; s < pl->nsets; s++) {
      const struct xsetlayout *l = xmap_get(&set_layouts, HKEY(pl->sets[s]));
      if (!l)
         continue;
      if (!heap && l->heap_binding != ~0u) {
         heap = l;
         kr->heap_set = s;
         kr->heap_binding = l->heap_binding;
         kr->heap_count = l->heap_count;
      }
      if (l->nstatic) {
         if (!nstatic)
            kr->static_sampler = l->static_sampler;
         nstatic += l->nstatic;
      }
      if (l->sampler_heap_binding != ~0u && kr->sampler_heap_set == ~0u) {
         kr->sampler_heap_set = s;
         kr->sampler_heap_binding = l->sampler_heap_binding;
      }
   }
   /* XeSS' Vulkan path (a Vulkan game, through vkwrap): a layout with no sets, the descriptors come from its push */
   const bool vkpush = pl->nsets == 0;
   kr->vkpush = vkpush;
   uint32_t base = ~0u;
   if (nsurf && pl->push_size >= 4 * nsurf)
      base = pl->push_size - 4 * nsurf;
   if (vkpush) {
      kr->sampler_mode = 3;
      if (nsurf > NSURF_BINDINGS) {
         xlog("kernel %s: %u surfaces, more than the layer's %u bindings", ph->hash, nsurf, NSURF_BINDINGS);
         mark_failed(d, ph, false);
         free(kr);
         free(img);
         return VK_NULL_HANDLE;
      }
   } else if (kr->sampler) {
      if (nstatic) {
         kr->sampler_mode = 0;
      } else if (kr->sampler_heap_set != ~0u && pl->push_size >= 4 * (nsurf + 1)) {
         /* a sampler descriptor table after the surfaces (patch 0005) */
         kr->sampler_mode = 1;
         base = pl->push_size - 4 * (nsurf + 1);
         kr->sampler_pc_off = pl->push_size - 4;
      } else {
         kr->sampler_mode = 2;
      }
   }
   if (!vkpush && nsurf && (!heap || base == ~0u || nsurf > 24)) {
      xlog("kernel %s: no vkd3d-style descriptor heap in the layout (%u sets) - VKD3D_DISABLE_EXTENSIONS="
           "VK_EXT_descriptor_buffer,VK_EXT_descriptor_heap set?", ph->hash, pl->nsets);
      mark_failed(d, ph, false);
      free(kr);
      free(img);
      return VK_NULL_HANDLE;
   }
   kr->nsurf = nsurf;
   bool pc_ok = kr->sampler_mode != 1 || kr->sampler_pc_off <= XMX_PC_BYTES - 4;
   for (uint32_t i = 0; i < nsurf && !vkpush; i++) {
      kr->table_off[i] = base + 4 * xmx_rd32(k.hdr + XMX_H_TABLE_IDX + 4 * i);
      kr->elem[i] = xmx_rd32(k.hdr + XMX_H_ELEM + 4 * i);
      pc_ok &= kr->table_off[i] <= XMX_PC_BYTES - 4;
   }
   if (!pc_ok) {
      /* prepare_dispatch reads the tables from the first XMX_PC_BYTES of push constants it keeps */
      xlog("kernel %s: descriptor tables beyond %u bytes of push constants (%u)", ph->hash, XMX_PC_BYTES,
           pl->push_size);
      mark_failed(d, ph, false);
      free(kr);
      free(img);
      return VK_NULL_HANDLE;
   }
   static const VkDescriptorType deftypes[] = { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,
                                                VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER };
   mtx_lock(&d->mtx);
   /* the layer's mutable list: the four types the template uses, plus every type of vkd3d's heap list (a copy needs
    * the source's active type in the destination's list) */
   VkDescriptorType types[12];
   uint32_t ntypes = 4;
   memcpy(types, deftypes, sizeof(deftypes));
   if (vkpush) {   /* XeSS' push also has buffers */
      types[ntypes++] = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
      types[ntypes++] = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
   }
   for (uint32_t i = 0; heap && i < heap->nmut; i++) {
      bool have = false;
      for (uint32_t j = 0; j < ntypes && !have; j++)
         have = types[j] == heap->mut_types[i];
      if (!have && ntypes < 8)
         types[ntypes++] = heap->mut_types[i];
   }
   struct xlayer_set *ls = layer_set(d, types, ntypes, heap ? heap->flags : 0);
   VkPipelineLayout el = ls ? ext_layout(d, pl, ls) : VK_NULL_HANDLE;
   struct xtemplate *t = el ? template_get(d, el, ls, pl->nsets) : NULL;
   mtx_unlock(&d->mtx);
   VkPipeline p = VK_NULL_HANDLE;
   char err[256] = "";
   size_t cn = 0;
   uint8_t *code = t ? xmx_full_code(&k, d->gen->isa, &cn) : NULL;
   if (code) {
      struct anvbin_kernel kc = { &k, code, (uint32_t)cn, pl->nsets, SAMPLER_BINDING, kr->sampler, 64 };
      struct anvbin b;
      if (anvbin_kernel(&t->bin, &kc, &b, err, sizeof(err))) {
         size_t bn;
         uint8_t *bd = anvbin_write(&b, &bn);
         VkResult r = VK_ERROR_UNKNOWN;
         if (bd)
            p = create_from_binary(d, bd, bn, el, &r);
         if (!p)
            snprintf(err, sizeof(err), "pipeline from binary: %d", r);
         free(bd);
      }
   }
   if (!p) {
      xlog("kernel %s: not replaced (%s); heap flags %#x, %u mutable types:", ph->hash,
           err[0] ? err : !t ? "no template" : "no prologue", heap ? heap->flags : 0, heap ? heap->nmut : 0);
      static int detailed;
      if (detailed++ < 2) {
         for (uint32_t i = 0; heap && i < heap->nmut; i++)
            xlog("   heap type %d", heap->mut_types[i]);
         for (uint32_t s = 0; s < pl->nsets; s++) {
            const struct xsetlayout *l = xmap_get(&set_layouts, HKEY(pl->sets[s]));
            xlog("   layout set %u: %s, flags %#x, heap binding %d (%u), sampler heap %d, static samplers %u", s,
                 l ? "known" : "unknown", l ? l->flags : 0, l ? (int)l->heap_binding : -2, l ? l->heap_count : 0,
                 l ? (int)l->sampler_heap_binding : -2, l ? l->nstatic : 0);
         }
         xlog("   push constants %u bytes in %u ranges; layer types %u", pl->push_size, pl->npc, ls ? ls->nmut : 0);
      }
      mark_failed(d, ph, false);
      free(code);
      free(kr);
      free(img);
      return VK_NULL_HANDLE;
   }
   kr->layout = el;
   kr->set_index = pl->nsets;
   kr->ls = ls;
   kr->lset = ls->layout;
   xmap_put(&pipelines, HKEY(p), kr);
   atomic_fetch_add(&replaced_count, 1);
   atomic_fetch_add(&pipe_epoch, 1);
   if (vkpush)
      xlog("kernel %s: replaced (%u surfaces from XeSS' Vulkan push, sampler %s, layer set 0)", ph->hash, nsurf,
           kr->sampler ? "pushed" : "none");
   else
      xlog("kernel %s: replaced (%u surfaces, heap set %u binding %u, sampler %s, layer set %u)", ph->hash, nsurf,
           kr->heap_set, kr->heap_binding,
           !kr->sampler ? "none" : kr->sampler_mode == 0 ? "static" : kr->sampler_mode == 1 ? "heap" : "default",
           pl->nsets);
   free(code);
   free(img);
   return p;
}

/* ---- vkd3d-proton's VK_EXT_descriptor_heap mode (docs/dev/descriptor-heap-design.md) ----
 * vkd3d-proton gives a placeholder pipeline no layout, only a descriptor mapping (heap_mapping_info above). The kernel
 * is compiled with bindless surfaces (CMLB), and its prologue computes each surface's handle from the push data, the
 * resource heap's offset ANV puts into the inline data and the mapping's constants (prologue.h), so that a dispatch
 * needs nothing from the layer. The kernel's binary is built from a heap-mode template (template_heap.comp), which the
 * heap self-test checks before the shim's self-test is answered in this mode. A kernel the layer cannot bind is listed
 * in compile_failed.txt as in the classic path, on a line that ends in " heap" (mark_failed). XMX_LAYER_HEAP_SERVE=0
 * (debugging) leaves every placeholder of this mode as it is, unanswered and unmarked: XeSS then uses its DP4a path. */
static bool
heap_serve_on(void)
{
   const char *e = getenv("XMX_LAYER_HEAP_SERVE");
   return !e || strcmp(e, "0") != 0;
}

/* XMX_LAYER_HEAP_DUMP=1 (a layer built with the developer tools, tools.h): the heap template's exported binary and the
 * first heap kernel's binary (its prologue and everything after the code: prog_data, bind map) as hex in the log, 64
 * bytes a line */
static bool
heap_dump_on(void)
{
   const char *e = XMX_LAYER_TOOLS ? getenv("XMX_LAYER_HEAP_DUMP") : NULL;
   return e && *e && strcmp(e, "0");
}

static void
heap_dump(const char *what, const uint8_t *d, size_t n)
{
   for (size_t o = 0; o < n; o += 64) {
      char line[64 * 2 + 1];
      size_t m = 0;
      for (size_t i = o; i < n && i < o + 64; i++)
         m += (size_t)snprintf(line + m, sizeof(line) - m, "%02x", d[i]);
      line[m] = 0;
      xlog("heap dump %s +%zu: %s", what, o, line);
   }
}

static bool heap_sampler_buffer(struct xdevice *d, char *why, size_t whylen);

/* The heap self-test, once per device (after the classic one): the heap template's exported binary round-trips, its
 * bind map is the one the heap prologue needs (anvbin_heap_template: the heap binding mode, the push data address and
 * the heap's surface offset inline, the whole client push data in the push buffer), a pipeline can be created from
 * a kernel binary written the way replace_heap writes them, and the buffer of the static samplers' states lies where
 * the sampler pointer needs it. false if heap mode cannot be served on this device. */
static bool
heap_self_test(struct xdevice *d)
{
   mtx_lock(&d->mtx);
   if (d->heap_tested) {
      const bool ok = d->heap_ok;
      mtx_unlock(&d->mtx);
      return ok;
   }
   d->heap_tested = true;
   char why[400] = "", info[300] = "";
   VkPipeline p = VK_NULL_HANDLE;
   if (!d->ok || !d->L || !d->L->dyn_state_base || d->L == &d->Lp) {
      snprintf(why, sizeof(why), "not on this driver (%s)", !d->ok ? "self-test not passed" :
               d->L == &d->Lp ? "the project's patched driver" : "no heap entry in layouts.h");
      goto out;
   }
   /* the template's image: the resource heap at offset 0 */
   VkDescriptorSetAndBindingMappingEXT m = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_AND_BINDING_MAPPING_EXT, 0, 0, 0, 1,
                                             VK_SPIRV_RESOURCE_TYPE_ALL_EXT,
                                             VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_CONSTANT_OFFSET_EXT };
   m.sourceData.constantOffset.heapArrayStride = 64;
   VkShaderDescriptorSetAndBindingMappingInfoEXT mi = { VK_STRUCTURE_TYPE_SHADER_DESCRIPTOR_SET_AND_BINDING_MAPPING_INFO_EXT,
                                                        0, 1, &m };
   VkShaderModuleCreateInfo smci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, &mi, 0,
                                     sizeof(xmx_template_heap_spv), xmx_template_heap_spv };
   VkPipelineCreateFlags2CreateInfo f2 = { VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO, 0,
                                           VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT |
                                           VK_PIPELINE_CREATE_2_CAPTURE_DATA_BIT_KHR };
   VkComputePipelineCreateInfo ci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, &f2, 0,
                                      { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, &smci, 0,
                                        VK_SHADER_STAGE_COMPUTE_BIT, VK_NULL_HANDLE, "main", 0 },
                                      VK_NULL_HANDLE, VK_NULL_HANDLE, -1 };
   VkResult r = d->CreateComputePipelines(d->handle, VK_NULL_HANDLE, 1, &ci, NULL, &p);
   if (r) {
      snprintf(why, sizeof(why), "heap template pipeline: %d", r);
      p = VK_NULL_HANDLE;
      goto out;
   }
   VkPipelineBinaryCreateInfoKHR bci = { VK_STRUCTURE_TYPE_PIPELINE_BINARY_CREATE_INFO_KHR, 0, 0, p, 0 };
   VkPipelineBinaryKHR bin[2];
   VkPipelineBinaryHandlesInfoKHR hi = { VK_STRUCTURE_TYPE_PIPELINE_BINARY_HANDLES_INFO_KHR, 0, 0, 0 };
   r = d->CreatePipelineBinariesKHR(d->handle, &bci, NULL, &hi);
   if (r || hi.pipelineBinaryCount != 1) {
      snprintf(why, sizeof(why), "heap template binaries: %d (%u)", r, hi.pipelineBinaryCount);
      goto out;
   }
   hi.pPipelineBinaries = bin;
   r = d->CreatePipelineBinariesKHR(d->handle, &bci, NULL, &hi);
   if (r) {
      snprintf(why, sizeof(why), "heap template binary: %d", r);
      goto out;
   }
   VkPipelineBinaryDataInfoKHR di = { VK_STRUCTURE_TYPE_PIPELINE_BINARY_DATA_INFO_KHR, 0, bin[0] };
   VkPipelineBinaryKeyKHR key = { VK_STRUCTURE_TYPE_PIPELINE_BINARY_KEY_KHR };
   size_t dn = 0;
   r = d->GetPipelineBinaryDataKHR(d->handle, &di, &key, &dn, NULL);
   uint8_t *data = r ? NULL : malloc(dn);
   if (data)
      r = d->GetPipelineBinaryDataKHR(d->handle, &di, &key, &dn, data);
   d->DestroyPipelineBinaryKHR(d->handle, bin[0], NULL);
   if (r || !data) {
      free(data);
      snprintf(why, sizeof(why), "heap template binary data: %d", r);
      goto out;
   }
   if (heap_dump_on())
      heap_dump("template", data, dn);
   char err[200] = "";
   if (!anvbin_parse(d->L, data, dn, 0, 0, 0, &d->heap_bin, err, sizeof(err))) {
      snprintf(why, sizeof(why), "heap template does not parse: %s", err);
      free(data);
      goto out;
   }
   size_t wn;
   uint8_t *w = anvbin_write(&d->heap_bin, &wn);
   const bool same = w && wn == dn && !memcmp(w, data, dn);
   free(w);
   if (!same) {
      snprintf(why, sizeof(why), "heap template: re-serialization differs");
      free(data);
      goto out;
   }
   d->heap_data = data;
   d->heap_n = dn;
   if (!anvbin_heap_template(&d->heap_bin, &d->heap_so, info, sizeof(info))) {
      snprintf(why, sizeof(why), "heap template's bind map is not the expected one");
      goto out;
   }
   {
      /* a kernel's binary as replace_heap writes it, with the template's code standing in for a kernel's (the
       * pipeline is never dispatched): one work item of 128 GRF, no group_count, no sampler */
      uint8_t hdr[XMX_CMLB_HEADER] = { 0 };
      const uint32_t grf = 128, one = 1;
      memcpy(hdr + XMX_H_GRF, &grf, 4);
      for (unsigned i = 0; i < 3; i++)
         memcpy(hdr + XMX_H_LWS + 4 * i, &one, 4);
      const struct xmx_cml k = { hdr, XMX_NO_GC, XMX_CML_NO_LOAD_PAYLOAD, d->heap_bin.code, d->heap_bin.code_len };
      const struct anvbin_kernel kc = { &k, d->heap_bin.code, d->heap_bin.code_len, 0, 0, false, 0 };
      struct anvbin b;
      VkResult pr = VK_ERROR_UNKNOWN;
      if (!anvbin_kernel_heap(&d->heap_bin, &kc, d->heap_so, &b, err, sizeof(err))) {
         snprintf(why, sizeof(why), "heap kernel binary: %s", err);
         goto out;
      }
      size_t bn;
      uint8_t *bd = anvbin_write(&b, &bn);
      VkPipeline tp = bd ? create_from_binary(d, bd, bn, VK_NULL_HANDLE, &pr) : VK_NULL_HANDLE;
      free(bd);
      if (!tp) {
         snprintf(why, sizeof(why), "pipeline from a heap kernel binary: %d", pr);
         goto out;
      }
      d->DestroyPipeline(d->handle, tp, NULL);
   }
   /* the buffer of the static samplers' states (heap_sampler): where the driver puts it decides whether a kernel that
    * samples can be served, and XeSS' super resolution has one. Checked here, so that on a driver whose address layout
    * is not the one of layouts.h the shim's self-test stays unanswered in this mode (DP4a from the start), instead of
    * those kernels being refused, and running as no-op placeholders, after it was answered */
   if (!heap_sampler_buffer(d, why, sizeof(why)))
      goto out;
   d->heap_ok = true;
out:
   if (p)
      d->DestroyPipeline(d->handle, p, NULL);
   d->info_bl = d->info;
   d->info_bl.bindless = true;
   xlog("heap self-test %s%s (heap template %zu bytes: %s; surfaces offset inline id %u)",
        d->heap_ok ? "passed" : "FAILED: ", why, d->heap_n, info[0] ? info : "-", d->heap_so);
   const bool ok = d->heap_ok;
   mtx_unlock(&d->mtx);
   return ok;
}

/* The buffer of the layer's SAMPLER_STATEs for static samplers (heap mode), made on first use: a descriptor heap
 * buffer, which ANV places in the dynamic visible pool. false and why if it cannot be made or does not lie where a
 * sampler pointer (relative to DynamicStateBaseAddress) can reach it (d->mtx held) */
static bool
heap_sampler_buffer(struct xdevice *d, char *why, size_t whylen)
{
   const VkDeviceSize size = 64 * 16;
   if (!d->WriteSamplerDescriptorsEXT || !d->GetBufferDeviceAddress || !d->inst->GetPhysicalDeviceMemoryProperties ||
       !d->L->dyn_state_base) {
      snprintf(why, whylen, "no vkWriteSamplerDescriptorsEXT or no address layout");
      return false;
   }
   if (!d->smp_buf) {
      VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, size,
                                 VK_BUFFER_USAGE_DESCRIPTOR_HEAP_BIT_EXT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                 VK_SHARING_MODE_EXCLUSIVE, 0, 0 };
      VkBuffer b;
      if (d->CreateBuffer(d->handle, &bci, NULL, &b)) {
         snprintf(why, whylen, "sampler buffer");
         return false;
      }
      VkMemoryRequirements mr;
      d->GetBufferMemoryRequirements(d->handle, b, &mr);
      VkPhysicalDeviceMemoryProperties mp;
      d->inst->GetPhysicalDeviceMemoryProperties(d->phys, &mp);
      const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
      uint32_t type = ~0u;
      for (uint32_t i = 0; i < mp.memoryTypeCount && type == ~0u; i++)
         if ((mr.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want)
            type = i;
      VkMemoryAllocateFlagsInfo fi = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, 0,
                                       VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT, 0 };
      VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &fi, mr.size, type };
      VkDeviceMemory mem = VK_NULL_HANDLE;
      void *map = NULL;
      if (type == ~0u || d->AllocateMemory(d->handle, &ai, NULL, &mem) || d->BindBufferMemory(d->handle, b, mem, 0) ||
          d->MapMemory(d->handle, mem, 0, VK_WHOLE_SIZE, 0, &map)) {
         d->DestroyBuffer(d->handle, b, NULL);
         if (mem)
            d->FreeMemory(d->handle, mem, NULL);
         snprintf(why, whylen, "sampler buffer memory");
         return false;
      }
      VkBufferDeviceAddressInfo dai = { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, 0, b };
      const VkDeviceAddress va = d->GetBufferDeviceAddress(d->handle, &dai);
      xlog("heap mode: the layer's sampler states at %#" PRIx64 " (dynamic state base %#" PRIx64 ")", (uint64_t)va,
           (uint64_t)d->L->dyn_state_base);
      d->smp_buf = b;
      d->smp_mem = mem;
      d->smp_map = map;
      d->smp_va = va;
   }
   /* the address layout the pointer relies on: the buffer in the dynamic visible pool (2 GiB), DSBA below it */
   if (d->smp_va < d->L->dyn_visible_base || d->smp_va + size > d->L->dyn_visible_base + (2ull << 30) ||
       d->smp_va - d->L->dyn_state_base > 0xffffffffull) {
      snprintf(why, whylen, "sampler buffer at %#" PRIx64 ", outside the expected pool", (uint64_t)d->smp_va);
      return false;
   }
   return true;
}

/* the SAMPLER_STATE pointer (from DynamicStateBaseAddress) of a static sampler, in that buffer; 0 and why if there is
 * none (d->mtx held) */
static uint32_t
heap_sampler(struct xdevice *d, const VkSamplerCreateInfo *sci, char *why, size_t whylen)
{
   if (!heap_sampler_buffer(d, why, whylen))
      return 0;
   unsigned i = 0;
   for (; i < d->nsmp; i++) {
      const VkSamplerCreateInfo *o = &d->smp_ci[i];
      if (o->magFilter == sci->magFilter && o->minFilter == sci->minFilter && o->mipmapMode == sci->mipmapMode &&
          o->addressModeU == sci->addressModeU && o->addressModeV == sci->addressModeV &&
          o->addressModeW == sci->addressModeW && o->mipLodBias == sci->mipLodBias &&
          o->anisotropyEnable == sci->anisotropyEnable && o->maxAnisotropy == sci->maxAnisotropy &&
          o->compareEnable == sci->compareEnable && o->compareOp == sci->compareOp && o->minLod == sci->minLod &&
          o->maxLod == sci->maxLod && o->borderColor == sci->borderColor &&
          o->unnormalizedCoordinates == sci->unnormalizedCoordinates && o->flags == sci->flags)
         break;
   }
   if (i == d->nsmp) {
      if (i == 16 || sci->pNext) {
         snprintf(why, whylen, i == 16 ? "too many static samplers" : "static sampler with a pNext chain");
         return 0;
      }
      d->smp_ci[i] = *sci;
      d->smp_ci[i].pNext = NULL;
      VkHostAddressRangeEXT dst = { d->smp_map + 64 * i, 64 };
      if (d->WriteSamplerDescriptorsEXT(d->handle, 1, &d->smp_ci[i], &dst)) {
         snprintf(why, whylen, "vkWriteSamplerDescriptorsEXT failed");
         return 0;
      }
      d->nsmp++;
   }
   return (uint32_t)(d->smp_va + 64 * i - d->L->dyn_state_base);
}

/* The replacement pipeline of a kernel placeholder in heap mode; VK_NULL_HANDLE leaves the placeholder as it is. As in
 * replace(): a kernel the layer cannot bind is marked failed for the shim's next launch, a failed compile is marked by
 * xmx_kernel_get, and nothing is marked on a device whose self-test (here: also the heap self-test) did not pass, as
 * the shim then got no answer in this mode. */
static VkPipeline
replace_heap(struct xdevice *d, const VkComputePipelineCreateInfo *ci, const struct xmx_placeholder *ph)
{
   self_test(d);
   if (!d->ok || !heap_self_test(d))
      return VK_NULL_HANDLE;
   const VkShaderDescriptorSetAndBindingMappingInfoEXT *mi = heap_mapping_info(ci);
   if (!mi) {
      xlog("kernel %s (heap mode): no descriptor mapping in the stage", ph->hash);
      mark_failed(d, ph, true);
      return VK_NULL_HANDLE;
   }
   char name[32];
   if (ph->kind == XMX_PH_LEGACY_KERNEL)
      snprintf(name, sizeof(name), "dyn_%d", ph->dyn_id);
   else
      snprintf(name, sizeof(name), "%s", ph->hash);
   uint8_t *img = NULL;
   size_t in;
   if (!xmx_kernel_get(&d->info_bl, d->dir, ph->dyn_id, name, ph->hash, &img, &in)) {
      xlog("kernel %s (heap mode): compile failed", ph->hash);
      return VK_NULL_HANDLE;
   }
   struct xmx_cml k;
   if (!xmx_cmlb_parse(img, in, &k)) {   /* xmx_kernel_get checked it already */
      xlog("kernel %s (heap mode): bad CMLB image", ph->hash);
      mark_failed(d, ph, true);
      free(img);
      return VK_NULL_HANDLE;
   }
   const uint32_t nsurf = xmx_rd32(k.hdr + XMX_B_NSURF), smp_slot = xmx_rd32(k.hdr + XMX_B_SAMPLER);
   struct xmx_heap_surf surf[24];
   char why[300] = "", desc[700] = "";
   /* surface k = descriptor table k = "set k"; its descriptor: element 0 of the table (binding 0) */
   for (uint32_t s = 0; s < nsurf && !why[0]; s++) {
      const bool image = xmx_rd32(k.hdr + XMX_B_KIND + 4 * s) == XMX_SURF_IMAGE;
      const VkDescriptorSetAndBindingMappingEXT *m = heap_find(mi, s, 0, image ? HEAP_IMG_BITS : HEAP_BUF_BITS);
      char mw[100];
      if (!heap_push_index_ok(m, mw, sizeof(mw))) {
         snprintf(why, sizeof(why), "surface %u (%s): %s", s, image ? "image" : "buffer", mw);
         break;
      }
      const VkDescriptorMappingSourcePushIndexEXT *pi = &m->sourceData.pushIndex;
      const uint32_t st = pi->heapIndexStride;
      unsigned sh = 0;
      while ((1u << sh) < st)
         sh++;
      surf[s] = (struct xmx_heap_surf){ pi->pushOffset / 4, sh,
                                        pi->heapOffset + (0 - m->firstBinding) * pi->heapArrayStride };
      snprintf(desc + strlen(desc), sizeof(desc) - strlen(desc), "%s%c%u:+%u", s ? " " : "", image ? 'i' : 'b',
               pi->pushOffset, surf[s].constant);
   }
   uint32_t smp_handle = 0;
   if (!why[0] && smp_slot != XMX_NO_GC) {
      /* XeSS' samplers are static ones of the root signature: an embedded sampler of the mapping */
      const VkSamplerCreateInfo *emb = NULL;
      for (uint32_t i = 0; i < mi->mappingCount && !emb; i++) {
         const VkDescriptorSetAndBindingMappingEXT *m = &mi->pMappings[i];
         if ((m->resourceMask & VK_SPIRV_RESOURCE_TYPE_SAMPLER_BIT_EXT) &&
             m->source == VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_CONSTANT_OFFSET_EXT &&
             m->sourceData.constantOffset.pEmbeddedSampler)
            emb = m->sourceData.constantOffset.pEmbeddedSampler;
      }
      if (!emb) {
         snprintf(why, sizeof(why), "a sampler that is not a static (embedded) one");
      } else {
         mtx_lock(&d->mtx);
         smp_handle = heap_sampler(d, emb, why, sizeof(why));
         mtx_unlock(&d->mtx);
      }
   }
   VkPipeline p = VK_NULL_HANDLE;
   size_t cn = 0;
   uint8_t *code = why[0] ? NULL : xmx_heap_full_code(&k, surf, smp_handle, d->gen->isa, &cn);
   if (!why[0] && !code)
      snprintf(why, sizeof(why), "no prologue (work-group size or cross-thread data)");
   if (code) {
      struct anvbin_kernel kc = { &k, code, (uint32_t)cn, 0, 0, smp_slot != XMX_NO_GC, 0 };
      struct anvbin b;
      char err[200] = "";
      if (anvbin_kernel_heap(&d->heap_bin, &kc, d->heap_so, &b, err, sizeof(err))) {
         size_t bn;
         uint8_t *bd = anvbin_write(&b, &bn);
         VkResult r = VK_ERROR_UNKNOWN;
         static atomic_bool dumped;
         /* the serialized form: stage, code size, code (prologue first), then prog_data and the bind map; 27.0:
          * stage, intel_shader_info, code size, code, then the relocation count and the bind map (layouts.h) */
         const size_t at = d->L->info_first ? ((4 + d->L->pd_size + 3) & ~(size_t)3) + 4 : 8;
         if (bd && heap_dump_on() && bn > at + cn && !atomic_exchange(&dumped, true)) {
            char what[64];
            snprintf(what, sizeof(what), "kernel %s prologue", ph->hash);
            heap_dump(what, bd + at, cn - k.code_size);
            snprintf(what, sizeof(what), "kernel %s after the code", ph->hash);
            heap_dump(what, bd + at + cn, bn - at - cn);
         }
         if (bd)
            p = create_from_binary(d, bd, bn, VK_NULL_HANDLE, &r);
         if (!p)
            snprintf(why, sizeof(why), "pipeline from binary: %d", r);
         free(bd);
      } else {
         snprintf(why, sizeof(why), "%s", err);
      }
   }
   free(code);
   free(img);
   if (!p) {
      xlog("kernel %s (heap mode): not replaced (%s)", ph->hash, why);
      mark_failed(d, ph, true);
      return VK_NULL_HANDLE;
   }
   struct xkernel *kr = calloc(1, sizeof(*kr));
   kr->dev = d;
   kr->heap = true;
   kr->nsurf = nsurf;
   kr->sampler = smp_slot != XMX_NO_GC;
   snprintf(kr->hash, sizeof(kr->hash), "%s", ph->hash);
   kr->prof = d->prof ? xprof_kernel(ph->hash) : -1;
   xmap_put(&pipelines, HKEY(p), kr);
   atomic_fetch_add(&replaced_count, 1);
   atomic_fetch_add(&pipe_epoch, 1);
   /* desc: per surface i(mage)/b(uffer), push data byte offset of its table, heap offset of its descriptor */
   if (kr->sampler)
      xlog("kernel %s: replaced in heap mode (%u surfaces %s; static sampler, state pointer %#x)", ph->hash, nsurf,
           desc, smp_handle);
   else
      xlog("kernel %s: replaced in heap mode (%u surfaces %s; no sampler)", ph->hash, nsurf, desc);
   return p;
}

/* XMX_LAYER_HEAP_LOG: a placeholder pipeline that vkd3d-proton created in VK_EXT_descriptor_heap mode, logged with
 * the resources its SPIR-V declares (heaplog.c) */
static void
heap_capture(struct xdevice *d, const VkComputePipelineCreateInfo *ci, const struct xmx_placeholder *ph, VkPipeline p,
             VkResult r)
{
   char bind[192] = "";
   const VkPipelineShaderStageCreateInfo *st = &ci->stage;
   if (st->module != VK_NULL_HANDLE) {
      const struct xmodule *m = xmap_get(&modules, HKEY(st->module));
      if (m)
         snprintf(bind, sizeof(bind), "%s", m->bind);
   } else {
      for (const VkBaseInStructure *s = st->pNext; s; s = s->pNext)
         if (s->sType == VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO) {
            const VkShaderModuleCreateInfo *m = (const void *)s;
            xhl_spv_bindings(m->pCode, m->codeSize, bind, sizeof(bind));
         }
   }
   const bool kernel = ph->kind == XMX_PH_KERNEL || ph->kind == XMX_PH_LEGACY_KERNEL;
   xhl_pipeline(d->heaplog, ci, kernel ? "kernel" : "canary", kernel ? ph->hash : "self-test", bind, p, r);
}

static VkResult create_compute(struct xdevice *d, VkDevice device, VkPipelineCache cache, uint32_t n,
                               const VkComputePipelineCreateInfo *cis, const VkAllocationCallbacks *alloc,
                               VkPipeline *out);

static VKAPI_ATTR VkResult VKAPI_CALL
x_CreateComputePipelines(VkDevice device, VkPipelineCache cache, uint32_t n, const VkComputePipelineCreateInfo *cis,
                         const VkAllocationCallbacks *alloc, VkPipeline *out)
{
   struct xdevice *d = dev_of(device);
   VkResult r = create_compute(d, device, cache, n, cis, alloc, out);
   if (d->dp && r >= 0)
      for (uint32_t i = 0; i < n; i++)
         dp_note(d, out[i], 0, 0, 0, dp_stage_hash(&cis[i].stage));
   return r;
}

static VkResult
create_compute(struct xdevice *d, VkDevice device, VkPipelineCache cache, uint32_t n,
               const VkComputePipelineCreateInfo *cis, const VkAllocationCallbacks *alloc, VkPipeline *out)
{
   bool any = false;
   struct xmx_placeholder ph_buf[16];
   struct xmx_placeholder *ph = n <= 16 ? ph_buf : malloc(n * sizeof(*ph));
   if (!ph)
      return d->CreateComputePipelines(device, cache, n, cis, alloc, out);
   for (uint32_t i = 0; i < n; i++) {
      const VkPipelineShaderStageCreateInfo *st = &cis[i].stage;
      memset(&ph[i], 0, sizeof(ph[i]));
      if (st->module != VK_NULL_HANDLE) {
         const struct xmodule *m = xmap_get(&modules, HKEY(st->module));
         if (m)
            ph[i] = m->ph;
      } else {
         for (const VkBaseInStructure *s = st->pNext; s; s = s->pNext)
            if (s->sType == VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO) {
               const VkShaderModuleCreateInfo *m = (const void *)s;
               classify_code(d, m->pCode, m->codeSize, &ph[i]);
            }
      }
      any |= ph[i].kind != XMX_PH_NONE;
   }
   if (!any) {
      if (ph != ph_buf)
         free(ph);
      return d->CreateComputePipelines(device, cache, n, cis, alloc, out);
   }
   VkResult res = VK_SUCCESS;
   for (uint32_t i = 0; i < n; i++) {
      out[i] = VK_NULL_HANDLE;
      /* vkd3d-proton's VK_EXT_descriptor_heap mode: replace_heap; with XMX_LAYER_HEAP_SERVE=0 those placeholders are
       * left as they are, not replaced and not marked failed (a debugging run must not change the next launch).
       * XMX_LAYER_HEAP_LOG logs them either way. */
      const bool heap = ph[i].kind != XMX_PH_NONE && heap_pipeline(&cis[i]);
      const bool hcap = d->heaplog && heap;
      if (ph[i].kind == XMX_PH_CANARY || ph[i].kind == XMX_PH_LEGACY_CANARY)
         answer_canary(d, &cis[i], &ph[i]);
      if (ph[i].kind == XMX_PH_KERNEL || ph[i].kind == XMX_PH_LEGACY_KERNEL) {
         if (!heap)
            out[i] = replace(d, &cis[i], &ph[i]);
         else if (heap_serve_on())
            out[i] = replace_heap(d, &cis[i], &ph[i]);
         if (out[i] && hcap)
            heap_capture(d, &cis[i], &ph[i], out[i], VK_SUCCESS);   /* served: its dispatches logged too */
      }
      if (!out[i]) {
         VkResult r = d->CreateComputePipelines(device, cache, 1, &cis[i], alloc, &out[i]);
         if (r && res == VK_SUCCESS)
            res = r;
         if (hcap)
            heap_capture(d, &cis[i], &ph[i], out[i], r);
      }
   }
   if (ph != ph_buf)
      free(ph);
   return res;
}

static VKAPI_ATTR void VKAPI_CALL
x_DestroyPipeline(VkDevice device, VkPipeline p, const VkAllocationCallbacks *alloc)
{
   struct xdevice *d = dev_of(device);
   if (p && d->dp)
      xmap_take(&dpipes, HKEY(p));   /* the entry stays in the report list, recorded command buffers may use it */
   struct xkernel *kr = p ? xmap_take(&pipelines, HKEY(p)) : NULL;
   if (kr) {
      atomic_fetch_sub(&replaced_count, 1);
      atomic_fetch_add(&pipe_epoch, 1);
      free(kr);
   }
   if (d->heaplog)
      xhl_pipeline_gone(p);
   /* XMX_LAYER_FSR=fixed: with its dynamic variant, if it has one; a library that kept create infos name stays the
    * driver's until the last of them is gone (struct xfsr_held) */
   if (p && d->fsr && fsr_pipeline_gone(d, p))
      return;
   d->DestroyPipeline(device, p, alloc);
}

/* ---- command buffers ---- */

/* ---- XMX_LAYER_DRAWPROF: time stamp pairs around the calls of primary command buffers (drawprof.h) ---- */

/* XMX_LAYER_DRAWPROF_CMDS_TRACE: the GPU time of each traced call with a pair, "dpt cb=<n>.<i> gpu_us=<t>" (ts: the
 * time stamps from slot `first` on, NULL if they could not be read: gpu_us=lost) */
static void
dpt_harvest(struct xcmd *c, const uint64_t *ts, uint32_t first)
{
   for (uint32_t k = 0; k < c->dtrn; k++) {
      const uint32_t s = c->dtr[k].slot;
      if (ts && s >= first && s + 1 < c->dnq)
         xlog("dpt cb=%u.%u gpu_us=%.2f", c->dseq, c->dtr[k].i,
              ((ts[s + 1 - first] - ts[s - first]) & c->dev->ts_mask) * c->dev->ts_period / 1000.0);
      else
         xlog("dpt cb=%u.%u gpu_us=lost", c->dseq, c->dtr[k].i);
   }
   c->dtrn = 0;
}

/* the time stamps of the last recording, available for the reason prof_harvest's are */
static void
dp_harvest(struct xcmd *c)
{
   /* XMX_LAYER_DRAWPROF_CMDS: a command buffer not ended (or ended in a suspended render pass) lacks the second time
    * stamp of its own pair (slots 0 and 1), so only the pairs from slot 2 on are read */
   const uint32_t first = c->dcb == 1 ? 2 : 0;
   if (c->dcb == 1) {
      c->dlost++;
      xdp_cmdbuf_open();
   }
   c->dcb = 0;
   if (c->dlost)
      xdp_lost(c->dlost);
   c->dlost = 0;
   c->dok = false;
   if (!c->dqp || c->dnq <= first) {
      c->dtrn = 0;
      c->dnq = 0;
      return;
   }
   struct xdevice *d = c->dev;
   const uint32_t n = c->dnq - first;
   uint64_t *ts = malloc(n * sizeof(uint64_t));
   if (ts && d->GetQueryPoolResults(d->handle, c->dqp, first, n, n * 8, ts, 8, VK_QUERY_RESULT_64_BIT) ==
                VK_SUCCESS) {
      for (uint32_t i = 0; i + 1 < n; i += 2)
         xdp_add(c->dk[(first + i) / 2], (uint64_t)(((ts[i + 1] - ts[i]) & d->ts_mask) * d->ts_period));
      if (c->dtrn)
         dpt_harvest(c, ts, first);
   } else {
      xdp_lost(n / 2);
      if (c->dtrn)
         dpt_harvest(c, NULL, first);
   }
   free(ts);
   c->dnq = 0;
}

/* at a reset or begin of the command buffer */
static void
dp_reset(struct xcmd *c)
{
   dp_harvest(c);
   c->dgfx = c->dcmp = NULL;
   c->dnots = false;
   c->drflags = 0;
}

/* before the command buffer is freed */
static void
dp_free(struct xcmd *c)
{
   dp_harvest(c);
   if (c->dqp)
      c->dev->DestroyQueryPool(c->dev->handle, c->dqp, NULL);
   c->dqp = VK_NULL_HANDLE;
   free(c->dk);
   c->dk = NULL;
   free(c->dtr);
   c->dtr = NULL;
   c->dtrn = c->dtrcap = 0;
}

/* a queue family whose command buffers are timed: one with graphics or compute (the queues vkCmdResetQueryPool may
 * be recorded for; a copy engine's command buffers are left alone) */
static inline bool
dp_family_timed(const struct xcmd *c)
{
   return c->family1 && c->family1 <= 32 && (c->dev->dp_families >> (c->family1 - 1) & 1);
}

/* at the begin of a command buffer; a primary one begun while recording, on a queue family that is timed, gets its
 * query pool reset (outside any render pass) and its calls timed until it is begun again, reset or freed */
static void
dp_begin(struct xcmd *c)
{
   struct xdevice *d = c->dev;
   /* XMX_LAYER_DRAWPROF_CMDS_TRACE: every recording of every command buffer gets a number of its own */
   if (d->dpt) {
      static atomic_uint seq;
      c->dseq = atomic_fetch_add_explicit(&seq, 1, memory_order_relaxed) + 1;
      c->dtri = 0;
   }
   if (!c->primary || !dp_family_timed(c) || !xdp_active())
      return;
   if (!c->dqp) {
      VkQueryPoolCreateInfo qi = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, 0, 0, VK_QUERY_TYPE_TIMESTAMP,
                                   d->dp_queries, 0 };
      c->dk = calloc(d->dp_queries / 2, sizeof(*c->dk));
      if (!c->dk || d->CreateQueryPool(d->handle, &qi, NULL, &c->dqp)) {
         free(c->dk);
         c->dk = NULL;
         c->dqp = VK_NULL_HANDLE;
         return;
      }
   }
   d->CmdResetQueryPool(c->handle, c->dqp, 0, d->dp_queries);
   c->dok = true;
   /* XMX_LAYER_DRAWPROF_CMDS: slots 0 and 1 time the command buffer as a whole, from here (after the reset) to
    * vkEndCommandBuffer, which writes slot 1; the calls' pairs follow from slot 2 */
   struct xdp_pipe *cbp = d->dpc ? xdp_cmdbuf_pipe(c->family1 - 1) : NULL;
   if (cbp) {
      c->dk[0] = cbp;
      d->CmdWriteTimestamp(c->handle, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, c->dqp, 0);
      c->dnq = 2;
      c->dcb = 1;
   }
}

/* a time stamp pair around a call of pipeline p (NULL: none known), dp_before and, if that returned true, dp_after
 * once the call is recorded: only in a command buffer dp_begin timed (dok), and not where no time stamp may go (dnots,
 * which only the XMX_LAYER_DRAWPROF_CMDS hooks set). Both at the bottom of the pipe, as XMX_LAYER_PROF's: the first
 * waits for the work before the call, the second for the call. */
static inline bool
dp_before(struct xcmd *c, struct xdp_pipe *p)
{
   if (!c->dok || !p || c->dnots) {
      if (xdp_active())
         xdp_untimed(!c->primary ? XDP_U_SECONDARY : !c->dok ? XDP_U_NOTBEGUN : !p ? XDP_U_NOPIPE : XDP_U_NOSTAMP);
      return false;
   }
   if (c->dnq + 2 > c->dev->dp_queries) {
      c->dlost++;
      return false;
   }
   c->dk[c->dnq / 2] = p;
   c->dev->CmdWriteTimestamp(c->handle, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, c->dqp, c->dnq++);
   return true;
}

static inline void
dp_after(struct xcmd *c)
{
   c->dev->CmdWriteTimestamp(c->handle, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, c->dqp, c->dnq++);
}

/* XMX_LAYER_PROF: the time stamps of the last recording. The command buffer is begun, reset or freed again only when
 * its last submission is complete, so they are available. */
static void
prof_harvest(struct xcmd *c)
{
   if (c->qlost)
      xprof_lost(c->qlost);
   c->qlost = 0;
   if (!c->qp || !c->nq) {
      c->nq = 0;
      return;
   }
   struct xdevice *d = c->dev;
   uint64_t ts[PROF_QUERIES];
   VkResult r = d->GetQueryPoolResults(d->handle, c->qp, 0, c->nq, sizeof(ts), ts, 8, VK_QUERY_RESULT_64_BIT);
   if (r == VK_SUCCESS) {
      for (uint32_t i = 0; i + 1 < c->nq; i += 2) {
         const uint64_t dt = (ts[i + 1] - ts[i]) & d->ts_mask;
         xprof_add(c->qk[i / 2], (uint64_t)(dt * d->ts_period));
      }
   } else {
      xprof_lost(c->nq / 2);
   }
   c->nq = 0;
}

/* a time stamp pair around a dispatch of a replaced kernel; both at the bottom of the pipe, so the first waits for
 * the work before the dispatch and the second for the dispatch */
static bool
prof_pool(struct xcmd *c)
{
   struct xdevice *d = c->dev;
   if (!c->qp) {
      VkQueryPoolCreateInfo qi = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, 0, 0, VK_QUERY_TYPE_TIMESTAMP,
                                   PROF_QUERIES, 0 };
      if (d->CreateQueryPool(d->handle, &qi, NULL, &c->qp)) {
         c->qp = VK_NULL_HANDLE;
         return false;
      }
      d->CmdResetQueryPool(c->handle, c->qp, 0, PROF_QUERIES);
   }
   if (c->nq + 2 > PROF_QUERIES) {
      c->qlost++;
      return false;
   }
   return true;
}

/* mode 2: the first replaced dispatch after other work starts a run (its time stamp waits for that work); the next
 * bind of another pipeline or the end of the command buffer ends it */
static void
prof_run_start(struct xcmd *c)
{
   struct xdevice *d = c->dev;
   if (c->in_run || !c->primary || !prof_pool(c))
      return;
   c->qk[c->nq / 2] = d->prof_run;
   d->CmdWriteTimestamp(c->handle, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, c->qp, c->nq++);
   c->in_run = true;
}

static void
prof_run_end(struct xcmd *c)
{
   if (!c->in_run)
      return;
   c->dev->CmdWriteTimestamp(c->handle, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, c->qp, c->nq++);
   c->in_run = false;
}

static bool
prof_before(struct xcmd *c)
{
   struct xdevice *d = c->dev;
   if (!d->prof || !c->primary || c->bound->prof < 0)
      return false;
   if (d->prof_mode == 2) {
      prof_run_start(c);
      return false;
   }
   if (!c->qp) {
      VkQueryPoolCreateInfo qi = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, 0, 0, VK_QUERY_TYPE_TIMESTAMP,
                                   PROF_QUERIES, 0 };
      if (d->CreateQueryPool(d->handle, &qi, NULL, &c->qp)) {
         c->qp = VK_NULL_HANDLE;
         return false;
      }
      d->CmdResetQueryPool(c->handle, c->qp, 0, PROF_QUERIES);
   }
   if (c->nq + 2 > PROF_QUERIES) {
      c->qlost++;
      return false;
   }
   c->qk[c->nq / 2] = c->bound->prof;
   d->CmdWriteTimestamp(c->handle, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, c->qp, c->nq++);
   return true;
}

static void
prof_after(struct xcmd *c)
{
   c->dev->CmdWriteTimestamp(c->handle, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, c->qp, c->nq++);
}

static void
cmd_release_pools(struct xcmd *c)
{
   prof_harvest(c);
   if (c->qp)
      c->dev->DestroyQueryPool(c->dev->handle, c->qp, NULL);
   c->qp = VK_NULL_HANDLE;
   if (c->dev->dp)
      dp_free(c);
   if (c->dev->fsr)
      fsr_flush(c);
   for (unsigned i = 0; i < c->npools; i++)
      c->dev->DestroyDescriptorPool(c->dev->handle, c->pools[i], NULL);
   c->npools = 0;
   c->pools_full = 0;
}

/* ---- XMX_LAYER_SUBMIT_BARRIER=drop (submit.h): which command buffers hold nothing but the full barrier ----
 * A command buffer is recorded by one thread at a time (the application's duty), so its sub_state needs no lock; the
 * submitting threads read only the device's sub_marked. */

/* The command buffers that are BEGUN or BARRIER, on any device. While there is none - all the time but for the
 * moments in which vkd3d-proton records its barrier command buffers - a command costs its watcher one load. */
static atomic_uint sub_open;
/* an application got a command buffer command the layer's build does not know through vkGetInstanceProcAddr, where
 * the device is not known: as sub_blind, for every device */
static atomic_bool sub_blind_all;

/* a BEGUN or BARRIER command buffer is not the barrier's after all */
static void
sub_reject(struct xcmd *c, enum xsub_reject why)
{
   c->sub_state = XSUB_C_NONE;
   atomic_fetch_sub(&sub_open, 1);
   atomic_fetch_add_explicit(&xsub_stats.rejected[why], 1, memory_order_relaxed);
}

/* vkBeginCommandBuffer succeeded, and the layer's tools have recorded what they record at a begin. A candidate is a
 * primary command buffer begun with exactly SIMULTANEOUS_USE; it stays one only if nothing of the layer's is in it
 * (XMX_LAYER_PROF resets its query pool here, XMX_LAYER_DRAWPROF resets its own and writes a time stamp while
 * recording: such a command buffer has to run for those to be read) and if its queue is one the mode applies to. */
static void
sub_begin(struct xdevice *d, struct xcmd *c, const VkCommandBufferBeginInfo *bi)
{
   if (!c->primary || bi->flags != VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT || bi->pNext)
      return;
   enum xsub_reject why;
   if (atomic_load(&d->sub_blind) || atomic_load(&sub_blind_all)) {
      why = XSUB_J_UNKNOWN;
   } else if (c->qp || c->dok || c->dcb) {
      why = XSUB_J_LAYER;
   } else if (!c->family1 || c->family1 > 32 || !(d->sub_families >> (c->family1 - 1) & 1)) {
      why = XSUB_J_FAMILY;
   } else {
      c->sub_state = XSUB_C_BEGUN;
      atomic_fetch_add(&sub_open, 1);
      return;
   }
   atomic_fetch_add_explicit(&xsub_stats.rejected[why], 1, memory_order_relaxed);
}

/* the watchers (submit_cmds.inc): a command was recorded while some command buffer is BEGUN or BARRIER */
static void
sub_touch(VkCommandBuffer cb)
{
   struct xcmd *c = cmd_of(cb);
   if (c && (c->sub_state == XSUB_C_BEGUN || c->sub_state == XSUB_C_BARRIER))
      sub_reject(c, XSUB_J_OTHER);
}

/* ... a barrier (full: the one of xsub_full_barrier2): the full one as the first command is what is looked for */
static void
sub_barrier(VkCommandBuffer cb, bool full)
{
   struct xcmd *c = cmd_of(cb);
   if (!c || (c->sub_state != XSUB_C_BEGUN && c->sub_state != XSUB_C_BARRIER))
      return;
   if (full && c->sub_state == XSUB_C_BEGUN)
      c->sub_state = XSUB_C_BARRIER;
   else
      sub_reject(c, XSUB_J_BARRIER);
}

/* vkEndCommandBuffer returned r for a BEGUN or BARRIER command buffer: with the barrier in it, it is one of the
 * device's barrier command buffers from here on */
static void
sub_end(struct xdevice *d, struct xcmd *c, VkResult r)
{
   enum xsub_reject why = XSUB_J_FULL;
   if (c->sub_state != XSUB_C_BARRIER) {
      why = XSUB_J_EMPTY;
   } else if (r != VK_SUCCESS) {
      why = XSUB_J_OPEN;
   } else if (atomic_load(&d->sub_blind) || atomic_load(&sub_blind_all)) {
      why = XSUB_J_UNKNOWN;
   } else {
      for (unsigned i = 0; i < XSUB_SLOTS; i++) {
         uintptr_t none = 0;
         if (!atomic_compare_exchange_strong(&d->sub_marked[i], &none, (uintptr_t)c->handle))
            continue;
         unsigned hi = atomic_load(&d->sub_hi);
         while (hi < i + 1 && !atomic_compare_exchange_weak(&d->sub_hi, &hi, i + 1))
            ;
         c->sub_slot = (uint8_t)i;
         c->sub_state = XSUB_C_MARKED;
         atomic_fetch_sub(&sub_open, 1);
         const unsigned n = atomic_fetch_add(&d->sub_nmarked, 1) + 1;
         if (atomic_fetch_add_explicit(&xsub_stats.marked, 1, memory_order_relaxed) < 16)
            xlog("submit: command buffer %p (queue family %u) holds nothing but the full barrier: left out of "
                 "submissions it ends from now on (%u such command buffer%s)",
                 (void *)c->handle, c->family1 - 1, n, n == 1 ? "" : "s");
         return;
      }
   }
   sub_reject(c, why);
}

/* the command buffer is begun again, reset or freed, or its pool is reset or destroyed: whatever it was, it is not
 * any more */
static void
sub_forget(struct xcmd *c)
{
   if (c->sub_state == XSUB_C_MARKED) {
      atomic_store(&c->dev->sub_marked[c->sub_slot], 0);
      atomic_fetch_sub(&c->dev->sub_nmarked, 1);
      c->sub_state = XSUB_C_NONE;
      if (atomic_fetch_add_explicit(&xsub_stats.forgotten, 1, memory_order_relaxed) < 16)
         xlog("submit: command buffer %p is recorded again, reset or freed: no barrier command buffer any more",
              (void *)c->handle);
   } else if (c->sub_state != XSUB_C_NONE) {
      sub_reject(c, XSUB_J_OPEN);
   }
}

/* xsub_trim's question: is this one of the device's barrier command buffers? */
static bool
sub_marked(void *user, VkCommandBuffer cb)
{
   struct xdevice *d = user;
   const uintptr_t h = (uintptr_t)cb;
   const unsigned hi = atomic_load_explicit(&d->sub_hi, memory_order_acquire);
   for (unsigned i = 0; h && i < hi; i++)
      if (atomic_load_explicit(&d->sub_marked[i], memory_order_acquire) == h)
         return true;
   return false;
}

/* XMX_LAYER_DRAWPROF, XMX_LAYER_FILL=cs and XMX_LAYER_SUBMIT_BARRIER=drop only (the hook is not handed out
 * otherwise): the queue family of the pool's command buffers */
static VKAPI_ATTR VkResult VKAPI_CALL
x_CreateCommandPool(VkDevice device, const VkCommandPoolCreateInfo *ci, const VkAllocationCallbacks *alloc,
                    VkCommandPool *out)
{
   struct xdevice *d = dev_of(device);
   VkResult r = d->CreateCommandPool(device, ci, alloc, out);
   if (r == VK_SUCCESS && (d->dp || d->fill || d->sub))
      xmap_put(&poolfam, HKEY(*out), (void *)(uintptr_t)(ci->queueFamilyIndex + 1));
   return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL
x_AllocateCommandBuffers(VkDevice device, const VkCommandBufferAllocateInfo *ai, VkCommandBuffer *out)
{
   struct xdevice *d = dev_of(device);
   VkResult r = d->AllocateCommandBuffers(device, ai, out);
   if (r)
      return r;
   struct xcmdpool *cp = xmap_get(&cmdpools, HKEY(ai->commandPool));
   if (!cp) {
      cp = calloc(1, sizeof(*cp));
      cp->dev = d;
      cp->handle = ai->commandPool;
      xmap_put(&cmdpools, HKEY(ai->commandPool), cp);
   }
   for (uint32_t i = 0; i < ai->commandBufferCount; i++) {
      struct xcmd *c = calloc(1, sizeof(*c));
      c->handle = out[i];
      c->pool = cp;
      c->next = cp->cmds;
      if (cp->cmds)
         cp->cmds->prev = c;
      cp->cmds = c;
      c->dev = d;
      c->primary = ai->level == VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      if (d->dp || d->fill || d->sub)
         c->family1 = (uint32_t)(uintptr_t)xmap_get(&poolfam, HKEY(ai->commandPool));
      xmap_put(&cmdbufs, (uint64_t)(uintptr_t)out[i], c);
   }
   return r;
}

static VKAPI_ATTR void VKAPI_CALL
x_FreeCommandBuffers(VkDevice device, VkCommandPool pool, uint32_t n, const VkCommandBuffer *cbs)
{
   struct xdevice *d = dev_of(device);
   atomic_fetch_add(&cmd_epoch, 1);
   for (uint32_t i = 0; i < n; i++) {
      struct xcmd *c = cbs[i] ? xmap_take(&cmdbufs, (uint64_t)(uintptr_t)cbs[i]) : NULL;
      if (c) {
         if (c->prev)
            c->prev->next = c->next;
         else
            c->pool->cmds = c->next;
         if (c->next)
            c->next->prev = c->prev;
         cmd_release_pools(c);
         if (d->heaplog)
            xhl_cmd_gone(c->handle);
         if (c->sub_state)
            sub_forget(c);
         free(c);
      }
   }
   d->FreeCommandBuffers(device, pool, n, cbs);
}

static void
cmd_reset(struct xcmd *c)
{
   if (c->sub_state)
      sub_forget(c);   /* XMX_LAYER_SUBMIT_BARRIER=drop: no barrier command buffer until it is recorded as one again */
   prof_harvest(c);
   if (c->dev->dp)
      dp_reset(c);
   if (c->dev->heaplog)
      xhl_cmd_reset(c->handle);
   if (c->dev->fsr) {
      /* XMX_LAYER_FSR=fixed: no pipeline bound, no shading rate set */
      fsr_flush(c);
      xfsr_cmd_reset(&c->fsr, false);
      c->fsr_e = NULL;
   }
   c->in_run = false;
   c->bound = NULL;
   c->vk_pushed = false;
   /* XMX_LAYER_FILL=cs: no compute pipeline bound, no compute push constants pushed, nothing active */
   c->cs_app = VK_NULL_HANDLE;
   c->pc_low = false;
   c->fill_cond = false;
   c->fill_statq = 0;
   memset(c->sets, 0, sizeof(c->sets));
   for (unsigned i = 0; i < c->npools; i++)
      c->dev->ResetDescriptorPool(c->dev->handle, c->pools[i], 0);
   c->pools_full = 0;
}

static VKAPI_ATTR VkResult VKAPI_CALL
x_BeginCommandBuffer(VkCommandBuffer cb, const VkCommandBufferBeginInfo *bi)
{
   struct xcmd *c = cmd_of(cb);
   struct xdevice *d = c ? c->dev : dev_of(cb);
   if (c)
      cmd_reset(c);
   /* XMX_LAYER_FSR=fixed: a secondary command buffer that continues a render pass instance of dynamic rendering does
    * not say whether that has a shading rate attachment, so it may have one. (One that continues a VkRenderPass
    * cannot draw with a fixed variant: those are made for dynamic rendering only.) */
   if (c && d->fsr && !c->primary && (bi->flags & VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT) &&
       bi->pInheritanceInfo && bi->pInheritanceInfo->renderPass == VK_NULL_HANDLE)
      c->fsr.att = true;
   VkResult r = d->BeginCommandBuffer(cb, bi);
   if (c && c->qp && r == VK_SUCCESS)
      d->CmdResetQueryPool(cb, c->qp, 0, PROF_QUERIES);
   if (c && d->dp && r == VK_SUCCESS)
      dp_begin(c);
   if (c && d->sub && r == VK_SUCCESS)
      sub_begin(d, c, bi);
   return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL
x_EndCommandBuffer(VkCommandBuffer cb)
{
   struct xcmd *c = cmd_of(cb);
   struct xdevice *d = c ? c->dev : dev_of(cb);
   if (c)
      prof_run_end(c);
   /* XMX_LAYER_DRAWPROF_CMDS: the second time stamp of the command buffer's own pair (none if it ends in a suspended
    * render pass instance: then dp_harvest skips the pair) */
   if (c && c->dcb == 1 && !c->dnots) {
      d->CmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, c->dqp, 1);
      c->dcb = 2;
   }
   if (!c || (c->sub_state != XSUB_C_BEGUN && c->sub_state != XSUB_C_BARRIER))
      return d->EndCommandBuffer(cb);
   /* XMX_LAYER_SUBMIT_BARRIER=drop: a command buffer begun as vkd3d-proton's barrier command buffer is */
   const VkResult r = d->EndCommandBuffer(cb);
   sub_end(d, c, r);
   return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL
x_ResetCommandBuffer(VkCommandBuffer cb, VkCommandBufferResetFlags f)
{
   struct xcmd *c = cmd_of(cb);
   struct xdevice *d = c ? c->dev : dev_of(cb);
   if (c)
      cmd_reset(c);
   return d->ResetCommandBuffer(cb, f);
}

/* the pool's command buffers and the pool itself (already out of cmdpools) */
static void
cmdpool_free(struct xcmdpool *cp)
{
   for (struct xcmd *c = cp->cmds, *n; c; c = n) {
      n = c->next;
      xmap_take(&cmdbufs, (uint64_t)(uintptr_t)c->handle);
      cmd_release_pools(c);
      if (c->dev->heaplog)
         xhl_cmd_gone(c->handle);
      if (c->sub_state)
         sub_forget(c);
      free(c);
   }
   atomic_fetch_add(&cmd_epoch, 1);
   free(cp);
}

static VKAPI_ATTR VkResult VKAPI_CALL
x_ResetCommandPool(VkDevice device, VkCommandPool pool, VkCommandPoolResetFlags f)
{
   struct xdevice *d = dev_of(device);
   struct xcmdpool *cp = xmap_get(&cmdpools, HKEY(pool));
   for (struct xcmd *c = cp ? cp->cmds : NULL; c; c = c->next)
      cmd_reset(c);
   return d->ResetCommandPool(device, pool, f);
}

static VKAPI_ATTR void VKAPI_CALL
x_DestroyCommandPool(VkDevice device, VkCommandPool pool, const VkAllocationCallbacks *alloc)
{
   struct xdevice *d = dev_of(device);
   struct xcmdpool *cp = pool ? xmap_take(&cmdpools, HKEY(pool)) : NULL;
   if (cp)
      cmdpool_free(cp);
   if (pool && (d->dp || d->fill || d->sub))
      xmap_take(&poolfam, HKEY(pool));
   d->DestroyCommandPool(device, pool, alloc);
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdBindPipeline(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline p)
{
   if (bp != VK_PIPELINE_BIND_POINT_COMPUTE) {
      struct xdevice *d = dev_of(cb);
      if (d->prof_mode == 2 || d->dp || d->fsr) {
         struct xcmd *c = cmd_of(cb);
         if (c)
            prof_run_end(c);
         if (c && d->dp && bp == VK_PIPELINE_BIND_POINT_GRAPHICS)
            c->dgfx = dp_bind(c, p);
         /* XMX_LAYER_FSR=fixed: the fixed or the dynamic variant, as the shading rate state has it */
         if (c && d->fsr && bp == VK_PIPELINE_BIND_POINT_GRAPHICS) {
            fsr_bind(d, c, cb, p);
            return;
         }
      }
      d->CmdBindPipeline(cb, bp, p);
      return;
   }
   struct xcmd *c = cmd_of(cb);
   struct xdevice *d = c ? c->dev : dev_of(cb);
   if (c && d->dp)
      c->dcmp = dp_bind(c, p);
   if (c) {
      c->bound = atomic_load_explicit(&replaced_count, memory_order_relaxed) ? kernel_of(p) : NULL;
      if (!c->bound)
         prof_run_end(c);
      c->cs_app = p;   /* XMX_LAYER_FILL=cs: bound again after a replaced fill (fill_emit) */
   }
   if (d->heaplog)
      xhl_bind(cb, p);
   d->CmdBindPipeline(cb, bp, p);
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdBindDescriptorSets(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout layout, uint32_t first,
                        uint32_t n, const VkDescriptorSet *sets, uint32_t ndyn, const uint32_t *dyn)
{
   if (bp != VK_PIPELINE_BIND_POINT_COMPUTE) {
      dev_of(cb)->CmdBindDescriptorSets(cb, bp, layout, first, n, sets, ndyn, dyn);
      return;
   }
   struct xcmd *c = cmd_of(cb);
   struct xdevice *d = c ? c->dev : dev_of(cb);
   if (c && bp == VK_PIPELINE_BIND_POINT_COMPUTE)
      for (uint32_t i = 0; i < n && first + i < 8; i++)
         c->sets[first + i] = sets[i];
   d->CmdBindDescriptorSets(cb, bp, layout, first, n, sets, ndyn, dyn);
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdPushConstants(VkCommandBuffer cb, VkPipelineLayout layout, VkShaderStageFlags stages, uint32_t off,
                   uint32_t size, const void *data)
{
   if (!(stages & VK_SHADER_STAGE_COMPUTE_BIT)) {
      dev_of(cb)->CmdPushConstants(cb, layout, stages, off, size, data);
      return;
   }
   struct xcmd *c = cmd_of(cb);
   struct xdevice *d = c ? c->dev : dev_of(cb);
   if (c && (stages & VK_SHADER_STAGE_COMPUTE_BIT) && off < sizeof(c->pc)) {
      memcpy(c->pc + off, data, size <= sizeof(c->pc) - off ? size : sizeof(c->pc) - off);
      if (off < XFILL_PUSH_BYTES)
         c->pc_low = true;   /* XMX_LAYER_FILL=cs: pushed again after a replaced fill (fill_emit) */
   }
   d->CmdPushConstants(cb, layout, stages, off, size, data);
}

/* XMX_LAYER_FILL=cs only (the hook is not handed out otherwise): the same through vkCmdPushConstants2, so that the
 * compute push constants the layer keeps are the application's whichever command pushed them */
static VKAPI_ATTR void VKAPI_CALL
x_CmdPushConstants2(VkCommandBuffer cb, const VkPushConstantsInfo *pi)
{
   struct xcmd *c = cmd_of(cb);
   struct xdevice *d = c ? c->dev : dev_of(cb);
   if (c && (pi->stageFlags & VK_SHADER_STAGE_COMPUTE_BIT) && pi->offset < sizeof(c->pc)) {
      memcpy(c->pc + pi->offset, pi->pValues,
             pi->size <= sizeof(c->pc) - pi->offset ? pi->size : sizeof(c->pc) - pi->offset);
      if (pi->offset < XFILL_PUSH_BYTES)
         c->pc_low = true;
   }
   d->CmdPushConstants2(cb, pi);
}

/* XeSS' descriptor push in a Vulkan game (vkwrap, XMX_VK_PUSH_SET): kept for the next dispatches, never passed on.
 * Samplers first, then the resources in the order of the kernel's surfaces, one descriptor per write. */
static VKAPI_ATTR void VKAPI_CALL
x_CmdPushDescriptorSetKHR(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout layout, uint32_t set,
                          uint32_t n, const VkWriteDescriptorSet *w)
{
   if (set != XMX_VK_PUSH_SET || layout != VK_NULL_HANDLE) {
      struct xdevice *d = dev_of(cb);
      if (d->CmdPushDescriptorSetKHR)
         d->CmdPushDescriptorSetKHR(cb, bp, layout, set, n, w);
      return;
   }
   struct xcmd *c = cmd_of(cb);
   if (!c)
      return;
   c->vk_n = 0;
   c->vk_sampler = VK_NULL_HANDLE;
   for (uint32_t i = 0; i < n; i++) {
      const VkDescriptorType t = w[i].descriptorType;
      if (t == VK_DESCRIPTOR_TYPE_SAMPLER) {
         if (!c->vk_sampler && w[i].pImageInfo)
            c->vk_sampler = w[i].pImageInfo->sampler;
         continue;
      }
      if (c->vk_n == NSURF_BINDINGS)
         break;
      const uint32_t k = c->vk_n++;
      c->vk_type[k] = t;
      if (t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
         if (w[i].pBufferInfo)
            c->vk_buf[k] = w[i].pBufferInfo[0];
      } else if (w[i].pImageInfo) {
         c->vk_img[k] = w[i].pImageInfo[0];
      }
   }
   c->vk_pushed = true;
}

/* a descriptor set of the layer's layout for this command buffer; a pool that ran out is not tried again until the
 * command buffer is reset */
static VkDescriptorSet
cmd_alloc_set(struct xcmd *c, struct xlayer_set *ls)
{
   struct xdevice *d = c->dev;
   for (unsigned i = 0; i < c->npools; i++) {
      if (c->pool_ls[i] != ls || (c->pools_full >> i & 1))
         continue;
      VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, 0, c->pools[i], 1, &ls->layout };
      VkDescriptorSet s;
      if (d->AllocateDescriptorSets(d->handle, &ai, &s) == VK_SUCCESS)
         return s;
      c->pools_full |= 1ull << i;
   }
   if (c->npools == 64)
      return VK_NULL_HANDLE;
   VkMutableDescriptorTypeListEXT lists[2] = { { ls->nmut, ls->mut_types }, { 0, 0 } };
   VkMutableDescriptorTypeCreateInfoEXT mci = { VK_STRUCTURE_TYPE_MUTABLE_DESCRIPTOR_TYPE_CREATE_INFO_EXT, 0, 2, lists };
   VkDescriptorPoolSize sizes[2] = { { VK_DESCRIPTOR_TYPE_MUTABLE_EXT, SETS_PER_POOL * NSURF_BINDINGS },
                                     { VK_DESCRIPTOR_TYPE_SAMPLER, SETS_PER_POOL } };
   VkDescriptorPoolCreateInfo pci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, &mci,
                                      (ls->flags & VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT) ?
                                         VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT : 0,
                                      SETS_PER_POOL, 2, sizes };
   if (d->CreateDescriptorPool(d->handle, &pci, NULL, &c->pools[c->npools]))
      return VK_NULL_HANDLE;
   c->pool_ls[c->npools] = ls;
   VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, 0, c->pools[c->npools++], 1,
                                      &ls->layout };
   VkDescriptorSet s;
   return d->AllocateDescriptorSets(d->handle, &ai, &s) == VK_SUCCESS ? s : VK_NULL_HANDLE;
}

/* before a dispatch of a replaced pipeline: the layer's set from vkd3d's heap, bound at its index. false if the set
 * cannot be made: the dispatch is then left out, since the kernel would run with no or a stale set of the layer's
 * (a GPU fault). A null set is no way out: it needs a descriptor set just the same, and without the heap there is
 * nothing valid to copy into it. */
static bool
prepare_dispatch(struct xcmd *c)
{
   struct xkernel *k = c->bound;
   struct xdevice *d = c->dev;
   if (k->vkpush) {
      /* a Vulkan game: surface i is the i-th resource of XeSS' last push (vkCmdPushXeSSDescriptorsINTEL) */
      if (!c->vk_pushed || c->vk_n < k->nsurf) {
         static atomic_bool said;
         if (!atomic_exchange(&said, true))
            xlog("kernel %s: dispatched with %u pushed resources for %u surfaces: dispatches left out", k->hash,
                 c->vk_pushed ? c->vk_n : 0, k->nsurf);
         return false;
      }
      VkDescriptorSet s = cmd_alloc_set(c, k->ls);
      if (!s)
         return false;
      VkWriteDescriptorSet w[NSURF_BINDINGS + 1];
      for (uint32_t i = 0; i < k->nsurf; i++) {
         const bool buf = c->vk_type[i] == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
                          c->vk_type[i] == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
         w[i] = (VkWriteDescriptorSet){ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, s, i, 0, 1, c->vk_type[i],
                                        buf ? NULL : &c->vk_img[i], buf ? &c->vk_buf[i] : NULL, NULL };
      }
      VkDescriptorImageInfo sii = { c->vk_sampler && k->sampler ? c->vk_sampler : d->default_sampler };
      w[k->nsurf] = (VkWriteDescriptorSet){ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, s, SAMPLER_BINDING, 0, 1,
                                            VK_DESCRIPTOR_TYPE_SAMPLER, &sii, NULL, NULL };
      d->UpdateDescriptorSets(d->handle, k->nsurf + 1, w, 0, NULL);
      d->CmdBindDescriptorSets(c->handle, VK_PIPELINE_BIND_POINT_COMPUTE, k->layout, k->set_index, 1, &s, 0, NULL);
      return true;
   }
   const VkDescriptorSet heap = k->heap_set < 8 ? c->sets[k->heap_set] : VK_NULL_HANDLE;
   if (k->nsurf && !heap) {
      static atomic_bool said;
      if (!atomic_exchange(&said, true))
         xlog("kernel %s dispatched without its descriptor heap (set %u) bound: dispatches left out", k->hash,
              k->heap_set);
      return false;
   }
   VkDescriptorSet s = cmd_alloc_set(c, k->ls);
   if (!s) {
      static atomic_bool said;
      if (!atomic_exchange(&said, true))
         xlog("kernel %s: no descriptor set for the dispatch: dispatches left out", k->hash);
      return false;
   }
   VkCopyDescriptorSet cp[NSURF_BINDINGS + 1];
   uint32_t ncp = 0;
   uint32_t pc[XMX_PC_BYTES / 4];
   memcpy(pc, c->pc, sizeof(pc));
   for (uint32_t i = 0; i < k->nsurf; i++) {
      uint32_t idx = pc[k->table_off[i] / 4] + k->elem[i];
      if (idx >= k->heap_count)
         idx = 0;   /* as a null surface would be: a valid descriptor instead of a wild one */
      cp[ncp++] = (VkCopyDescriptorSet){ VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET, 0, heap, k->heap_binding, idx, s, i, 0, 1 };
   }
   VkDescriptorImageInfo sii = { 0 };
   VkWriteDescriptorSet w = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, s, SAMPLER_BINDING, 0, 1,
                              VK_DESCRIPTOR_TYPE_SAMPLER, &sii };
   uint32_t nw = 0;
   if (k->sampler) {
      const VkDescriptorSet sh = k->sampler_heap_set < 8 ? c->sets[k->sampler_heap_set] : VK_NULL_HANDLE;
      if (k->sampler_mode == 1 && sh) {
         cp[ncp++] = (VkCopyDescriptorSet){ VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET, 0, sh, k->sampler_heap_binding,
                                            pc[k->sampler_pc_off / 4], s, SAMPLER_BINDING, 0, 1 };
      } else {
         sii.sampler = k->sampler_mode == 0 ? k->static_sampler : d->default_sampler;
         nw = 1;
      }
   } else {
      sii.sampler = d->default_sampler;   /* every binding of the set gets a valid descriptor */
      nw = 1;
   }
   d->UpdateDescriptorSets(d->handle, nw, &w, ncp, cp);
   d->CmdBindDescriptorSets(c->handle, VK_PIPELINE_BIND_POINT_COMPUTE, k->layout, k->set_index, 1, &s, 0, NULL);
   return true;
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdDispatch(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z)
{
   struct xcmd *c = cmd_of(cb);
   struct xdevice *d = c ? c->dev : dev_of(cb);
   if (d->heaplog)
      xhl_dispatch(cb, "Dispatch", x, y, z);
   if (c && c->bound && !c->bound->heap && !prepare_dispatch(c))
      return;
   const bool t = c && c->bound && prof_before(c);
   const bool dt = d->dp && c && dp_before(c, c->dcmp);
   d->CmdDispatch(cb, x, y, z);
   if (dt)
      dp_after(c);
   if (t)
      prof_after(c);
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdDispatchBase(VkCommandBuffer cb, uint32_t bx, uint32_t by, uint32_t bz, uint32_t x, uint32_t y, uint32_t z)
{
   struct xcmd *c = cmd_of(cb);
   struct xdevice *d = c ? c->dev : dev_of(cb);
   if (d->heaplog)
      xhl_dispatch(cb, "DispatchBase", x, y, z);
   if (c && c->bound && !c->bound->heap && !prepare_dispatch(c))
      return;
   const bool t = c && c->bound && prof_before(c);
   const bool dt = d->dp && c && dp_before(c, c->dcmp);
   d->CmdDispatchBase(cb, bx, by, bz, x, y, z);
   if (dt)
      dp_after(c);
   if (t)
      prof_after(c);
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdDispatchIndirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off)
{
   struct xcmd *c = cmd_of(cb);
   struct xdevice *d = c ? c->dev : dev_of(cb);
   if (d->heaplog)
      xhl_dispatch(cb, "DispatchIndirect", 0, 0, 0);
   if (c && c->bound && !c->bound->heap && !prepare_dispatch(c))
      return;
   const bool t = c && c->bound && prof_before(c);
   const bool dt = d->dp && c && dp_before(c, c->dcmp);
   d->CmdDispatchIndirect(cb, b, off);
   if (dt)
      dp_after(c);
   if (t)
      prof_after(c);
}

/* ---- XMX_LAYER_DRAWPROF: the draws (the hooks are not handed out otherwise) ---- */
#define DP_DRAW(call)                                     \
   struct xcmd *c = cmd_of(cb);                           \
   struct xdevice *d = c ? c->dev : dev_of(cb);           \
   const bool dt = d->dp && c && dp_before(c, c->dgfx);   \
   d->call;                                               \
   if (dt)                                                \
      dp_after(c);

/* device generated commands (vkd3d-proton's ExecuteIndirect): timed as one call of the bound pipeline */
static VKAPI_ATTR void VKAPI_CALL
x_CmdExecuteGeneratedCommandsEXT(VkCommandBuffer cb, VkBool32 pre, const VkGeneratedCommandsInfoEXT *gi)
{
   struct xcmd *c = cmd_of(cb);
   struct xdevice *d = c ? c->dev : dev_of(cb);
   struct xdp_pipe *p = !c ? NULL : (gi->shaderStages & VK_SHADER_STAGE_COMPUTE_BIT) ? c->dcmp : c->dgfx;
   if (d->dp) {
      xdp_untimed(XDP_U_DGC);
      if (!p)
         xdp_untimed(XDP_U_DGC_NOPIPE);
   }
   const bool dt = d->dp && c && dp_before(c, p);
   d->CmdExecuteGeneratedCommandsEXT(cb, pre, gi);
   if (dt)
      dp_after(c);
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdDraw(VkCommandBuffer cb, uint32_t nv, uint32_t ni, uint32_t fv, uint32_t fi)
{
   DP_DRAW(CmdDraw(cb, nv, ni, fv, fi))
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdDrawIndexed(VkCommandBuffer cb, uint32_t nx, uint32_t ni, uint32_t fx, int32_t vo, uint32_t fi)
{
   DP_DRAW(CmdDrawIndexed(cb, nx, ni, fx, vo, fi))
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdDrawIndirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, uint32_t n, uint32_t stride)
{
   DP_DRAW(CmdDrawIndirect(cb, b, off, n, stride))
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdDrawIndexedIndirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, uint32_t n, uint32_t stride)
{
   DP_DRAW(CmdDrawIndexedIndirect(cb, b, off, n, stride))
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdDrawIndirectCount(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, VkBuffer cbuf, VkDeviceSize coff,
                       uint32_t max, uint32_t stride)
{
   DP_DRAW(CmdDrawIndirectCount(cb, b, off, cbuf, coff, max, stride))
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdDrawIndexedIndirectCount(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, VkBuffer cbuf, VkDeviceSize coff,
                              uint32_t max, uint32_t stride)
{
   DP_DRAW(CmdDrawIndexedIndirectCount(cb, b, off, cbuf, coff, max, stride))
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdDrawMultiEXT(VkCommandBuffer cb, uint32_t n, const VkMultiDrawInfoEXT *di, uint32_t ni, uint32_t fi,
                  uint32_t stride)
{
   DP_DRAW(CmdDrawMultiEXT(cb, n, di, ni, fi, stride))
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdDrawMultiIndexedEXT(VkCommandBuffer cb, uint32_t n, const VkMultiDrawIndexedInfoEXT *di, uint32_t ni,
                         uint32_t fi, uint32_t stride, const int32_t *vo)
{
   DP_DRAW(CmdDrawMultiIndexedEXT(cb, n, di, ni, fi, stride, vo))
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdDrawIndirectByteCountEXT(VkCommandBuffer cb, uint32_t ni, uint32_t fi, VkBuffer cbuf, VkDeviceSize coff,
                              uint32_t off, uint32_t stride)
{
   DP_DRAW(CmdDrawIndirectByteCountEXT(cb, ni, fi, cbuf, coff, off, stride))
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdDrawMeshTasksEXT(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z)
{
   DP_DRAW(CmdDrawMeshTasksEXT(cb, x, y, z))
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdDrawMeshTasksIndirectEXT(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, uint32_t n, uint32_t stride)
{
   DP_DRAW(CmdDrawMeshTasksIndirectEXT(cb, b, off, n, stride))
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdDrawMeshTasksIndirectCountEXT(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, VkBuffer cbuf, VkDeviceSize coff,
                                   uint32_t max, uint32_t stride)
{
   DP_DRAW(CmdDrawMeshTasksIndirectCountEXT(cb, b, off, cbuf, coff, max, stride))
}

/* ---- XMX_LAYER_DRAWPROF_CMDS: the other commands, each type a pseudo pipeline (drawprof.h) ---- */
/* the hooks are handed out only with XMX_LAYER_DRAWPROF_CMDS and only for commands the driver has */

/* a time stamp pair around a command, as dp_before's */
static inline bool
dpc_before(struct xcmd *c, unsigned type)
{
   if (!c || !c->dev->dpc)
      return false;
   if (c->dok && !c->dnots)
      return dp_before(c, xdp_cmd_pipe(type));
   if (xdp_active())
      xdp_untimed(!c->primary           ? XDP_U_CMD_SECONDARY
                  : !dp_family_timed(c) ? XDP_U_CMD_FAMILY
                  : !c->dok             ? XDP_U_CMD_NOTBEGUN
                                        : XDP_U_NOSTAMP);
   return false;
}

/* ---- XMX_LAYER_DRAWPROF_CMDS_TRACE: the parameters of the fills, updates, copies and blits while recording ----
 * A log line per call (at most XDP_TRACE_MAX per type and recording):
 *   dpt r<recording> cb=<n>.<i> fam=<queue family|?> <primary|secondary> timed=<0|1> cs=<bound compute shader|->
 *       <command> <parameters>
 * n numbers the recordings of all command buffers (1, 2, ...), i the traced calls in one (0, 1, ...). A buffer is
 * <handle>(<size>B u0x<usage>), an image <handle>(f<VkFormat> <w>x<h>x<d> m<mip levels> a<array layers> s<samples>
 * u0x<usage>), "(?)" if its creation was not seen. The GPU time of a timed call follows when its command buffer is
 * harvested (begun again, reset or freed): "dpt cb=<n>.<i> gpu_us=<time|lost>". */
struct dpt_s {
   char b[640];
   size_t n;
};

static void __attribute__((format(printf, 2, 3)))
dpt_add(struct dpt_s *s, const char *fmt, ...)
{
   if (s->n + 1 >= sizeof(s->b))
      return;
   va_list ap;
   va_start(ap, fmt);
   const int k = vsnprintf(s->b + s->n, sizeof(s->b) - s->n, fmt, ap);
   va_end(ap);
   if (k > 0)
      s->n = s->n + (size_t)k < sizeof(s->b) ? s->n + (size_t)k : sizeof(s->b) - 1;
}

static void
dpt_buf(struct dpt_s *s, const char *key, VkBuffer b)
{
   const struct xtrbuf *e = b ? xmap_get(&trbufs, HKEY(b)) : NULL;
   if (e)
      dpt_add(s, " %s=0x%llx(%lluB u0x%llx)", key, (unsigned long long)HKEY(b), (unsigned long long)e->size,
              (unsigned long long)e->usage);
   else
      dpt_add(s, " %s=0x%llx(?)", key, (unsigned long long)HKEY(b));
}

/* the image and its layout in the command (lkey=<VkImageLayout>) */
static void
dpt_img(struct dpt_s *s, const char *key, VkImage im, const char *lkey, VkImageLayout l)
{
   const struct xtrimg *e = im ? xmap_get(&trimgs, HKEY(im)) : NULL;
   if (e)
      dpt_add(s, " %s=0x%llx(f%d %ux%ux%u m%u a%u s%d u0x%x)", key, (unsigned long long)HKEY(im), (int)e->format,
              e->extent.width, e->extent.height, e->extent.depth, e->mips, e->layers, (int)e->samples, e->usage);
   else
      dpt_add(s, " %s=0x%llx(?)", key, (unsigned long long)HKEY(im));
   dpt_add(s, " %s=%d", lkey, (int)l);
}

/* a region of " ext=": "<w>x<h>x<d>@m<mip>", "a<layers>" added if not 1; the first DPT_REGIONS, then ",+<others>" */
#define DPT_REGIONS 4
#define DPT_PRE(k) ((k) ? "," : " ext=")
static void
dpt_ext(struct dpt_s *s, const char *pre, VkExtent3D e, const VkImageSubresourceLayers *sr)
{
   dpt_add(s, "%s%ux%ux%u@m%u", pre, e.width, e.height, e.depth, sr->mipLevel);
   if (sr->layerCount != 1)
      dpt_add(s, "a%u", sr->layerCount);
}

static void
dpt_more(struct dpt_s *s, uint32_t nr)
{
   if (nr > DPT_REGIONS)
      dpt_add(s, ",+%u", nr - DPT_REGIONS);
}

/* the line; a timed call's pair (its first time stamp was just written) is kept for its time at the harvest */
static void
dpt_line(struct xcmd *c, bool dt, unsigned type, const struct dpt_s *s)
{
   const uint32_t i = c->dtri++;
   char cs[20] = "-", fam[12] = "?";
   if (c->dcmp && c->dcmp->cs)
      snprintf(cs, sizeof(cs), "%016llx", (unsigned long long)c->dcmp->cs);
   if (c->family1)
      snprintf(fam, sizeof(fam), "%u", c->family1 - 1);
   xlog("dpt r%u cb=%u.%u fam=%s %s timed=%d cs=%s %s%s", xdp_recording(), c->dseq, i, fam,
        c->primary ? "primary" : "secondary", dt, cs, xdp_cmd_name(type), s->b);
   if (!dt)
      return;
   if (c->dtrn == c->dtrcap) {
      const uint32_t cap = c->dtrcap ? 2 * c->dtrcap : 64;
      struct dpt_pair *p = realloc(c->dtr, cap * sizeof(*p));
      if (!p)
         return;
      c->dtr = p;
      c->dtrcap = cap;
   }
   c->dtr[c->dtrn++] = (struct dpt_pair){ c->dnq - 1, i };
}

/* (cs: XMX_LAYER_FILL=cs records this fill as a compute dispatch; the line then ends in " by=cs") */
static void
dpt_fill(struct xcmd *c, bool dt, VkBuffer b, VkDeviceSize off, VkDeviceSize size, uint32_t v, bool cs)
{
   if (!xdp_trace_take(XDP_C_FILL_BUFFER))
      return;
   struct dpt_s s = { .n = 0 };
   dpt_buf(&s, "dst", b);
   if (size == VK_WHOLE_SIZE)
      dpt_add(&s, " off=%llu size=whole data=0x%08x", (unsigned long long)off, v);
   else
      dpt_add(&s, " off=%llu size=%llu data=0x%08x", (unsigned long long)off, (unsigned long long)size, v);
   if (cs)
      dpt_add(&s, " by=cs");
   dpt_line(c, dt, XDP_C_FILL_BUFFER, &s);
}

static void
dpt_update(struct xcmd *c, bool dt, VkBuffer b, VkDeviceSize off, VkDeviceSize size)
{
   if (!xdp_trace_take(XDP_C_UPDATE_BUFFER))
      return;
   struct dpt_s s = { .n = 0 };
   dpt_buf(&s, "dst", b);
   dpt_add(&s, " off=%llu size=%llu", (unsigned long long)off, (unsigned long long)size);
   dpt_line(c, dt, XDP_C_UPDATE_BUFFER, &s);
}

/* (here and below: r1 the regions of a command's first version, r2 of its second; the other NULL) */
static void
dpt_copy_buffer(struct xcmd *c, bool dt, unsigned type, VkBuffer src, VkBuffer dst, uint32_t nr,
                const VkBufferCopy *r1, const VkBufferCopy2 *r2)
{
   if (!xdp_trace_take(type))
      return;
   struct dpt_s s = { .n = 0 };
   dpt_buf(&s, "src", src);
   dpt_buf(&s, "dst", dst);
   unsigned long long bytes = 0;
   for (uint32_t k = 0; k < nr; k++)
      bytes += r1 ? r1[k].size : r2[k].size;
   dpt_add(&s, " regions=%u bytes=%llu", nr, bytes);
   dpt_line(c, dt, type, &s);
}

/* region extents: those of the source */
static void
dpt_copy_image(struct xcmd *c, bool dt, unsigned type, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl,
               uint32_t nr, const VkImageCopy *r1, const VkImageCopy2 *r2)
{
   if (!xdp_trace_take(type))
      return;
   struct dpt_s s = { .n = 0 };
   dpt_img(&s, "src", src, "slay", sl);
   dpt_img(&s, "dst", dst, "dlay", dl);
   dpt_add(&s, " regions=%u", nr);
   for (uint32_t k = 0; k < nr && k < DPT_REGIONS; k++)
      dpt_ext(&s, DPT_PRE(k), r1 ? r1[k].extent : r2[k].extent, r1 ? &r1[k].srcSubresource : &r2[k].srcSubresource);
   dpt_more(&s, nr);
   dpt_line(c, dt, type, &s);
}

static VkExtent3D
dpt_span(const VkOffset3D *o)
{
   return (VkExtent3D){ (uint32_t)llabs((long long)o[1].x - o[0].x), (uint32_t)llabs((long long)o[1].y - o[0].y),
                        (uint32_t)llabs((long long)o[1].z - o[0].z) };
}

/* region extents: source->destination */
static void
dpt_blit(struct xcmd *c, bool dt, unsigned type, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl,
         uint32_t nr, const VkImageBlit *r1, const VkImageBlit2 *r2, VkFilter f)
{
   if (!xdp_trace_take(type))
      return;
   struct dpt_s s = { .n = 0 };
   dpt_img(&s, "src", src, "slay", sl);
   dpt_img(&s, "dst", dst, "dlay", dl);
   dpt_add(&s, " filter=%d regions=%u", (int)f, nr);
   for (uint32_t k = 0; k < nr && k < DPT_REGIONS; k++) {
      dpt_ext(&s, DPT_PRE(k), dpt_span(r1 ? r1[k].srcOffsets : r2[k].srcOffsets),
              r1 ? &r1[k].srcSubresource : &r2[k].srcSubresource);
      dpt_ext(&s, "->", dpt_span(r1 ? r1[k].dstOffsets : r2[k].dstOffsets),
              r1 ? &r1[k].dstSubresource : &r2[k].dstSubresource);
   }
   dpt_more(&s, nr);
   dpt_line(c, dt, type, &s);
}

/* to_image: vkCmdCopyBufferToImage(2), else vkCmdCopyImageToBuffer(2); region extents: the image's */
static void
dpt_buffer_image(struct xcmd *c, bool dt, unsigned type, bool to_image, VkBuffer b, VkImage im, VkImageLayout l,
                 uint32_t nr, const VkBufferImageCopy *r1, const VkBufferImageCopy2 *r2)
{
   if (!xdp_trace_take(type))
      return;
   struct dpt_s s = { .n = 0 };
   if (to_image) {
      dpt_buf(&s, "src", b);
      dpt_img(&s, "dst", im, "dlay", l);
   } else {
      dpt_img(&s, "src", im, "slay", l);
      dpt_buf(&s, "dst", b);
   }
   dpt_add(&s, " regions=%u", nr);
   for (uint32_t k = 0; k < nr && k < DPT_REGIONS; k++)
      dpt_ext(&s, DPT_PRE(k), r1 ? r1[k].imageExtent : r2[k].imageExtent,
              r1 ? &r1[k].imageSubresource : &r2[k].imageSubresource);
   dpt_more(&s, nr);
   dpt_line(c, dt, type, &s);
}

/* ---- XMX_LAYER_FILL=cs (fill.h): large vkCmdFillBuffer calls as a dispatch of the layer's fill pipeline ---- */

/* A buffer was created. Its fills can be replaced if it has a device address the shader can store through: created
 * with that usage, and not sparse (a protected buffer cannot come: the mode is off where protected memory is on). */
static void
fill_buffer(struct xdevice *d, VkBuffer b, const VkBufferCreateInfo *ci)
{
   free(xmap_take(&fill_bufs, HKEY(b)));   /* a stale entry of a reused handle */
   VkBufferUsageFlags2 usage = ci->usage;
   for (const VkBaseInStructure *s = ci->pNext; s; s = s->pNext)
      if (s->sType == VK_STRUCTURE_TYPE_BUFFER_USAGE_FLAGS_2_CREATE_INFO)
         usage = ((const VkBufferUsageFlags2CreateInfo *)(const void *)s)->usage;
   if (!(usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) ||
       (ci->flags & (VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT |
                     VK_BUFFER_CREATE_SPARSE_ALIASED_BIT | VK_BUFFER_CREATE_PROTECTED_BIT)))
      return;
   struct xfill_buf *e = malloc(sizeof(*e));
   if (!e)
      return;   /* its fills stay the driver's */
   e->dev = d;
   e->size = ci->size;
   atomic_init(&e->va, 0);
   xmap_put(&fill_bufs, HKEY(b), e);
}

/* What becomes of a fill: XFILL_OK, with *pl and the address of its first byte, if the layer records it as a
 * dispatch; else the reason it stays the driver's. The command buffer's part of the rules:
 *  - primary command buffers only: a secondary one inherits state the layer does not see;
 *  - a queue family with graphics and compute (the render engine): on a family without compute a dispatch is not
 *    allowed, and on a compute-only one the driver's fill is a compute shader already;
 *  - not while conditional rendering is active: it discards dispatches whose predicate fails, but never a fill;
 *  - not while a pipeline statistics query counts compute shader invocations: the dispatch would be counted. */
static enum xfill_reason
fill_decide(struct xdevice *d, struct xcmd *c, VkBuffer b, VkDeviceSize off, VkDeviceSize size, struct xfill_plan *pl,
            VkDeviceAddress *addr, VkDeviceSize *bytes)
{
   /* (*bytes, for the counters: the bytes of the fill; of one with VK_WHOLE_SIZE only if the buffer is known) */
   *bytes = size == VK_WHOLE_SIZE ? 0 : size;
   if (size != VK_WHOLE_SIZE && size < d->fill_min)
      return XFILL_R_SMALL;
   struct xfill_buf *e = xmap_get(&fill_bufs, HKEY(b));
   if (!e)
      return XFILL_R_BUFFER;
   if (size == VK_WHOLE_SIZE && off < e->size)
      *bytes = (e->size - off) & ~(VkDeviceSize)3;
   const enum xfill_reason r = xfill_plan(e->size, off, size, d->fill_min, d->fill_max_groups, pl);
   if (r != XFILL_OK)
      return r;
   if (!c->primary)
      return XFILL_R_SECONDARY;
   if (!c->family1 || c->family1 > 32 || !(d->fill_families >> (c->family1 - 1) & 1))
      return XFILL_R_FAMILY;
   if (c->fill_cond)
      return XFILL_R_CONDITIONAL;
   if (c->fill_statq)
      return XFILL_R_STATISTICS;
   /* the address: the same for the buffer's whole life (it is not sparse), asked once */
   VkDeviceAddress va = atomic_load_explicit(&e->va, memory_order_relaxed);
   if (!va) {
      const VkBufferDeviceAddressInfo ai = { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, NULL, b };
      va = d->GetBufferDeviceAddress(d->handle, &ai);
      atomic_store_explicit(&e->va, va, memory_order_relaxed);
   }
   if (!va || ((va + off) & 3))
      return XFILL_R_ADDRESS;
   *addr = va + off;
   return XFILL_OK;
}

/* the same, counted: true if the fill is to be recorded as a dispatch */
static bool
fill_check(struct xdevice *d, struct xcmd *c, VkBuffer b, VkDeviceSize off, VkDeviceSize size, struct xfill_plan *pl,
           VkDeviceAddress *addr)
{
   VkDeviceSize bytes;
   const enum xfill_reason why = fill_decide(d, c, b, off, size, pl, addr, &bytes);
   atomic_fetch_add_explicit(&xfill_stats.seen, 1, memory_order_relaxed);
   atomic_fetch_add_explicit(&xfill_stats.seen_bytes, bytes, memory_order_relaxed);
   if (why != XFILL_OK) {
      atomic_fetch_add_explicit(&xfill_stats.left[why], 1, memory_order_relaxed);
      return false;
   }
   atomic_fetch_add_explicit(&xfill_stats.replaced, 1, memory_order_relaxed);
   atomic_fetch_add_explicit(&xfill_stats.replaced_bytes, bytes, memory_order_relaxed);
   return true;
}

/* The fill as a dispatch, all of it straight to the driver (none of these calls is the application's: the profiling
 * tools do not count them, and what the layer knows of the application's state stays true).
 *
 * Barriers. For the application a transfer command wrote the range, and its own barriers say so; the driver has to
 * hear what really happens, a compute shader writing through the data port:
 *  - before: every earlier command is complete and its writes are out of the write caches before the dispatch
 *    starts. The application's barrier in front of a fill cannot do that: its destination is a transfer stage, for
 *    which ANV waits where its own fill (a draw) would be held back - vkd3d-proton's CLEAR stage stalls at the pixel
 *    shader dispatch, not the command streamer (Mesa 26.3 genX_cmd_buffer.c, resource_barrier_wait_stage), and does
 *    not hold a compute dispatch back. A destination in the compute stage does (wait stage "top").
 *  - after: the dispatch is complete and its data port writes are flushed before any later command. The
 *    application's next barrier names a transfer write as the source; ANV flushes the data port for that too
 *    (anv_pipe_flush_bits_for_access_flags), but only this barrier makes it independent of the driver's version and
 *    covers a fill that no barrier of the application follows. A barrier from a shader write to every command is
 *    also what makes ANV remember a buffer write that a later copy of query results has to wait for
 *    (cmd_buffer_accumulate_barrier_bits, queries.buffer_write_bits), as its own fill does for its render target
 *    write (anv_add_buffer_write_pending_bits).
 * Both are pending in ANV until the next draw, dispatch or transfer and merge with the application's own barrier
 * into one RESOURCE_BARRIER (no L3 flush and no stall asked for: the cheap path on Xe2 and later).
 *
 * State. The fill pipeline's layout has no descriptor set, so binding it leaves the application's descriptor sets
 * bound (ANV keeps them per bind point and builds the binding table again when the application's pipeline comes
 * back: anv_cmd_buffer.c, bind_compute_shader). Its 16 bytes of push constants go to the compute stage only, which
 * ANV keeps apart from the graphics stages' (anv_CmdPushConstants2). Afterwards the application's compute pipeline
 * is bound again and its bytes 0 to 15 are pushed again, to the compute stage, as ANV's own internal compute
 * commands put the state back (anv_cmd_buffer_restore_state). */
static void
fill_emit(struct xdevice *d, struct xcmd *c, VkCommandBuffer cb, const struct xfill_plan *pl, VkDeviceAddress addr,
          uint32_t value)
{
   const VkMemoryBarrier before = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL,
                                    VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                                    VK_ACCESS_SHADER_WRITE_BIT };
   d->CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &before,
                         0, NULL, 0, NULL);
   d->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, d->fill_pipe);
   const struct xfill_push pc = { addr, pl->words, value };
   d->CmdPushConstants(cb, d->fill_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, XFILL_PUSH_BYTES, &pc);
   d->CmdDispatch(cb, pl->groups, 1, 1);
   const VkMemoryBarrier after = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_SHADER_WRITE_BIT, 0 };
   d->CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &after,
                         0, NULL, 0, NULL);
   if (c->cs_app != VK_NULL_HANDLE)
      d->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->cs_app);
   if (c->pc_low)
      d->CmdPushConstants(cb, d->fill_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, XFILL_PUSH_BYTES, c->pc);
}

/* a pipeline statistics query that counts compute shader invocations begins (+1) or ends (-1) */
static inline void
fill_query(struct xcmd *c, VkQueryPool qp, int delta)
{
   if (!c || !atomic_load_explicit(&fill_statpools, memory_order_relaxed) || !xmap_get(&fill_qpools, HKEY(qp)))
      return;
   if (delta > 0)
      c->fill_statq++;
   else if (c->fill_statq)
      c->fill_statq--;
}

/* the counters into the log: every 10 s while they change (at a present), and when a device is destroyed */
static void
fill_log_stats(bool now)
{
   static atomic_uint_fast64_t next, last;
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC_COARSE, &ts);
   const uint64_t t = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
   uint_fast64_t due = atomic_load_explicit(&next, memory_order_relaxed);
   if (!now && (t < due || !atomic_compare_exchange_strong(&next, &due, t + 10000000000ull)))
      return;
   char line[900];
   const uint64_t sum = xfill_stats_line(line, sizeof(line));
   if (atomic_exchange(&last, sum) != sum || now)
      xlog("%s", line);
}

/* ---- XMX_LAYER_DRAWPROF_CMDS_TRACE, XMX_LAYER_MEMSTATS and XMX_LAYER_FILL=cs (the hooks are not handed out
 * otherwise): the buffers and images, their creation parameters for the trace lines, their memory requirements for
 * the summaries, and the buffers a fill can be replaced for ---- */
static VKAPI_ATTR VkResult VKAPI_CALL
x_CreateBuffer(VkDevice device, const VkBufferCreateInfo *ci, const VkAllocationCallbacks *alloc, VkBuffer *out)
{
   struct xdevice *d = dev_of(device);
   const VkResult r = d->CreateBuffer(device, ci, alloc, out);
   if (r == VK_SUCCESS && d->fill)
      fill_buffer(d, *out, ci);
   struct xtrbuf *e = r == VK_SUCCESS && d->dpt ? malloc(sizeof(*e)) : NULL;
   if (e) {
      e->dev = d;
      e->size = ci->size;
      e->usage = ci->usage;
      for (const VkBaseInStructure *s = ci->pNext; s; s = s->pNext)
         if (s->sType == VK_STRUCTURE_TYPE_BUFFER_USAGE_FLAGS_2_CREATE_INFO)
            e->usage = ((const VkBufferUsageFlags2CreateInfo *)(const void *)s)->usage;
      free(xmap_take(&trbufs, HKEY(*out)));   /* a stale entry of a reused handle */
      xmap_put(&trbufs, HKEY(*out), e);
   }
   if (r == VK_SUCCESS && d->ms) {
      VkMemoryDedicatedRequirements dr = { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS };
      VkMemoryRequirements2 mr = { VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, &dr };
      const VkBufferMemoryRequirementsInfo2 ri = { VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2, NULL, *out };
      d->GetBufferMemoryRequirements2(device, &ri, &mr);
      xms_buffer(d, *out, ci, &mr.memoryRequirements,
                 dr.requiresDedicatedAllocation ? 2 : dr.prefersDedicatedAllocation ? 1 : 0);
   }
   return r;
}

static VKAPI_ATTR void VKAPI_CALL
x_DestroyBuffer(VkDevice device, VkBuffer b, const VkAllocationCallbacks *alloc)
{
   struct xdevice *d = dev_of(device);
   if (b && d->dpt)
      free(xmap_take(&trbufs, HKEY(b)));
   if (b && d->ms)
      xms_buffer_gone(b);
   if (b && d->fill)
      free(xmap_take(&fill_bufs, HKEY(b)));
   d->DestroyBuffer(device, b, alloc);
}

static VKAPI_ATTR VkResult VKAPI_CALL
x_CreateImage(VkDevice device, const VkImageCreateInfo *ci, const VkAllocationCallbacks *alloc, VkImage *out)
{
   struct xdevice *d = dev_of(device);
   const VkResult r = d->CreateImage(device, ci, alloc, out);
   struct xtrimg *e = r == VK_SUCCESS && d->dpt ? malloc(sizeof(*e)) : NULL;
   if (e) {
      *e = (struct xtrimg){ d, ci->format, ci->extent, ci->mipLevels, ci->arrayLayers, ci->samples, ci->usage };
      free(xmap_take(&trimgs, HKEY(*out)));   /* a stale entry of a reused handle */
      xmap_put(&trimgs, HKEY(*out), e);
   }
   if (r == VK_SUCCESS && d->ms) {
      /* (a disjoint image has requirements per plane: not asked) */
      VkMemoryDedicatedRequirements dr = { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS };
      VkMemoryRequirements2 mr = { VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, &dr };
      const bool q = !(ci->flags & VK_IMAGE_CREATE_DISJOINT_BIT);
      if (q) {
         const VkImageMemoryRequirementsInfo2 ri = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2, NULL, *out };
         d->GetImageMemoryRequirements2(device, &ri, &mr);
      }
      xms_image(d, *out, ci, q ? &mr.memoryRequirements : NULL,
                dr.requiresDedicatedAllocation ? 2 : dr.prefersDedicatedAllocation ? 1 : 0);
   }
   return r;
}

static VKAPI_ATTR void VKAPI_CALL
x_DestroyImage(VkDevice device, VkImage im, const VkAllocationCallbacks *alloc)
{
   struct xdevice *d = dev_of(device);
   if (im && d->dpt)
      free(xmap_take(&trimgs, HKEY(im)));
   if (im && d->ms)
      xms_image_gone(im);
   d->DestroyImage(device, im, alloc);
}

/* ---- XMX_LAYER_MEMSTATS: allocations and bindings (memstats.c; the hooks are not handed out otherwise) ---- */
static VKAPI_ATTR VkResult VKAPI_CALL
x_AllocateMemory(VkDevice device, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *alloc,
                 VkDeviceMemory *out)
{
   struct xdevice *d = dev_of(device);
   const VkResult r = d->AllocateMemory(device, ai, alloc, out);
   if (r == VK_SUCCESS && d->ms)
      xms_alloc(d, *out, ai);
   return r;
}

static VKAPI_ATTR void VKAPI_CALL
x_FreeMemory(VkDevice device, VkDeviceMemory mem, const VkAllocationCallbacks *alloc)
{
   struct xdevice *d = dev_of(device);
   if (mem && d->ms)
      xms_free(mem);
   d->FreeMemory(device, mem, alloc);
}

static VKAPI_ATTR VkResult VKAPI_CALL
x_BindImageMemory(VkDevice device, VkImage im, VkDeviceMemory mem, VkDeviceSize off)
{
   struct xdevice *d = dev_of(device);
   const VkResult r = d->BindImageMemory(device, im, mem, off);
   if (r == VK_SUCCESS && d->ms)
      xms_bind_image(im, mem, off);
   return r;
}

/* (a swap chain image's binding has no memory: skipped) */
static VKAPI_ATTR VkResult VKAPI_CALL
x_BindImageMemory2(VkDevice device, uint32_t n, const VkBindImageMemoryInfo *bi)
{
   struct xdevice *d = dev_of(device);
   const VkResult r = d->BindImageMemory2(device, n, bi);
   for (uint32_t i = 0; r == VK_SUCCESS && d->ms && i < n; i++)
      if (bi[i].memory)
         xms_bind_image(bi[i].image, bi[i].memory, bi[i].memoryOffset);
   return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL
x_BindBufferMemory(VkDevice device, VkBuffer b, VkDeviceMemory mem, VkDeviceSize off)
{
   struct xdevice *d = dev_of(device);
   const VkResult r = d->BindBufferMemory(device, b, mem, off);
   if (r == VK_SUCCESS && d->ms)
      xms_bind_buffer(b, mem, off);
   return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL
x_BindBufferMemory2(VkDevice device, uint32_t n, const VkBindBufferMemoryInfo *bi)
{
   struct xdevice *d = dev_of(device);
   const VkResult r = d->BindBufferMemory2(device, n, bi);
   for (uint32_t i = 0; r == VK_SUCCESS && d->ms && i < n; i++)
      xms_bind_buffer(bi[i].buffer, bi[i].memory, bi[i].memoryOffset);
   return r;
}

/* x_<function>(params): the call (args) bracketed as the pseudo pipeline of XDP_C_<type>; trace: its trace line
 * (DPC_FN: none), written after the pair's first time stamp */
#define DP_CMD_T(type, call, trace)                    \
   struct xcmd *c = cmd_of(cb);                        \
   struct xdevice *d = c ? c->dev : dev_of(cb);        \
   const bool dt = dpc_before(c, XDP_C_##type);        \
   if (c && d->dpt)                                    \
      trace;                                           \
   d->call;                                            \
   if (dt)                                             \
      dp_after(c);
#define DPC_FN_T(n, type, params, args, trace) \
   static VKAPI_ATTR void VKAPI_CALL x_##n params { DP_CMD_T(type, n args, trace) }
#define DPC_FN(n, type, params, args) DPC_FN_T(n, type, params, args, (void)0)

DPC_FN(CmdPipelineBarrier, PIPELINE_BARRIER,
       (VkCommandBuffer cb, VkPipelineStageFlags src, VkPipelineStageFlags dst, VkDependencyFlags f, uint32_t nm,
        const VkMemoryBarrier *m, uint32_t nb, const VkBufferMemoryBarrier *b, uint32_t ni,
        const VkImageMemoryBarrier *im),
       (cb, src, dst, f, nm, m, nb, b, ni, im))
DPC_FN(CmdPipelineBarrier2, PIPELINE_BARRIER2, (VkCommandBuffer cb, const VkDependencyInfo *di), (cb, di))
DPC_FN(CmdClearAttachments, CLEAR_ATTACHMENTS,
       (VkCommandBuffer cb, uint32_t na, const VkClearAttachment *a, uint32_t nr, const VkClearRect *r),
       (cb, na, a, nr, r))
DPC_FN(CmdClearColorImage, CLEAR_COLOR_IMAGE,
       (VkCommandBuffer cb, VkImage im, VkImageLayout l, const VkClearColorValue *v, uint32_t nr,
        const VkImageSubresourceRange *r),
       (cb, im, l, v, nr, r))
DPC_FN(CmdClearDepthStencilImage, CLEAR_DEPTH_STENCIL_IMAGE,
       (VkCommandBuffer cb, VkImage im, VkImageLayout l, const VkClearDepthStencilValue *v, uint32_t nr,
        const VkImageSubresourceRange *r),
       (cb, im, l, v, nr, r))
DPC_FN_T(CmdCopyBuffer, COPY_BUFFER,
         (VkCommandBuffer cb, VkBuffer s, VkBuffer t, uint32_t nr, const VkBufferCopy *r), (cb, s, t, nr, r),
         dpt_copy_buffer(c, dt, XDP_C_COPY_BUFFER, s, t, nr, r, NULL))
DPC_FN_T(CmdCopyBuffer2, COPY_BUFFER2, (VkCommandBuffer cb, const VkCopyBufferInfo2 *i), (cb, i),
         dpt_copy_buffer(c, dt, XDP_C_COPY_BUFFER2, i->srcBuffer, i->dstBuffer, i->regionCount, NULL, i->pRegions))
DPC_FN_T(CmdCopyImage, COPY_IMAGE,
         (VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage t, VkImageLayout tl, uint32_t nr,
          const VkImageCopy *r),
         (cb, s, sl, t, tl, nr, r), dpt_copy_image(c, dt, XDP_C_COPY_IMAGE, s, sl, t, tl, nr, r, NULL))
DPC_FN_T(CmdCopyImage2, COPY_IMAGE2, (VkCommandBuffer cb, const VkCopyImageInfo2 *i), (cb, i),
         dpt_copy_image(c, dt, XDP_C_COPY_IMAGE2, i->srcImage, i->srcImageLayout, i->dstImage, i->dstImageLayout,
                        i->regionCount, NULL, i->pRegions))
DPC_FN_T(CmdCopyBufferToImage, COPY_BUFFER_TO_IMAGE,
         (VkCommandBuffer cb, VkBuffer s, VkImage t, VkImageLayout tl, uint32_t nr, const VkBufferImageCopy *r),
         (cb, s, t, tl, nr, r), dpt_buffer_image(c, dt, XDP_C_COPY_BUFFER_TO_IMAGE, true, s, t, tl, nr, r, NULL))
DPC_FN_T(CmdCopyBufferToImage2, COPY_BUFFER_TO_IMAGE2, (VkCommandBuffer cb, const VkCopyBufferToImageInfo2 *i),
         (cb, i),
         dpt_buffer_image(c, dt, XDP_C_COPY_BUFFER_TO_IMAGE2, true, i->srcBuffer, i->dstImage, i->dstImageLayout,
                          i->regionCount, NULL, i->pRegions))
DPC_FN_T(CmdCopyImageToBuffer, COPY_IMAGE_TO_BUFFER,
         (VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkBuffer t, uint32_t nr, const VkBufferImageCopy *r),
         (cb, s, sl, t, nr, r), dpt_buffer_image(c, dt, XDP_C_COPY_IMAGE_TO_BUFFER, false, t, s, sl, nr, r, NULL))
DPC_FN_T(CmdCopyImageToBuffer2, COPY_IMAGE_TO_BUFFER2, (VkCommandBuffer cb, const VkCopyImageToBufferInfo2 *i),
         (cb, i),
         dpt_buffer_image(c, dt, XDP_C_COPY_IMAGE_TO_BUFFER2, false, i->dstBuffer, i->srcImage, i->srcImageLayout,
                          i->regionCount, NULL, i->pRegions))
DPC_FN_T(CmdBlitImage, BLIT_IMAGE,
         (VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage t, VkImageLayout tl, uint32_t nr,
          const VkImageBlit *r, VkFilter f),
         (cb, s, sl, t, tl, nr, r, f), dpt_blit(c, dt, XDP_C_BLIT_IMAGE, s, sl, t, tl, nr, r, NULL, f))
DPC_FN_T(CmdBlitImage2, BLIT_IMAGE2, (VkCommandBuffer cb, const VkBlitImageInfo2 *i), (cb, i),
         dpt_blit(c, dt, XDP_C_BLIT_IMAGE2, i->srcImage, i->srcImageLayout, i->dstImage, i->dstImageLayout,
                  i->regionCount, NULL, i->pRegions, i->filter))
DPC_FN(CmdResolveImage, RESOLVE_IMAGE,
       (VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage t, VkImageLayout tl, uint32_t nr,
        const VkImageResolve *r),
       (cb, s, sl, t, tl, nr, r))
DPC_FN(CmdResolveImage2, RESOLVE_IMAGE2, (VkCommandBuffer cb, const VkResolveImageInfo2 *i), (cb, i))
/* XMX_LAYER_FILL=cs: a fill the layer records as a dispatch (fill_check, fill_emit) is still timed and traced as the
 * vkCmdFillBuffer it stands for: the pair is around everything the layer records for it */
static VKAPI_ATTR void VKAPI_CALL
x_CmdFillBuffer(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, VkDeviceSize size, uint32_t v)
{
   struct xcmd *c = cmd_of(cb);
   struct xdevice *d = c ? c->dev : dev_of(cb);
   struct xfill_plan pl;
   VkDeviceAddress addr = 0;
   const bool cs = c && d->fill && fill_check(d, c, b, off, size, &pl, &addr);
   const bool dt = dpc_before(c, XDP_C_FILL_BUFFER);
   if (c && d->dpt)
      dpt_fill(c, dt, b, off, size, v, cs);
   if (cs)
      fill_emit(d, c, cb, &pl, addr, v);
   else
      d->CmdFillBuffer(cb, b, off, size, v);
   if (dt)
      dp_after(c);
}
DPC_FN_T(CmdUpdateBuffer, UPDATE_BUFFER,
         (VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, VkDeviceSize size, const void *p), (cb, b, off, size, p),
         dpt_update(c, dt, b, off, size))
DPC_FN(CmdCopyQueryPoolResults, COPY_QUERY_POOL_RESULTS,
       (VkCommandBuffer cb, VkQueryPool qp, uint32_t first, uint32_t nq, VkBuffer b, VkDeviceSize off,
        VkDeviceSize stride, VkQueryResultFlags f),
       (cb, qp, first, nq, b, off, stride, f))
DPC_FN(CmdResetQueryPool, RESET_QUERY_POOL, (VkCommandBuffer cb, VkQueryPool qp, uint32_t first, uint32_t nq),
       (cb, qp, first, nq))
/* (XMX_LAYER_FILL=cs: the pipeline statistics queries that count compute shader invocations, fill_query) */
static VKAPI_ATTR void VKAPI_CALL
x_CmdBeginQuery(VkCommandBuffer cb, VkQueryPool qp, uint32_t q, VkQueryControlFlags f)
{
   DP_CMD_T(BEGIN_QUERY, CmdBeginQuery(cb, qp, q, f), (void)0)
   fill_query(c, qp, 1);
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdEndQuery(VkCommandBuffer cb, VkQueryPool qp, uint32_t q)
{
   DP_CMD_T(END_QUERY, CmdEndQuery(cb, qp, q), (void)0)
   fill_query(c, qp, -1);
}

/* XMX_LAYER_FILL=cs only (the hooks are not handed out otherwise): the same queries begun and ended with an index, and
 * the pools they come from */
static VKAPI_ATTR void VKAPI_CALL
x_CmdBeginQueryIndexedEXT(VkCommandBuffer cb, VkQueryPool qp, uint32_t q, VkQueryControlFlags f, uint32_t index)
{
   struct xcmd *c = cmd_of(cb);
   (c ? c->dev : dev_of(cb))->CmdBeginQueryIndexedEXT(cb, qp, q, f, index);
   fill_query(c, qp, 1);
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdEndQueryIndexedEXT(VkCommandBuffer cb, VkQueryPool qp, uint32_t q, uint32_t index)
{
   struct xcmd *c = cmd_of(cb);
   (c ? c->dev : dev_of(cb))->CmdEndQueryIndexedEXT(cb, qp, q, index);
   fill_query(c, qp, -1);
}

static VKAPI_ATTR VkResult VKAPI_CALL
x_CreateQueryPool(VkDevice device, const VkQueryPoolCreateInfo *ci, const VkAllocationCallbacks *alloc,
                  VkQueryPool *out)
{
   struct xdevice *d = dev_of(device);
   const VkResult r = d->CreateQueryPool(device, ci, alloc, out);
   if (r == VK_SUCCESS && d->fill) {
      if (xmap_take(&fill_qpools, HKEY(*out)))   /* a stale entry of a reused handle */
         atomic_fetch_sub(&fill_statpools, 1);
      if (ci->queryType == VK_QUERY_TYPE_PIPELINE_STATISTICS &&
          (ci->pipelineStatistics & VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT)) {
         xmap_put(&fill_qpools, HKEY(*out), d);
         atomic_fetch_add(&fill_statpools, 1);
      }
   }
   return r;
}

static VKAPI_ATTR void VKAPI_CALL
x_DestroyQueryPool(VkDevice device, VkQueryPool qp, const VkAllocationCallbacks *alloc)
{
   struct xdevice *d = dev_of(device);
   if (qp && d->fill && xmap_take(&fill_qpools, HKEY(qp)))
      atomic_fetch_sub(&fill_statpools, 1);
   d->DestroyQueryPool(device, qp, alloc);
}
DPC_FN(CmdWriteTimestamp, WRITE_TIMESTAMP,
       (VkCommandBuffer cb, VkPipelineStageFlagBits st, VkQueryPool qp, uint32_t q), (cb, st, qp, q))
DPC_FN(CmdWriteTimestamp2, WRITE_TIMESTAMP2,
       (VkCommandBuffer cb, VkPipelineStageFlags2 st, VkQueryPool qp, uint32_t q), (cb, st, qp, q))
DPC_FN(CmdSetEvent, SET_EVENT, (VkCommandBuffer cb, VkEvent e, VkPipelineStageFlags st), (cb, e, st))
DPC_FN(CmdSetEvent2, SET_EVENT2, (VkCommandBuffer cb, VkEvent e, const VkDependencyInfo *di), (cb, e, di))
DPC_FN(CmdResetEvent, RESET_EVENT, (VkCommandBuffer cb, VkEvent e, VkPipelineStageFlags st), (cb, e, st))
DPC_FN(CmdResetEvent2, RESET_EVENT2, (VkCommandBuffer cb, VkEvent e, VkPipelineStageFlags2 st), (cb, e, st))
DPC_FN(CmdWaitEvents, WAIT_EVENTS,
       (VkCommandBuffer cb, uint32_t ne, const VkEvent *e, VkPipelineStageFlags src, VkPipelineStageFlags dst,
        uint32_t nm, const VkMemoryBarrier *m, uint32_t nb, const VkBufferMemoryBarrier *b, uint32_t ni,
        const VkImageMemoryBarrier *im),
       (cb, ne, e, src, dst, nm, m, nb, b, ni, im))
DPC_FN(CmdWaitEvents2, WAIT_EVENTS2,
       (VkCommandBuffer cb, uint32_t ne, const VkEvent *e, const VkDependencyInfo *di), (cb, ne, e, di))
/* not inside a render pass instance with secondary command buffer contents only (dnots): no pair there */
static VKAPI_ATTR void VKAPI_CALL
x_CmdExecuteCommands(VkCommandBuffer cb, uint32_t ns, const VkCommandBuffer *s)
{
   DP_CMD_T(EXECUTE_COMMANDS, CmdExecuteCommands(cb, ns, s), (void)0)
   /* XMX_LAYER_FSR=fixed: after it no pipeline is bound and no dynamic state is defined */
   if (c && d->fsr)
      xfsr_on_execute(&c->fsr);
}
/* (XMX_LAYER_FILL=cs: while conditional rendering is active no fill is replaced, fill_decide) */
static VKAPI_ATTR void VKAPI_CALL
x_CmdBeginConditionalRenderingEXT(VkCommandBuffer cb, const VkConditionalRenderingBeginInfoEXT *i)
{
   DP_CMD_T(BEGIN_CONDITIONAL_RENDERING, CmdBeginConditionalRenderingEXT(cb, i), (void)0)
   if (c)
      c->fill_cond = true;
}

/* XMX_LAYER_FILL=cs only (the hook is not handed out otherwise): the same begun with a device address */
static VKAPI_ATTR void VKAPI_CALL
x_CmdBeginConditionalRendering2EXT(VkCommandBuffer cb, const VkConditionalRenderingBeginInfo2EXT *i)
{
   struct xcmd *c = cmd_of(cb);
   (c ? c->dev : dev_of(cb))->CmdBeginConditionalRendering2EXT(cb, i);
   if (c)
      c->fill_cond = true;
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdEndConditionalRenderingEXT(VkCommandBuffer cb)
{
   DP_CMD_T(END_CONDITIONAL_RENDERING, CmdEndConditionalRenderingEXT(cb), (void)0)
   if (c)
      c->fill_cond = false;
}
DPC_FN(CmdBuildAccelerationStructuresKHR, BUILD_ACCELERATION_STRUCTURES,
       (VkCommandBuffer cb, uint32_t ni, const VkAccelerationStructureBuildGeometryInfoKHR *i,
        const VkAccelerationStructureBuildRangeInfoKHR *const *r),
       (cb, ni, i, r))
DPC_FN(CmdCopyAccelerationStructureKHR, COPY_ACCELERATION_STRUCTURE,
       (VkCommandBuffer cb, const VkCopyAccelerationStructureInfoKHR *i), (cb, i))
DPC_FN(CmdWriteAccelerationStructuresPropertiesKHR, WRITE_ACCELERATION_STRUCTURES_PROPERTIES,
       (VkCommandBuffer cb, uint32_t na, const VkAccelerationStructureKHR *as, VkQueryType qt, VkQueryPool qp,
        uint32_t first),
       (cb, na, as, qt, qp, first))
DPC_FN(CmdTraceRaysKHR, TRACE_RAYS,
       (VkCommandBuffer cb, const VkStridedDeviceAddressRegionKHR *rg, const VkStridedDeviceAddressRegionKHR *ms,
        const VkStridedDeviceAddressRegionKHR *ht, const VkStridedDeviceAddressRegionKHR *cl, uint32_t w, uint32_t h,
        uint32_t z),
       (cb, rg, ms, ht, cl, w, h, z))
DPC_FN(CmdTraceRaysIndirectKHR, TRACE_RAYS_INDIRECT,
       (VkCommandBuffer cb, const VkStridedDeviceAddressRegionKHR *rg, const VkStridedDeviceAddressRegionKHR *ms,
        const VkStridedDeviceAddressRegionKHR *ht, const VkStridedDeviceAddressRegionKHR *cl, VkDeviceAddress a),
       (cb, rg, ms, ht, cl, a))
DPC_FN(CmdTraceRaysIndirect2KHR, TRACE_RAYS_INDIRECT2, (VkCommandBuffer cb, VkDeviceAddress a), (cb, a))
DPC_FN(CmdPreprocessGeneratedCommandsEXT, PREPROCESS_GENERATED_COMMANDS,
       (VkCommandBuffer cb, const VkGeneratedCommandsInfoEXT *gi, VkCommandBuffer state), (cb, gi, state))

/* Render pass instances: a command that begins, moves on in or ends one gets its pair only where the state before
 * and after it allows time stamps; nots: none may go after it. With multiview a time stamp would take one query per
 * view; with secondary command buffer contents only, the primary may hold nothing but vkCmdExecuteCommands; between a
 * suspension and the resumption no action command may go. (Multiview of a VkRenderPass is not seen: not tracked.) */
static inline bool
dpc_rp_before(struct xcmd *c, bool nots, unsigned type)
{
   if (c && nots)
      c->dnots = true;
   return dpc_before(c, type);
}

static inline void
dpc_rp_after(struct xcmd *c, bool nots, bool dt)
{
   if (dt)
      dp_after(c);
   if (c)
      c->dnots = nots;
}

/* first time stamp outside, second inside (with the load operations: clears) */
static VKAPI_ATTR void VKAPI_CALL
x_CmdBeginRendering(VkCommandBuffer cb, const VkRenderingInfo *ri)
{
   struct xcmd *c = cmd_of(cb);
   struct xdevice *d = c ? c->dev : dev_of(cb);
   const VkRenderingFlags f = ri->flags;
   const bool nots = ri->viewMask || ((f & VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT) &&
                                      !(f & VK_RENDERING_CONTENTS_INLINE_BIT_KHR));
   /* a resumption: its first time stamp would follow the suspension */
   const bool dt = dpc_rp_before(c, nots || (f & VK_RENDERING_RESUMING_BIT), XDP_C_BEGIN_RENDERING);
   d->CmdBeginRendering(cb, ri);
   dpc_rp_after(c, nots, dt);
   if (c)
      c->drflags = f;
   /* XMX_LAYER_FSR=fixed: a shading rate attachment can change which variant the bound pipeline needs. Where the
    * contents are secondary command buffers only, nothing may be bound here (and nothing is drawn with it). */
   if (c && d->fsr) {
      bool att = false;
      for (const VkBaseInStructure *s = ri->pNext; s; s = s->pNext)
         if (s->sType == VK_STRUCTURE_TYPE_RENDERING_FRAGMENT_SHADING_RATE_ATTACHMENT_INFO_KHR)
            att = ((const VkRenderingFragmentShadingRateAttachmentInfoKHR *)s)->imageView != VK_NULL_HANDLE;
      fsr_bound(c);
      fsr_act(d, c, cb,
              xfsr_on_rendering(&c->fsr, att,
                                (f & VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT) &&
                                   !(f & VK_RENDERING_CONTENTS_INLINE_BIT_KHR),
                                d->fsr_strict));
   }
}

/* first time stamp inside, second outside (with the store operations and resolves); a suspension: no second */
static inline bool
dpc_end_rendering_before(struct xcmd *c, unsigned type)
{
   return dpc_rp_before(c, c && (c->drflags & VK_RENDERING_SUSPENDING_BIT), type);
}

static inline void
dpc_end_rendering_after(struct xcmd *c, bool dt)
{
   dpc_rp_after(c, c && (c->drflags & VK_RENDERING_SUSPENDING_BIT), dt);
   if (c)
      c->drflags = 0;
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdEndRendering(VkCommandBuffer cb)
{
   struct xcmd *c = cmd_of(cb);
   struct xdevice *d = c ? c->dev : dev_of(cb);
   const bool dt = dpc_end_rendering_before(c, XDP_C_END_RENDERING);
   d->CmdEndRendering(cb);
   dpc_end_rendering_after(c, dt);
   if (c && d->fsr)
      xfsr_on_end_rendering(&c->fsr);
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdEndRendering2KHR(VkCommandBuffer cb, const VkRenderingEndInfoKHR *ei)
{
   struct xcmd *c = cmd_of(cb);
   struct xdevice *d = c ? c->dev : dev_of(cb);
   const bool dt = dpc_end_rendering_before(c, XDP_C_END_RENDERING2);
   d->CmdEndRendering2KHR(cb, ei);
   dpc_end_rendering_after(c, dt);
   if (c && d->fsr)
      xfsr_on_end_rendering(&c->fsr);
}

/* XMX_LAYER_FSR=fixed (the hook is not handed out otherwise): the application's shading rate state. It is kept, and
 * reaches the driver only while a pipeline with the dynamic rate is bound there (fsr.h, fsr.c). */
static VKAPI_ATTR void VKAPI_CALL
x_CmdSetFragmentShadingRateKHR(VkCommandBuffer cb, const VkExtent2D *size,
                               const VkFragmentShadingRateCombinerOpKHR ops[2])
{
   struct xcmd *c = cmd_of(cb);
   struct xdevice *d = c ? c->dev : dev_of(cb);
   if (!c || !d->fsr) {
      d->CmdSetFragmentShadingRateKHR(cb, size, ops);
      return;
   }
   c->fsr_n[XFSR_C_SET]++;
   if (size->width != 1 || size->height != 1 || ops[0] != VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR ||
       ops[1] != VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR)
      c->fsr_n[XFSR_C_SET_OTHER]++;
   fsr_bound(c);
   fsr_act(d, c, cb, xfsr_on_set(&c->fsr, *size, ops, d->fsr_strict));
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdBeginRenderPass(VkCommandBuffer cb, const VkRenderPassBeginInfo *bi, VkSubpassContents sc)
{
   struct xcmd *c = cmd_of(cb);
   struct xdevice *d = c ? c->dev : dev_of(cb);
   const bool nots = sc == VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS;
   const bool dt = dpc_rp_before(c, nots, XDP_C_BEGIN_RENDER_PASS);
   d->CmdBeginRenderPass(cb, bi, sc);
   dpc_rp_after(c, nots, dt);
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdBeginRenderPass2(VkCommandBuffer cb, const VkRenderPassBeginInfo *bi, const VkSubpassBeginInfo *sbi)
{
   struct xcmd *c = cmd_of(cb);
   struct xdevice *d = c ? c->dev : dev_of(cb);
   const bool nots = sbi->contents == VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS;
   const bool dt = dpc_rp_before(c, nots, XDP_C_BEGIN_RENDER_PASS2);
   d->CmdBeginRenderPass2(cb, bi, sbi);
   dpc_rp_after(c, nots, dt);
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdNextSubpass(VkCommandBuffer cb, VkSubpassContents sc)
{
   struct xcmd *c = cmd_of(cb);
   struct xdevice *d = c ? c->dev : dev_of(cb);
   const bool nots = sc == VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS;
   const bool dt = dpc_rp_before(c, nots, XDP_C_NEXT_SUBPASS);
   d->CmdNextSubpass(cb, sc);
   dpc_rp_after(c, nots, dt);
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdNextSubpass2(VkCommandBuffer cb, const VkSubpassBeginInfo *sbi, const VkSubpassEndInfo *sei)
{
   struct xcmd *c = cmd_of(cb);
   struct xdevice *d = c ? c->dev : dev_of(cb);
   const bool nots = sbi->contents == VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS;
   const bool dt = dpc_rp_before(c, nots, XDP_C_NEXT_SUBPASS2);
   d->CmdNextSubpass2(cb, sbi, sei);
   dpc_rp_after(c, nots, dt);
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdEndRenderPass(VkCommandBuffer cb)
{
   struct xcmd *c = cmd_of(cb);
   struct xdevice *d = c ? c->dev : dev_of(cb);
   const bool dt = dpc_rp_before(c, false, XDP_C_END_RENDER_PASS);
   d->CmdEndRenderPass(cb);
   dpc_rp_after(c, false, dt);
}

static VKAPI_ATTR void VKAPI_CALL
x_CmdEndRenderPass2(VkCommandBuffer cb, const VkSubpassEndInfo *sei)
{
   struct xcmd *c = cmd_of(cb);
   struct xdevice *d = c ? c->dev : dev_of(cb);
   const bool dt = dpc_rp_before(c, false, XDP_C_END_RENDER_PASS2);
   d->CmdEndRenderPass2(cb, sei);
   dpc_rp_after(c, false, dt);
}

/* ---- XMX_LAYER_SUBMIT_BARRIER=drop (submit.h): every command buffer command watched, and the submissions ----
 * None of these functions is handed out unless the switch says drop and the application is vkd3d-proton
 * (sub_proc, sub_instance_proc). */

/* What the layer hands out for command i of xsub_cmds without this mode: its own hook where it has one (the
 * dispatches, the profiling tools, XMX_LAYER_FSR, XMX_LAYER_FILL), else the next layer's function. Set when the
 * device is created (sub_setup), for every device a watcher can be called for. */
static inline __attribute__((always_inline)) PFN_vkVoidFunction
sub_next(VkCommandBuffer cb, unsigned i)
{
   /* (dev_of's first case here, so that a watcher is a few loads and a jump: a game has one device) */
   struct xdevice *d = atomic_load_explicit(&last_dev, memory_order_acquire);
   if (__builtin_expect(!d || d->key != DKEY(cb), 0))
      d = dev_of(cb);
   return d->sub_next[i];
}

/* A watcher's part (tools/gen_submit_cmds.py): while some command buffer is recorded that may become a barrier
 * command buffer, tell the command's own command buffer about it. */
#define XSUB_WATCH(cb)                                    \
   if (__builtin_expect(atomic_load(&sub_open) != 0, 0)) \
      sub_touch(cb)
#define XSUB_WATCH_BARRIER2(cb, di)                       \
   if (__builtin_expect(atomic_load(&sub_open) != 0, 0)) \
      sub_barrier(cb, xsub_full_barrier2(di))
#define XSUB_WATCH_BARRIER(cb, src, dst, flags, nm, m, nb, ni) \
   if (__builtin_expect(atomic_load(&sub_open) != 0, 0))      \
      sub_barrier(cb, xsub_full_barrier(src, dst, flags, nm, m, nb, ni))
#include "submit_cmds.inc"

/* the watcher of a command name, NULL for a name that is not in the Vulkan headers the layer was built with */
static const struct xsub_cmd *
sub_find(const char *name)
{
   unsigned lo = 0, hi = XSUB_NCMDS;
   while (lo < hi) {
      const unsigned mid = (lo + hi) / 2;
      const int c = strcmp(name, xsub_cmds[mid].name);
      if (!c)
         return &xsub_cmds[mid];
      if (c < 0)
         hi = mid;
      else
         lo = mid + 1;
   }
   return NULL;
}

/* A call of vkQueueSubmit2 / vkQueueSubmit2KHR (sub_submit2) or vkQueueSubmit (sub_submit) without the barrier
 * command buffers at its end (xsub_trim2, xsub_trim), everything else as it came: the other command buffers, the
 * waits and signals, the fence, the pNext chains, a submit info left without command buffers. next: what the layer
 * hands out for that command without this mode (XMX_LAYER_PACE's wrapper, which takes its queue lock around the
 * driver's call, else the next layer's function). The copy of the submit infos is on the stack; nothing is locked
 * or allocated. */
static inline VkResult
sub_submit2(struct xdevice *d, PFN_vkQueueSubmit2 next, VkQueue queue, uint32_t n, const VkSubmitInfo2 *si,
            VkFence fence)
{
   if (!d->sub)
      return next(queue, n, si, fence);
   atomic_fetch_add_explicit(&xsub_stats.calls, 1, memory_order_relaxed);
   atomic_fetch_add_explicit(&xsub_stats.infos, n, memory_order_relaxed);
   if (!n || !atomic_load(&d->sub_nmarked))
      return next(queue, n, si, fence);
   VkSubmitInfo2 cut[XSUB_MAX_INFOS];
   uint32_t kept = 0;
   const uint32_t dropped = xsub_trim2(n, si, cut, sub_marked, d, &kept);
   if (kept)
      atomic_fetch_add_explicit(&xsub_stats.kept, kept, memory_order_relaxed);
   if (!dropped)
      return next(queue, n, si, fence);
   atomic_fetch_add_explicit(&xsub_stats.dropped, dropped, memory_order_relaxed);
   return next(queue, n, cut, fence);
}

static VKAPI_ATTR VkResult VKAPI_CALL
x_QueueSubmit2(VkQueue queue, uint32_t n, const VkSubmitInfo2 *si, VkFence fence)
{
   struct xdevice *d = dev_of(queue);
   return sub_submit2(d, d->sub_QueueSubmit2, queue, n, si, fence);
}

static VKAPI_ATTR VkResult VKAPI_CALL
x_QueueSubmit2KHR(VkQueue queue, uint32_t n, const VkSubmitInfo2 *si, VkFence fence)
{
   struct xdevice *d = dev_of(queue);
   return sub_submit2(d, d->sub_QueueSubmit2KHR, queue, n, si, fence);
}

static VKAPI_ATTR VkResult VKAPI_CALL
x_QueueSubmit(VkQueue queue, uint32_t n, const VkSubmitInfo *si, VkFence fence)
{
   struct xdevice *d = dev_of(queue);
   if (!d->sub)
      return d->sub_QueueSubmit(queue, n, si, fence);
   atomic_fetch_add_explicit(&xsub_stats.calls, 1, memory_order_relaxed);
   atomic_fetch_add_explicit(&xsub_stats.infos, n, memory_order_relaxed);
   if (!n || !atomic_load(&d->sub_nmarked))
      return d->sub_QueueSubmit(queue, n, si, fence);
   VkSubmitInfo cut[XSUB_MAX_INFOS];
   uint32_t kept = 0;
   const uint32_t dropped = xsub_trim(n, si, cut, sub_marked, d, &kept);
   if (kept)
      atomic_fetch_add_explicit(&xsub_stats.kept, kept, memory_order_relaxed);
   if (!dropped)
      return d->sub_QueueSubmit(queue, n, si, fence);
   atomic_fetch_add_explicit(&xsub_stats.dropped, dropped, memory_order_relaxed);
   return d->sub_QueueSubmit(queue, n, cut, fence);
}

/* the counters into the log: every 10 s while they change (at a present), and when a device is destroyed */
static void
sub_log_stats(bool now)
{
   static atomic_uint_fast64_t next, last;
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC_COARSE, &ts);
   const uint64_t t = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
   uint_fast64_t due = atomic_load_explicit(&next, memory_order_relaxed);
   if (!now && (t < due || !atomic_compare_exchange_strong(&next, &due, t + 10000000000ull)))
      return;
   char line[700];
   const uint64_t sum = xsub_stats_line(line, sizeof(line));
   if (atomic_exchange(&last, sum) != sum || now)
      xlog("%s", line);
}

static VKAPI_ATTR VkResult VKAPI_CALL
x_QueuePresentKHR(VkQueue queue, const VkPresentInfoKHR *pi)
{
   struct xdevice *d = dev_of(queue);
   if (d->prof)
      xprof_present(xlog);
   if (d->dp)
      xdp_present(xlog);
   if (d->ms)
      xms_tick();
   if (d->fsr)
      fsr_log_stats(false);
   if (d->fill)
      fill_log_stats(false);
   if (d->sub)
      sub_log_stats(false);
   if (d->pace)
      return xpace_present(d->pace, queue, pi);
   return d->QueuePresentKHR(queue, pi);
}

/* ---- device ---- */
/* the per-handle entries of a device: their handles are reused once it is gone (each struct starts with its device) */
static int of_dev(void *v, void *u) { return *(struct xdevice **)v == u; }
static void free_entry(void *v, void *u) { (void)u; free(v); }
static void free_kernel(void *v, void *u) { (void)u; atomic_fetch_sub(&replaced_count, 1); free(v); }
static void keep_entry(void *v, void *u) { (void)v; (void)u; }   /* xdp_pipe: stays in the report list */
struct pool_purge { struct xdevice *dev; struct xcmdpool *list; };
static int pool_of_dev(void *v, void *u) { return ((struct xcmdpool *)v)->dev == ((struct pool_purge *)u)->dev; }
static void
pool_collect(void *v, void *u)
{
   struct xcmdpool *cp = v;
   struct pool_purge *pp = u;
   cp->next = pp->list;
   pp->list = cp;
}

/* XMX_LAYER_FSR=fixed: what the application left of a device: the entries of its pipelines with their dynamic
 * variants (collected under the map's lock, released outside it), the kept code of its modules, layouts and
 * libraries whose destruction was waiting, and the notes of those made with allocation callbacks */
struct fsr_purge { struct xdevice *dev; void **v; unsigned n, cap; };
/* XMX_LAYER_FILL=cs: the device's query pools of fill_qpools (their value is the device) */
static int fill_pool_of_dev(void *v, void *u) { return v == u; }
static void fill_pool_gone(void *v, void *u) { (void)v; (void)u; atomic_fetch_sub(&fill_statpools, 1); }
static int fsr_of_dev(void *v, void *u) { return *(struct xdevice **)v == ((struct fsr_purge *)u)->dev; }
static int fsr_is_dev(void *v, void *u) { return v == (void *)((struct fsr_purge *)u)->dev; }
static void fsr_nothing(void *v, void *u) { (void)v; (void)u; }
static void
fsr_collect(void *v, void *u)
{
   struct fsr_purge *pp = u;
   if (pp->n == pp->cap) {
      void **nv = realloc(pp->v, (pp->cap ? pp->cap * 2 : 64) * sizeof(*nv));
      if (!nv)
         return;   /* leaked */
      pp->v = nv;
      pp->cap = pp->cap ? pp->cap * 2 : 64;
   }
   pp->v[pp->n++] = v;
}

static void
fsr_device_gone(struct xdevice *d)
{
   struct fsr_purge pp = { d, NULL, 0, 0 };
   fsr_log_stats(true);
   xlmap_take_if(&fsr_pipes, fsr_of_dev, fsr_collect, &pp);
   atomic_fetch_add(&fsr_gone, 1);
   for (unsigned i = 0; i < pp.n; i++)
      fsr_pipe_unref(d, pp.v[i]);
   pp.n = 0;
   xmap_take_if(&fsr_mods, fsr_of_dev, fsr_collect, &pp);
   for (unsigned i = 0; i < pp.n; i++) {
      fsr_code_put(((struct xfsr_mod *)pp.v[i])->code);
      free(pp.v[i]);
   }
   /* held for entries that are still there (linked from a library the application did not destroy): libraries
    * before layouts */
   struct xmap *const held[2] = { &fsr_libs, &fsr_layouts };
   for (unsigned m = 0; m < 2; m++) {
      pp.n = 0;
      xmap_take_if(held[m], fsr_of_dev, fsr_collect, &pp);
      for (unsigned i = 0; i < pp.n; i++) {
         struct xfsr_held *r = pp.v[i];
         if (r->gone && r->map == &fsr_libs)
            d->DestroyPipeline(d->handle, (VkPipeline)r->key, NULL);
         else if (r->gone)
            d->DestroyPipelineLayout(d->handle, (VkPipelineLayout)r->key, NULL);
         free(r);
      }
   }
   xmap_take_if(&fsr_cb_layouts, fsr_is_dev, fsr_nothing, &pp);
   xmap_take_if(&fsr_cb_libs, fsr_is_dev, fsr_nothing, &pp);
   free(pp.v);
}

static VKAPI_ATTR void VKAPI_CALL
x_DestroyDevice(VkDevice device, const VkAllocationCallbacks *alloc)
{
   struct xdevice *d = xmap_take(&devices, DKEY(device));
   if (!d)
      return;
   if (d->prof)
      xprof_final(xlog);
   if (d->ms)
      xms_device_gone(d);
   xpace_destroy(d->pace);
   struct xdevice *cached = d;
   atomic_compare_exchange_strong(&last_dev, &cached, NULL);
   PFN_vkDestroyDevice destroy = d->DestroyDevice;
   xmap_take_if(&modules, of_dev, free_entry, d);
   xmap_take_if(&set_layouts, of_dev, free_entry, d);
   xmap_take_if(&pipe_layouts, of_dev, free_entry, d);
   xmap_take_if(&pipelines, of_dev, free_kernel, d);
   if (d->dp)
      xmap_take_if(&dpipes, of_dev, keep_entry, d);
   if (d->dpt) {
      xmap_take_if(&trbufs, of_dev, free_entry, d);
      xmap_take_if(&trimgs, of_dev, free_entry, d);
   }
   atomic_fetch_add(&pipe_epoch, 1);
   /* command pools: collected under the map's lock, their descriptor pools destroyed outside it */
   struct pool_purge pp = { d, NULL };
   xmap_take_if(&cmdpools, pool_of_dev, pool_collect, &pp);
   for (struct xcmdpool *cp = pp.list, *n; cp; cp = n) {
      n = cp->next;
      cmdpool_free(cp);
   }
   if (d->fsr)
      fsr_device_gone(d);   /* after the command buffers: their counts are in the last line of the log */
   if (d->fill) {
      /* XMX_LAYER_FILL=cs: the last counts, the device's buffers and query pools, the fill pipeline */
      fill_log_stats(true);
      xmap_take_if(&fill_bufs, of_dev, free_entry, d);
      xmap_take_if(&fill_qpools, fill_pool_of_dev, fill_pool_gone, d);
      d->DestroyPipeline(device, d->fill_pipe, NULL);
      d->DestroyPipelineLayout(device, d->fill_layout, NULL);
   }
   if (d->sub)
      sub_log_stats(true);   /* XMX_LAYER_SUBMIT_BARRIER=drop: the last counts */
   xhl_destroy(d->heaplog);
   d->heaplog = NULL;
   free(d->heap_data);
   if (d->smp_buf) {
      d->DestroyBuffer(device, d->smp_buf, NULL);
      d->FreeMemory(device, d->smp_mem, NULL);
   }
   if (d->default_sampler)
      d->DestroySampler(device, d->default_sampler, NULL);
   for (struct xtemplate *t = d->templates, *n; t; t = n) {
      n = t->next;
      free(t->data);
      free(t);
   }
   for (struct xlayer_set *l = d->lsets, *n; l; l = n) {
      n = l->next;
      d->DestroyDescriptorSetLayout(device, l->layout, NULL);
      free(l);
   }
   free(d);
   destroy(device, alloc);
}

static bool
has_ext(const VkDeviceCreateInfo *ci, const char *name)
{
   for (uint32_t i = 0; i < ci->enabledExtensionCount; i++)
      if (!strcmp(ci->ppEnabledExtensionNames[i], name))
         return true;
   return false;
}

static bool
phys_has_ext(struct xinstance *in, VkPhysicalDevice phys, const char *name)
{
   uint32_t n = 0;
   in->EnumerateDeviceExtensionProperties(phys, NULL, &n, NULL);
   VkExtensionProperties *p = calloc(n ? n : 1, sizeof(*p));
   in->EnumerateDeviceExtensionProperties(phys, NULL, &n, p);
   bool r = false;
   for (uint32_t i = 0; i < n && !r; i++)
      r = !strcmp(p[i].extensionName, name);
   free(p);
   return r;
}

/* a layer built without the developer tools (the default, tools.h) ignores their variables: one line in the log that
 * names the ones that are set, the first time a device is created with one of them set */
static void
tools_hint(void)
{
   static const char *const vars[] = {
      "XMX_LAYER_PROF", "XMX_LAYER_PROF_SEC", "XMX_LAYER_FORCE_GRF", "XMX_LAYER_DRAWPROF",
      "XMX_LAYER_DRAWPROF_CMDS", "XMX_LAYER_DRAWPROF_CMDS_TRACE", "XMX_LAYER_DRAWPROF_SPV", "XMX_LAYER_DRAWPROF_TRACE",
      "XMX_LAYER_MEMSTATS", "XMX_LAYER_HEAP_LOG", "XMX_LAYER_HEAP_LOG_N", "XMX_LAYER_HEAP_LOG_DESC",
      "XMX_LAYER_HEAP_DUMP",
   };
   static atomic_flag said = ATOMIC_FLAG_INIT;
   if (XMX_LAYER_TOOLS)
      return;
   char set[512] = "";   /* all 13 names and their separators are 289 characters */
   for (size_t i = 0; i < sizeof(vars) / sizeof(vars[0]); i++) {
      const char *e = getenv(vars[i]);
      if (e && *e && strcmp(e, "0"))
         snprintf(set + strlen(set), sizeof(set) - strlen(set), "%s%s", set[0] ? ", " : "", vars[i]);
   }
   if (set[0] && !atomic_flag_test_and_set(&said))
      xlog("%s ignored: the developer tools are only in the layer of the debug package (or one built with "
           "XMX_LAYER_TOOLS=1)", set);
}

/* For the log lines of XMX_LAYER_FSR and XMX_LAYER_FILL while the variable is unset: what the default is for this
 * application and why (engine.h). on: the mode is wanted for it; dflt_vkd3d: XFSR_DEFAULT_VKD3D / XFILL_DEFAULT_VKD3D;
 * on_value: the switch's value that turns the mode on. */
static void
mode_default(char *out, size_t n, bool on, bool dflt_vkd3d, const char *on_value, const char *engine)
{
   if (on)
      snprintf(out, n, " (the default for engine " XMX_ENGINE_VKD3D ")");
   else if (dflt_vkd3d && engine && *engine)
      snprintf(out, n, " (the default for engine %s; %s is the default for engine " XMX_ENGINE_VKD3D " only)",
               engine, on_value);
   else if (dflt_vkd3d)
      snprintf(out, n, " (the default for an application that names no engine; %s is the default for engine "
               XMX_ENGINE_VKD3D " only)", on_value);
   else
      snprintf(out, n, " (the default)");
}

/* One clause of the "modes:" line of a device: why a mode is on or off there, in one wording for the three.
 * unset / bad: the mode's variable is not set / has a value the layer does not know (that value); wanted: the mode
 * is to act for this application (the variable, or its default); refused: wanted, but it does nothing on this
 * device (the reason of the mode's own line); dflt_on: the default turns the mode on for vkd3d-proton; no_dflt: the
 * default does not act on this device (the patched driver, and for XMX_LAYER_FSR a driver not known to be safe with
 * it: refused says so and names the switch). */
static void
mode_why(char *out, size_t n, const char *var, bool unset, const char *bad, bool wanted, const char *refused,
         bool dflt_on, const char *engine, bool no_dflt)
{
   if (bad)
      snprintf(out, n, "%s=%s is not a value it has", var, bad);
   else if (wanted && refused && unset && no_dflt)
      snprintf(out, n, "off: %s", refused);
   else if (wanted && refused)
      snprintf(out, n, "%s%s, but not on this device: %s", unset ? "the default for engine " XMX_ENGINE_VKD3D : var,
               unset ? "" : " is set", refused);
   else if (!unset)
      snprintf(out, n, "%s is set", var);
   else if (wanted)
      snprintf(out, n, "the default for engine " XMX_ENGINE_VKD3D);
   else if (dflt_on && engine && *engine)
      snprintf(out, n, "off: engine %s is not " XMX_ENGINE_VKD3D, engine);
   else if (dflt_on)
      snprintf(out, n, "off: the application names no engine, the default is for " XMX_ENGINE_VKD3D);
   else
      snprintf(out, n, "the default");
}

/* XMX_LAYER_FILL when a device is created: whether the mode applies to it, its functions and the fill pipeline
 * (d->no_dflt: not by default on this device) */
static void
fill_setup(struct xdevice *d, struct xinstance *in, VkPhysicalDevice phys, const VkDeviceCreateInfo *ci,
           const VkPhysicalDeviceLimits *limits)
{
   /* " (the default for engine vkd3d)" where the variable is unset: the mode's lines are the same but for this */
   char dflt[160] = "";
   if (xfill_env_unset())
      mode_default(dflt, sizeof(dflt), in->fill_want, XFILL_DEFAULT_VKD3D, "cs", in->engine);
   if (!in->fill_want) {
      if (xfill_env_bad())
         xlog("fill: XMX_LAYER_FILL=%s is neither cs nor off: vkCmdFillBuffer stays the driver's (off)",
              xfill_env_bad());
      else
         xlog("fill: XMX_LAYER_FILL=off%s: vkCmdFillBuffer stays the driver's; cs: fills of at least "
              "XMX_LAYER_FILL_MIN bytes (default %u) are recorded as a compute dispatch", dflt, XFILL_MIN_DEFAULT);
      return;
   }
#define X(n, a)                                      \
   d->n = (PFN_vk##n)d->gdpa(d->handle, "vk" #n);    \
   if (!d->n && *a)                                  \
      d->n = (PFN_vk##n)d->gdpa(d->handle, a);
   FILL_FNS(X)
   FILL_MORE(X)
#undef X
   d->CmdPipelineBarrier = (PFN_vkCmdPipelineBarrier)d->gdpa(d->handle, "vkCmdPipelineBarrier");
   if (!d->GetBufferDeviceAddress)
      d->GetBufferDeviceAddress = (PFN_vkGetBufferDeviceAddress)d->gdpa(d->handle, "vkGetBufferDeviceAddressKHR");
   /* what the application enabled: the shader needs buffer device addresses; protected memory would need rules of
    * its own */
   bool bda = false, prot = false;
   for (const VkBaseInStructure *s = ci->pNext; s; s = s->pNext) {
      if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES)
         bda |= ((const VkPhysicalDeviceVulkan12Features *)(const void *)s)->bufferDeviceAddress;
      else if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES)
         bda |= ((const VkPhysicalDeviceBufferDeviceAddressFeatures *)(const void *)s)->bufferDeviceAddress;
      else if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES)
         prot |= ((const VkPhysicalDeviceVulkan11Features *)(const void *)s)->protectedMemory;
      else if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES)
         prot |= ((const VkPhysicalDeviceProtectedMemoryFeatures *)(const void *)s)->protectedMemory;
   }
   VkPhysicalDeviceDriverProperties drv = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
   VkPhysicalDeviceProperties2 q = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &drv };
   in->GetPhysicalDeviceProperties2(phys, &q);
   uint32_t nf = 0;
   in->GetPhysicalDeviceQueueFamilyProperties(phys, &nf, NULL);
   VkQueueFamilyProperties qf[32];
   nf = nf > 32 ? 32 : nf;
   in->GetPhysicalDeviceQueueFamilyProperties(phys, &nf, qf);
   for (uint32_t i = 0; i < nf; i++)
      if ((qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && (qf[i].queueFlags & VK_QUEUE_COMPUTE_BIT))
         d->fill_families |= 1u << i;
   /* The barriers and the state the layer puts back are what ANV needs, read in Mesa 26.1, 26.3 and main; the 3D
    * and compute pipelines share the engine without a switch from Xe2 on, the GPUs the gain was measured on.
    * XMX_LAYER_FILL_ANY_DRIVER=1 (the layer's own test on a software driver) skips these three. */
   const bool any = xfill_any_driver();
   const char *why = NULL;
   VkResult res = VK_SUCCESS;
   if (xfill_env_unset() && d->no_dflt)
      why = XMX_WHY_PATCHED("XMX_LAYER_FILL=cs");
   else if (!any && drv.driverID != VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA)
      why = "not Mesa's Intel driver";
   else if (!any && !anv_layout_for(drv.driverInfo))
      why = "a driver version the layer does not know";
   else if (!any && !d->gen)
      why = "not an Xe2 or Xe3 GPU";
   else if (!bda)
      why = "the application does not enable bufferDeviceAddress";
   else if (prot)
      why = "protected memory is enabled";
   else if (has_ext(ci, "VK_EXT_descriptor_heap"))
      why = "VK_EXT_descriptor_heap is enabled (its push data takes the place of the compute push constants)";
   else if (has_ext(ci, "VK_EXT_descriptor_buffer"))
      why = "VK_EXT_descriptor_buffer is enabled (the layer's pipeline would be one of the other descriptor model)";
   else if (has_ext(ci, "VK_EXT_shader_object"))
      why = "VK_EXT_shader_object is enabled (compute shaders bound without a pipeline)";
   else if (!d->CreateCommandPool || !d->CreateBuffer || !d->DestroyBuffer || !d->CmdFillBuffer ||
            !d->CmdPipelineBarrier || !d->GetBufferDeviceAddress)
      why = "the driver lacks a function";
   else if (!d->fill_families)
      why = "no queue family with graphics and compute";
   if (!why) {
      const VkShaderModuleCreateInfo mi = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(xmx_fill_spv),
                                            xmx_fill_spv };
      const VkPushConstantRange range = { VK_SHADER_STAGE_COMPUTE_BIT, 0, XFILL_PUSH_BYTES };
      const VkPipelineLayoutCreateInfo li = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 0, NULL, 1,
                                              &range };
      VkShaderModule m = VK_NULL_HANDLE;
      res = d->CreateShaderModule(d->handle, &mi, NULL, &m);
      if (res == VK_SUCCESS)
         res = d->CreatePipelineLayout(d->handle, &li, NULL, &d->fill_layout);
      if (res == VK_SUCCESS) {
         const VkComputePipelineCreateInfo pi = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0,
                                                  { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0,
                                                    VK_SHADER_STAGE_COMPUTE_BIT, m, "main", NULL },
                                                  d->fill_layout, VK_NULL_HANDLE, -1 };
         res = d->CreateComputePipelines(d->handle, VK_NULL_HANDLE, 1, &pi, NULL, &d->fill_pipe);
      }
      if (m != VK_NULL_HANDLE)
         d->DestroyShaderModule(d->handle, m, NULL);
      if (res != VK_SUCCESS) {
         why = "the fill pipeline cannot be created";
         if (d->fill_layout != VK_NULL_HANDLE)
            d->DestroyPipelineLayout(d->handle, d->fill_layout, NULL);
         d->fill_layout = VK_NULL_HANDLE;
         d->fill_pipe = VK_NULL_HANDLE;
      }
   }
   if (why) {
      d->fill_why = why;
      xlog("fill: XMX_LAYER_FILL=cs%s does nothing on this device: %s (%s, result %d)", dflt, why, drv.driverInfo,
           res);
      return;
   }
   d->fill_min = xfill_min();
   d->fill_max_groups = limits->maxComputeWorkGroupCount[0];
   d->fill = true;
   xlog("fill: XMX_LAYER_FILL=cs%s: vkCmdFillBuffer of at least %llu bytes into a buffer with a device address is "
        "recorded as a compute dispatch of %u bytes per invocation, at most %u groups (%s%s, queue families 0x%x)",
        dflt, (unsigned long long)d->fill_min, XFILL_CHUNK_WORDS * 4, d->fill_max_groups, drv.driverInfo,
        any ? ", XMX_LAYER_FILL_ANY_DRIVER" : "", d->fill_families);
}

/* XMX_LAYER_SUBMIT_BARRIER when a device is created and in the layer's map (layer_device_proc looks it up there):
 * whether the mode applies to it, and what its functions call */
static PFN_vkVoidFunction layer_device_proc(VkDevice device, const char *name);
static void
sub_setup(struct xdevice *d, struct xinstance *in, VkPhysicalDevice phys)
{
   const char *dflt = xsub_env_unset() ? " (the default)" : "";
   if (xsub_mode() != XSUB_DROP) {
      if (xsub_env_bad())
         xlog("submit: XMX_LAYER_SUBMIT_BARRIER=%s is neither keep nor drop: every command buffer is submitted as "
              "the application names it (keep)", xsub_env_bad());
      else
         xlog("submit: XMX_LAYER_SUBMIT_BARRIER=keep%s: every command buffer is submitted as the application names "
              "it; drop: one that holds nothing but vkd3d-proton's full barrier is left out of a submission it ends",
              dflt);
      return;
   }
   if (in->sub) {
      /* what the mode's functions call; before anything can call them */
      d->sub_QueueSubmit = (PFN_vkQueueSubmit)layer_device_proc(d->handle, "vkQueueSubmit");
      d->sub_QueueSubmit2 = (PFN_vkQueueSubmit2)layer_device_proc(d->handle, "vkQueueSubmit2");
      d->sub_QueueSubmit2KHR = (PFN_vkQueueSubmit2)layer_device_proc(d->handle, "vkQueueSubmit2KHR");
      for (unsigned i = 0; i < XSUB_NCMDS; i++)
         d->sub_next[i] = layer_device_proc(d->handle, xsub_cmds[i].name);
      if (!d->CreateCommandPool)
         d->CreateCommandPool = (PFN_vkCreateCommandPool)d->gdpa(d->handle, "vkCreateCommandPool");
   }
   VkPhysicalDeviceDrmPropertiesEXT drm = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT };
   VkPhysicalDeviceDriverProperties drv = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
   VkPhysicalDeviceProperties2 q = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &drv };
   if (phys_has_ext(in, phys, "VK_EXT_physical_device_drm"))
      drv.pNext = &drm;
   in->GetPhysicalDeviceProperties2(phys, &q);
   /* the kernel driver behind the device's DRM node, and the kernel's version */
   char kdrv[64] = "";
   if (drm.hasRender)
      xsub_kernel_driver("/sys", (uint32_t)drm.renderMajor, (uint32_t)drm.renderMinor, kdrv, sizeof(kdrv));
   else if (drm.hasPrimary)
      xsub_kernel_driver("/sys", (uint32_t)drm.primaryMajor, (uint32_t)drm.primaryMinor, kdrv, sizeof(kdrv));
   struct utsname un;
   if (uname(&un))
      un.release[0] = 0;
   uint32_t nf = 0;
   in->GetPhysicalDeviceQueueFamilyProperties(phys, &nf, NULL);
   VkQueueFamilyProperties qf[32];
   nf = nf > 32 ? 32 : nf;
   in->GetPhysicalDeviceQueueFamilyProperties(phys, &nf, qf);
   uint32_t families = 0;
   for (uint32_t i = 0; i < nf; i++)
      if (qf[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT))
         families |= 1u << i;
   const struct xsub_where w = { in->engine[0] ? in->engine : NULL, drv.driverID == VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA,
                                 drv.driverInfo, d->gen != NULL, kdrv, un.release, families };
   const bool any = xsub_any_driver();
   /* (no_dflt is only ever set for vkd3d-proton: another application is told that the mode is not for it) */
   const char *why = xsub_env_unset() && d->no_dflt ? XMX_WHY_PATCHED("XMX_LAYER_SUBMIT_BARRIER=drop")
                                                    : xsub_refusal(&w, any);
   if (!why && (!d->sub_QueueSubmit || !d->CreateCommandPool))
      why = "the driver lacks a function";
   if (why) {
      d->sub_why = why;
      xlog("submit: XMX_LAYER_SUBMIT_BARRIER=drop%s does nothing on this device: %s (engine %s, %s, kernel driver "
           "%s, Linux %s)", dflt, why, in->engine[0] ? in->engine : "not named", drv.driverInfo,
           kdrv[0] ? kdrv : "unknown", un.release);
      return;
   }
   d->sub_families = families;
   d->sub = true;
   xlog("submit: XMX_LAYER_SUBMIT_BARRIER=drop%s: a command buffer that holds nothing but vkd3d-proton's full "
        "barrier is left out of a queue submission it ends (%s, kernel driver %s, Linux %s, queue families 0x%x%s; "
        "the %u command buffer commands of Vulkan headers %u are watched)",
        dflt, drv.driverInfo, kdrv[0] ? kdrv : "unknown", un.release, families,
        any ? ", XMX_LAYER_SUBMIT_BARRIER_ANY_DRIVER" : "", XSUB_NCMDS, XSUB_HEADER_VERSION);
}

/* XMX_LAYER_FSR unset: whether a device's driver is one the default acts on (fsr.h, xfsr_driver_known), from its
 * driverInfo and whether its library is one of this package's drivers. The library is the one that holds a command of
 * the device as the next element of the chain hands it out: a layer below this one with a function of its own for the
 * command, or a library outside the package, makes the driver not the package's. what: the driver and its library,
 * for the log. Another driver than Mesa's Intel one passes here: the mode's own condition turns it down. */
static bool
fsr_driver_known(struct xinstance *in, VkPhysicalDevice phys, VkDevice dev, PFN_vkGetDeviceProcAddr gdpa, char *what,
                 size_t n)
{
   VkPhysicalDeviceDriverProperties drv = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
   VkPhysicalDeviceProperties2 q = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &drv };
   in->GetPhysicalDeviceProperties2(phys, &q);
   if (drv.driverID != VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA)
      return true;
   const PFN_vkVoidFunction f = gdpa(dev, "vkCmdSetLineWidth");
   Dl_info lib, self;
   const bool found = f && dladdr((void *)f, &lib) && lib.dli_fname;
   const bool pkg = found && dladdr((void *)fsr_driver_known, &self) && self.dli_fname &&
                    xfsr_package_driver(lib.dli_fname, self.dli_fname);
   snprintf(what, n, "%s, %s%s", drv.driverInfo, found ? lib.dli_fname : "its library not found",
            pkg ? ", the package's" : "");
   return xfsr_driver_known(drv.driverInfo, pkg);
}

static VKAPI_ATTR VkResult VKAPI_CALL
x_CreateDevice(VkPhysicalDevice phys, const VkDeviceCreateInfo *ci_in, const VkAllocationCallbacks *alloc,
               VkDevice *out)
{
   call_once(&maps_once, maps_init);
   struct xinstance *in = xmap_get(&physdevs, HKEY((uintptr_t)phys));
   VkLayerDeviceCreateInfo *link = (VkLayerDeviceCreateInfo *)ci_in->pNext;
   while (link && !(link->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && link->function == VK_LAYER_LINK_INFO))
      link = (VkLayerDeviceCreateInfo *)link->pNext;
   if (!link || !in)
      return VK_ERROR_INITIALIZATION_FAILED;
   PFN_vkGetInstanceProcAddr gipa = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
   PFN_vkGetDeviceProcAddr gdpa = link->u.pLayerInfo->pfnNextGetDeviceProcAddr;
   link->u.pLayerInfo = link->u.pLayerInfo->pNext;
   PFN_vkCreateDevice create = (PFN_vkCreateDevice)gipa(in->handle, "vkCreateDevice");

   /* pipeline binaries (and maintenance5, which they need) on, if the device has them */
   VkDeviceCreateInfo ci = *ci_in;
   const char *exts[256];
   bool want = phys_has_ext(in, phys, "VK_KHR_pipeline_binary") && phys_has_ext(in, phys, "VK_KHR_maintenance5") &&
               ci.enabledExtensionCount < 250;
   VkPhysicalDevicePipelineBinaryFeaturesKHR pbf = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_BINARY_FEATURES_KHR, 0, 1 };
   VkPhysicalDeviceMaintenance5FeaturesKHR m5f = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR, 0, 1 };
   if (want) {
      memcpy(exts, ci.ppEnabledExtensionNames, ci.enabledExtensionCount * sizeof(char *));
      uint32_t ne = ci.enabledExtensionCount;
      if (!has_ext(&ci, "VK_KHR_pipeline_binary"))
         exts[ne++] = "VK_KHR_pipeline_binary";
      if (!has_ext(&ci, "VK_KHR_maintenance5"))
         exts[ne++] = "VK_KHR_maintenance5";
      ci.enabledExtensionCount = ne;
      ci.ppEnabledExtensionNames = exts;
      /* features: set them where the application's chain already has the structure, else append ours */
      bool have_pb = false, have_m5 = false;
      for (VkBaseOutStructure *s = (VkBaseOutStructure *)ci.pNext; s; s = s->pNext) {
         if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_BINARY_FEATURES_KHR) {
            ((VkPhysicalDevicePipelineBinaryFeaturesKHR *)s)->pipelineBinaries = VK_TRUE;
            have_pb = true;
         } else if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR) {
            ((VkPhysicalDeviceMaintenance5FeaturesKHR *)s)->maintenance5 = VK_TRUE;
            have_m5 = true;
         } else if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES) {
            ((VkPhysicalDeviceVulkan14Features *)s)->maintenance5 = VK_TRUE;
            have_m5 = true;
         }
      }
      void *chain = (void *)ci.pNext;
      if (!have_m5) {
         m5f.pNext = chain;
         chain = &m5f;
      }
      if (!have_pb) {
         pbf.pNext = chain;
         chain = &pbf;
      }
      ci.pNext = chain;
   }
   /* XMX_LAYER_QUEUE_PRIORITY=low: the queues get the low global priority where the application asks for none.
    * A compositor that has to draw the game's image itself (HDR, a scaled or a covered image under gamescope on
    * this driver) is of the default priority like the game: gamescope 3.17.1 asks for realtime, ANV on xe has nothing
    * above high, and gamescope falls back to the default. Its pass then waits for the time slices of the game's
    * queues before the image can be shown. Under a game of low priority it goes first. */
   VkDeviceQueueCreateInfo qcis[16];
   VkDeviceQueueGlobalPriorityCreateInfoKHR qprio[16];
   bool lowprio = false;
   const char *qp = getenv("XMX_LAYER_QUEUE_PRIORITY");
   const char *gpext = phys_has_ext(in, phys, "VK_KHR_global_priority") ? "VK_KHR_global_priority" :
                       phys_has_ext(in, phys, "VK_EXT_global_priority") ? "VK_EXT_global_priority" : NULL;
   if (qp && !strcmp(qp, "low") && gpext && ci.queueCreateInfoCount <= 16 && ci.enabledExtensionCount < 250) {
      if (ci.ppEnabledExtensionNames != exts) {
         memcpy(exts, ci.ppEnabledExtensionNames, ci.enabledExtensionCount * sizeof(char *));
         ci.ppEnabledExtensionNames = exts;
      }
      if (!has_ext(&ci, "VK_KHR_global_priority") && !has_ext(&ci, "VK_EXT_global_priority"))
         exts[ci.enabledExtensionCount++] = gpext;
      uint32_t set = 0;
      for (uint32_t i = 0; i < ci.queueCreateInfoCount; i++) {
         qcis[i] = ci.pQueueCreateInfos[i];
         bool has = false;
         for (const VkBaseInStructure *s = qcis[i].pNext; s; s = s->pNext)
            if (s->sType == VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR)
               has = true;
         if (has)
            continue;
         qprio[i] = (VkDeviceQueueGlobalPriorityCreateInfoKHR){
            .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR, .pNext = qcis[i].pNext,
            .globalPriority = VK_QUEUE_GLOBAL_PRIORITY_LOW_KHR };
         qcis[i].pNext = &qprio[i];
         set++;
      }
      ci.pQueueCreateInfos = qcis;
      lowprio = set > 0;
      xlog("XMX_LAYER_QUEUE_PRIORITY=low: the low global priority for the queues of %u of %u families", set,
           ci.queueCreateInfoCount);
   }
   VkResult r = create(phys, &ci, alloc, out);
   if (r && (want || lowprio)) {
      xlog("device with %s failed (%d), created without the layer's features",
           want ? "pipeline binaries" : "queues of low priority", r);
      r = create(phys, ci_in, alloc, out);
      want = false;
   }
   if (r)
      return r;
   struct xdevice *d = calloc(1, sizeof(*d));
   d->handle = *out;
   d->key = DKEY(*out);
   d->phys = phys;
   d->inst = in;
   d->gdpa = gdpa;
   d->binaries = want;
   mtx_init(&d->mtx, mtx_plain);
#define X(n) d->n = (PFN_vk##n)gdpa(*out, "vk" #n);
   DEVICE_FNS(X)
   HEAP_FNS(X)
#undef X
   /* the profiling tools' functions, under the conditions tool_hook hands out their hooks */
#define X(n, a)                           \
   d->n = (PFN_vk##n)gdpa(*out, "vk" #n); \
   if (!d->n && *a)                       \
      d->n = (PFN_vk##n)gdpa(*out, a);
   if (xdp_enabled()) {
      DP_FNS(X)
   }
   if (xdp_cmds()) {
      DPC_FNS(X)
   }
   if (xdp_cmds_trace() || xms_enabled()) {
      OBJ_FNS(X)
   }
   if (xms_enabled()) {
      MS_FNS(X)
   }
   if (in->fsr_want) {
      FSR_FNS(X)
   }
#undef X
   /* XMX_LAYER_MEMSTATS: the memory types (logged) and the heaps' budget for the summaries */
   if (xms_enabled()) {
      PFN_vkGetPhysicalDeviceMemoryProperties gmp =
         (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(in->handle, "vkGetPhysicalDeviceMemoryProperties");
      PFN_vkGetPhysicalDeviceMemoryProperties2 gmp2 = NULL;
      if (phys_has_ext(in, phys, "VK_EXT_memory_budget")) {
         gmp2 = (PFN_vkGetPhysicalDeviceMemoryProperties2)gipa(in->handle, "vkGetPhysicalDeviceMemoryProperties2");
         if (!gmp2)
            gmp2 = (PFN_vkGetPhysicalDeviceMemoryProperties2)gipa(in->handle,
                                                                  "vkGetPhysicalDeviceMemoryProperties2KHR");
      }
      d->ms = gmp && d->AllocateMemory && d->FreeMemory && d->BindImageMemory && d->BindBufferMemory &&
              d->GetImageMemoryRequirements2 && d->GetBufferMemoryRequirements2 && d->CreateImage &&
              d->DestroyImage && d->CreateBuffer && d->DestroyBuffer;
      if (d->ms) {
         VkPhysicalDeviceMemoryProperties mp;
         memset(&mp, 0, sizeof(mp));   /* the padding too: xms_device compares it with the last device's */
         gmp(phys, &mp);
         xms_device(d, phys, &mp, gmp2, xlog);
      } else {
         xlog("memstats: XMX_LAYER_MEMSTATS off for this device: the driver lacks a memory call");
      }
   }
   d->pace = xpace_create(*out, gdpa);
   VkPhysicalDeviceProperties2 p2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
   in->GetPhysicalDeviceProperties2(phys, &p2);
   d->info.pci_id = p2.properties.deviceID;
   d->info.grf_bytes = ((d->info.pci_id & 0xff00) == 0x5600 || (d->info.pci_id & 0xff00) == 0x7d00) ? 32 : 64;
   d->gen = xmx_gen_of(d->info.pci_id);
   if (d->gen) {
      d->info.gen = d->gen->name;
      d->info.max_grf = d->gen->max_grf;
      /* XMX_LAYER_FORCE_GRF=256 (a layer built with the developer tools): on Xe3, the kernels' own register count (up
       * to 256), to compare it with the 128 GRF the layer compiles for; Xe2 has no 256-GRF threads on an unpatched
       * driver. 128 is the default. */
      const char *fg = XMX_LAYER_TOOLS ? getenv("XMX_LAYER_FORCE_GRF") : NULL;
      if (fg && !strcmp(fg, "256") && !strcmp(d->gen->name, "xe3"))
         d->info.max_grf = 0;
      else if (fg && fg[0] && strcmp(fg, "128"))
         xlog("XMX_LAYER_FORCE_GRF=%s ignored (256 on Xe3 only; 128 is the default)", fg);
   }
   const bool ts_ok = d->CreateQueryPool && d->CmdWriteTimestamp && d->GetQueryPoolResults &&
                      p2.properties.limits.timestampComputeAndGraphics;
   d->prof = xprof_enabled() && ts_ok;
   /* (the optional draws need no check: their hooks are handed out only where the driver has them) */
   d->dp = xdp_enabled() && ts_ok && d->CreateGraphicsPipelines && d->CreateCommandPool && d->CmdDraw &&
           d->CmdDrawIndexed && d->CmdDrawIndirect && d->CmdDrawIndexedIndirect;
   d->dpc = d->dp && xdp_cmds();
   d->dpt = d->dpc && xdp_cmds_trace() && d->CreateBuffer && d->DestroyBuffer && d->CreateImage && d->DestroyImage;
   d->dp_queries = d->dpc ? 2 * DP_QUERIES : DP_QUERIES;
   if (d->prof || d->dp) {
      d->ts_period = p2.properties.limits.timestampPeriod;
      uint32_t nf = 0;
      in->GetPhysicalDeviceQueueFamilyProperties(phys, &nf, NULL);
      VkQueueFamilyProperties qf[16];
      nf = nf > 16 ? 16 : nf;
      in->GetPhysicalDeviceQueueFamilyProperties(phys, &nf, qf);
      uint32_t bits = 64;
      for (uint32_t i = 0; i < nf; i++) {
         if (qf[i].timestampValidBits && qf[i].timestampValidBits < bits)
            bits = qf[i].timestampValidBits;
         if (qf[i].timestampValidBits && (qf[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)))
            d->dp_families |= 1u << i;
      }
      d->ts_mask = bits >= 64 ? ~0ull : (1ull << bits) - 1;
      d->prof_mode = xprof_mode();
      d->prof_run = d->prof_mode == 2 ? xprof_kernel("runs") : -1;
      xlog("profiling: time stamp period %.3f ns, %u valid bits%s%s", d->ts_period, bits,
           d->dp ? ", draw profiling (XMX_LAYER_DRAWPROF)" : "",
           d->dpc ? " with the other commands and whole command buffers (XMX_LAYER_DRAWPROF_CMDS)" : "");
      if (d->dpc)
         xdp_cmd_table(xlog);
      if (d->dpt)
         xlog("drawprof: XMX_LAYER_DRAWPROF_CMDS_TRACE: \"dpt\" lines for fills, updates, copies and blits while "
              "recording, at most %d per type and recording", XDP_TRACE_MAX);
   }
   tools_hint();
   /* The defaults of the three modes below are not for this project's patched driver, the one that injects XeSS's
    * kernels itself: they were measured and tested on the unpatched driver (engine.h). Only the template tells the
    * two drivers apart (template_get: the patched one's prog_data is longer), so where a mode would act by default
    * the self-test runs now, when the device is created, and not at XeSS's first kernel. A mode whose switch is
    * set acts on the patched driver as on any other, and needs no look at the driver here. */
   if ((in->fsr_want && xfsr_env_unset()) || (in->fill_want && xfill_env_unset()) || (in->sub && xsub_env_unset())) {
      self_test(d);
      d->no_dflt = !xmx_default_acts(in->engine, d->L == &d->Lp);
   }
   /* XMX_LAYER_FSR unset: fixed only on a driver known not to hang the GPU with it (fsr.h); on another, none of the
    * mode's functions, as next to the patched driver */
   char fsr_drv[PATH_MAX + 320] = "";   /* the driver and its library, for the mode's line */
   const bool fsr_unsafe = in->fsr_want && xfsr_env_unset() && !d->no_dflt &&
                           !fsr_driver_known(in, phys, *out, gdpa, fsr_drv, sizeof(fsr_drv));
   d->fsr_want = in->fsr_want && !(xfsr_env_unset() && (d->no_dflt || fsr_unsafe));
   d->fill_want = in->fill_want && !(xfill_env_unset() && d->no_dflt);
   /* XMX_LAYER_FSR (fsr.h): fixed variants on Mesa's Intel driver, which decides at compile time whether a fragment
    * shader runs per coarse pixel, where the application uses the shading rate extension and draws with pipelines */
   char fsr_dflt[160] = "";   /* " (the default for engine vkd3d)" where the variable is unset */
   if (xfsr_env_unset())
      mode_default(fsr_dflt, sizeof(fsr_dflt), in->fsr_want, XFSR_DEFAULT_VKD3D, "fixed", in->engine);
   if (in->fsr_want) {
      d->CmdSetFragmentShadingRateKHR =
         (PFN_vkCmdSetFragmentShadingRateKHR)gdpa(*out, "vkCmdSetFragmentShadingRateKHR");
      VkPhysicalDeviceFragmentShadingRatePropertiesKHR frp = {
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_PROPERTIES_KHR
      };
      VkPhysicalDeviceDriverProperties drv = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES, &frp };
      VkPhysicalDeviceProperties2 q = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &drv };
      const char *why = NULL;
      if (xfsr_env_unset() && d->no_dflt) {
         why = XMX_WHY_PATCHED("XMX_LAYER_FSR=fixed");
      } else if (fsr_unsafe) {
         why = XFSR_WHY_DRIVER;
      } else if (!has_ext(ci_in, "VK_KHR_fragment_shading_rate")) {
         why = "the application does not enable VK_KHR_fragment_shading_rate";
      } else if (has_ext(ci_in, "VK_EXT_shader_object")) {
         why = "VK_EXT_shader_object is enabled (draws without pipelines)";
      } else if (has_ext(ci_in, "VK_NV_fragment_shading_rate_enums")) {
         why = "VK_NV_fragment_shading_rate_enums is enabled (another command sets the rate)";
      } else if (has_ext(ci_in, "VK_EXT_blend_operation_advanced")) {
         /* xfsr_save takes pAttachments as ignored when blend enable, equation and write mask are dynamic, which the
          * specification says only without this extension */
         why = "VK_EXT_blend_operation_advanced is enabled (the copy of a create info does not know it)";
      } else if (!d->CmdSetFragmentShadingRateKHR || !d->CreateGraphicsPipelines) {
         why = "the driver lacks a function";
      } else {
         in->GetPhysicalDeviceProperties2(phys, &q);
         if (drv.driverID != VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA)
            why = "not Mesa's Intel driver";
      }
      d->fsr = !why;
      d->fsr_why = why;
      d->fsr_strict = frp.fragmentShadingRateStrictMultiplyCombiner;
      if (d->fsr)
         xlog("fsr: XMX_LAYER_FSR=fixed%s: pipelines with the dynamic fragment shading rate are created with a "
              "fixed 1x1 rate, and as the application made them once another rate can apply (%s, strict multiply "
              "%d)", fsr_dflt, fsr_drv[0] ? fsr_drv : drv.driverInfo, d->fsr_strict);
      else
         xlog("fsr: XMX_LAYER_FSR=fixed%s does nothing on this device: %s%s%s%s", fsr_dflt, why,
              fsr_unsafe ? " (" : "", fsr_unsafe ? fsr_drv : "", fsr_unsafe ? ")" : "");
   } else if (xfsr_env_bad()) {
      xlog("fsr: XMX_LAYER_FSR=%s is neither fixed nor app: pipelines stay as the application makes them (app)",
           xfsr_env_bad());
   } else {
      xlog("fsr: XMX_LAYER_FSR=app%s: pipelines stay as the application makes them; fixed: a fixed 1x1 rate for "
           "those with the dynamic fragment shading rate", fsr_dflt);
   }
   /* XMX_LAYER_FILL (fill.h): large buffer fills as dispatches of a pipeline of the layer's, created here */
   fill_setup(d, in, phys, ci_in, &p2.properties.limits);
   const char *sd = getenv("ANV_CM_SPV_DIR"), *pfx = getenv("WINEPREFIX");
   if (sd && *sd)
      snprintf(d->dir, sizeof(d->dir), "%s", sd);
   else if (pfx && *pfx)
      snprintf(d->dir, sizeof(d->dir), "%s/drive_c/igdext_kernels", pfx);
   VkSamplerCreateInfo sci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, 0, 0, VK_FILTER_LINEAR, VK_FILTER_LINEAR,
                               VK_SAMPLER_MIPMAP_MODE_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               0, 0, 1, 0, VK_COMPARE_OP_NEVER, 0, 14 };
   d->CreateSampler(*out, &sci, NULL, &d->default_sampler);
   if (xhl_mode()) {
      /* XMX_LAYER_HEAP_LOG (heaplog.c): before the device is visible, so that its commands are hooked from the start */
      xhl_set_log(xlog_line);
      d->heaplog = xhl_create(*out, phys, gdpa, in->GetPhysicalDeviceProperties2,
                              (PFN_vkGetPhysicalDeviceDescriptorSizeEXT)in->gipa(in->handle,
                                                                                "vkGetPhysicalDeviceDescriptorSizeEXT"),
                              ci_in, &d->info);
   }
   xmap_put(&devices, DKEY(*out), d);
   /* XMX_LAYER_SUBMIT_BARRIER (submit.h): vkd3d-proton's barrier command buffer left out of the submissions */
   sub_setup(d, in, phys);
   /* the three modes on this device in one line: which are on, and whether that is the default for vkd3d-proton,
    * the mode's variable, or (off) another engine or a condition of the device */
   {
      char fw[320], lw[320], sw[320];
      mode_why(fw, sizeof(fw), "XMX_LAYER_FSR", xfsr_env_unset(), xfsr_env_bad(), in->fsr_want, d->fsr_why,
               XFSR_DEFAULT_VKD3D, in->engine, d->no_dflt || fsr_unsafe);
      mode_why(lw, sizeof(lw), "XMX_LAYER_FILL", xfill_env_unset(), xfill_env_bad(), in->fill_want, d->fill_why,
               XFILL_DEFAULT_VKD3D, in->engine, d->no_dflt);
      /* (drop is for vkd3d-proton only: under another engine it is wanted, and refused, only when it is set) */
      mode_why(sw, sizeof(sw), "XMX_LAYER_SUBMIT_BARRIER", xsub_env_unset(), xsub_env_bad(),
               xsub_mode() == XSUB_DROP && (in->sub || !xsub_env_unset()), d->sub_why, XSUB_DEFAULT == XSUB_DROP,
               in->engine, d->no_dflt);
      xlog("modes: fsr %s (%s), fill %s (%s), submit %s (%s)", d->fsr ? "fixed" : "app", fw, d->fill ? "cs" : "off",
           lw, d->sub ? "drop" : "keep", sw);
   }
   char grf[32] = "kernels' own GRF";
   if (d->info.max_grf)
      snprintf(grf, sizeof(grf), "kernels at %u GRF", d->info.max_grf);
   xlog("device %s (0x%04x, %s, %s), pipeline binaries %s, kernel folder %s", p2.properties.deviceName,
        d->info.pci_id, d->gen ? d->gen->name : "not served", d->gen ? grf : "-", want ? "on" : "unavailable",
        d->dir[0] ? d->dir : "unset");
   /* A D3D12 game on vkd3d-proton's classic heap (the extension is off, as the package's session has it): what an
    * earlier run with XESS_HEAP=1 left in compile_failed.txt for the descriptor heap mode does not apply to this
    * device, and the shim only looks whether the file exists. A marker that lists nothing else is set aside here,
    * before the game's XeSS asks the shim (the extension context is made on this device, so after it); a marker
    * that also lists a kernel of the classic heap stays. Only for vkd3d-proton's devices on a GPU the layer serves:
    * a launcher's device says nothing about the game's. */
   if (xmx_engine_is_vkd3d(in->engine) && d->gen && d->dir[0] && !has_ext(ci_in, "VK_EXT_descriptor_heap")) {
      const int n = xmx_failed_heap_aside(d->dir);
      if (n > 0)
         xlog(XMX_FAILED_FILE " set aside as " XMX_FAILED_HEAP_FILE ": its %d kernel(s) failed in vkd3d-proton's "
              "VK_EXT_descriptor_heap mode (XESS_HEAP=1), and this device runs on the classic heap", n);
      else if (n < 0)
         xlog(XMX_FAILED_FILE " lists only kernels that failed in vkd3d-proton's VK_EXT_descriptor_heap mode, but "
              "cannot be set aside (%s): XeSS stays on DP4a until it is deleted", strerror(-n));
   }
   return VK_SUCCESS;
}

/* vkd3d-proton must give the layer SPIR-V: a module identifier would let it skip the code */
static VKAPI_ATTR VkResult VKAPI_CALL
x_EnumerateDeviceExtensionProperties(VkPhysicalDevice phys, const char *layer, uint32_t *n, VkExtensionProperties *p)
{
   if (layer && !strcmp(layer, "VK_LAYER_XESS_xmx")) {
      *n = 0;
      return VK_SUCCESS;
   }
   struct xinstance *in = xmap_get(&physdevs, HKEY((uintptr_t)phys));
   if (!in)
      return VK_ERROR_INITIALIZATION_FAILED;
   uint32_t m = 0;
   VkResult r = in->EnumerateDeviceExtensionProperties(phys, layer, &m, NULL);
   if (r)
      return r;
   VkExtensionProperties *all = calloc(m ? m : 1, sizeof(*all));
   r = in->EnumerateDeviceExtensionProperties(phys, layer, &m, all);
   uint32_t k = 0;
   for (uint32_t i = 0; i < m; i++)
      if (strcmp(all[i].extensionName, "VK_EXT_shader_module_identifier"))
         all[k++] = all[i];
   if (!p) {
      *n = k;
   } else {
      const uint32_t c = *n < k ? *n : k;
      memcpy(p, all, c * sizeof(*p));
      r = c < k ? VK_INCOMPLETE : r;
      *n = c;
   }
   free(all);
   return r;
}

static VKAPI_ATTR void VKAPI_CALL
x_GetPhysicalDeviceFeatures2(VkPhysicalDevice phys, VkPhysicalDeviceFeatures2 *f)
{
   struct xinstance *in = xmap_get(&physdevs, HKEY((uintptr_t)phys));
   if (!in)
      return;
   in->GetPhysicalDeviceFeatures2(phys, f);
   for (VkBaseOutStructure *s = (VkBaseOutStructure *)f->pNext; s; s = s->pNext)
      if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MODULE_IDENTIFIER_FEATURES_EXT)
         ((VkPhysicalDeviceShaderModuleIdentifierFeaturesEXT *)s)->shaderModuleIdentifier = VK_FALSE;
}

/* ---- instance ---- */
static VKAPI_ATTR VkResult VKAPI_CALL
x_CreateInstance(const VkInstanceCreateInfo *ci, const VkAllocationCallbacks *alloc, VkInstance *out)
{
   call_once(&maps_once, maps_init);
   VkLayerInstanceCreateInfo *link = (VkLayerInstanceCreateInfo *)ci->pNext;
   while (link &&
          !(link->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO && link->function == VK_LAYER_LINK_INFO))
      link = (VkLayerInstanceCreateInfo *)link->pNext;
   if (!link)
      return VK_ERROR_INITIALIZATION_FAILED;
   PFN_vkGetInstanceProcAddr gipa = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
   link->u.pLayerInfo = link->u.pLayerInfo->pNext;
   PFN_vkCreateInstance create = (PFN_vkCreateInstance)gipa(VK_NULL_HANDLE, "vkCreateInstance");
   VkResult r = create(ci, alloc, out);
   if (r)
      return r;
   struct xinstance *in = calloc(1, sizeof(*in));
   in->handle = *out;
   in->gipa = gipa;
   in->DestroyInstance = (PFN_vkDestroyInstance)gipa(*out, "vkDestroyInstance");
   in->EnumerateDeviceExtensionProperties =
      (PFN_vkEnumerateDeviceExtensionProperties)gipa(*out, "vkEnumerateDeviceExtensionProperties");
   in->GetPhysicalDeviceProperties2 = (PFN_vkGetPhysicalDeviceProperties2)gipa(*out, "vkGetPhysicalDeviceProperties2");
   in->GetPhysicalDeviceFeatures2 = (PFN_vkGetPhysicalDeviceFeatures2)gipa(*out, "vkGetPhysicalDeviceFeatures2");
   in->GetPhysicalDeviceQueueFamilyProperties =
      (PFN_vkGetPhysicalDeviceQueueFamilyProperties)gipa(*out, "vkGetPhysicalDeviceQueueFamilyProperties");
   in->GetPhysicalDeviceMemoryProperties =
      (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(*out, "vkGetPhysicalDeviceMemoryProperties");
   /* The three modes that are on by default are so for vkd3d-proton, which names itself as Mesa's driconf knows it
    * (engine.h): XMX_LAYER_SUBMIT_BARRIER=drop is for it alone; XMX_LAYER_FSR and XMX_LAYER_FILL act for any
    * engine when their variable says so, and for vkd3d-proton also when it is unset */
   if (ci->pApplicationInfo && ci->pApplicationInfo->pEngineName)
      snprintf(in->engine, sizeof(in->engine), "%s", ci->pApplicationInfo->pEngineName);
   in->sub = xsub_mode() == XSUB_DROP && xmx_engine_is_vkd3d(in->engine);
   in->fsr_want = xfsr_wanted(in->engine);
   in->fill_want = xfill_wanted(in->engine);
   xmap_put(&instances, DKEY(*out), in);
   /* physical devices -> instance */
   PFN_vkEnumeratePhysicalDevices enumerate = (PFN_vkEnumeratePhysicalDevices)gipa(*out, "vkEnumeratePhysicalDevices");
   uint32_t n = 0;
   enumerate(*out, &n, NULL);
   VkPhysicalDevice pds[16];
   if (n > 16)
      n = 16;
   enumerate(*out, &n, pds);
   for (uint32_t i = 0; i < n; i++)
      xmap_put(&physdevs, HKEY((uintptr_t)pds[i]), in);
   return r;
}

static VKAPI_ATTR void VKAPI_CALL
x_DestroyInstance(VkInstance instance, const VkAllocationCallbacks *alloc)
{
   struct xinstance *in = xmap_take(&instances, DKEY(instance));
   if (!in)
      return;
   PFN_vkDestroyInstance destroy = in->DestroyInstance;
   free(in);
   destroy(instance, alloc);
}

/* ---- proc addr ---- */
#define HOOK(n) if (!strcmp(name, "vk" #n)) return (PFN_vkVoidFunction)x_##n
#define DEVICE_HOOKS \
   HOOK(DestroyDevice); HOOK(CreateShaderModule); HOOK(DestroyShaderModule); HOOK(CreateComputePipelines); \
   HOOK(DestroyPipeline); HOOK(CreateDescriptorSetLayout); HOOK(DestroyDescriptorSetLayout); \
   HOOK(CreatePipelineLayout); HOOK(DestroyPipelineLayout); HOOK(AllocateCommandBuffers); \
   HOOK(FreeCommandBuffers); HOOK(BeginCommandBuffer); HOOK(ResetCommandBuffer); HOOK(ResetCommandPool); \
   HOOK(DestroyCommandPool); HOOK(CmdBindPipeline); HOOK(CmdBindDescriptorSets); HOOK(CmdPushConstants); \
   HOOK(CmdDispatch); HOOK(CmdDispatchBase); HOOK(CmdDispatchIndirect); HOOK(QueuePresentKHR); HOOK(EndCommandBuffer); \
   HOOK(CmdPushDescriptorSetKHR)

/* the profiling tools' function for a command, by its name or alias, while the tool's variable is set (NULL with
 * none set: the command never goes through the layer); handed out only if the next layer has that name too */
static PFN_vkVoidFunction
tool_hook(const char *name)
{
#define X(n, a)                                             \
   if (!strcmp(name, "vk" #n) || (*a && !strcmp(name, a))) \
      return (PFN_vkVoidFunction)x_##n;
   if (xdp_enabled()) {
      DP_FNS(X)
   }
   if (xdp_cmds() && !strncmp(name, "vkCmd", 5)) {
      DPC_HOOKED(X)
   }
   if (xdp_cmds_trace() || xms_enabled()) {
      OBJ_FNS(X)
   }
   if (xms_enabled()) {
      MS_HOOKED(X)
   }
#undef X
   return NULL;
}

/* XMX_LAYER_FSR=fixed: its functions, handed out as the tools' are, but only where the mode is wanted (on:
 * xdevice.fsr_want for a device, xinstance.fsr_want where only the instance is known; NULL otherwise, so that an
 * application the mode is not for has none of them between itself and the driver) */
static PFN_vkVoidFunction
fsr_hook(const char *name, bool on)
{
   if (!on)
      return NULL;
#define X(n, a)                                             \
   if (!strcmp(name, "vk" #n) || (*a && !strcmp(name, a))) \
      return (PFN_vkVoidFunction)x_##n;
   FSR_FNS(X)
#undef X
   if (!strcmp(name, "vkCmdSetFragmentShadingRateKHR"))
      return (PFN_vkVoidFunction)x_CmdSetFragmentShadingRateKHR;
   return NULL;
}

/* XMX_LAYER_FILL=cs: its functions, handed out as the tools' are, but only where the mode is wanted (on:
 * xdevice.fill_want, xinstance.fill_want; NULL otherwise) */
static PFN_vkVoidFunction
fill_hook(const char *name, bool on)
{
   if (!on)
      return NULL;
#define X(n, a)                                             \
   if (!strcmp(name, "vk" #n) || (*a && !strcmp(name, a))) \
      return (PFN_vkVoidFunction)x_##n;
   FILL_FNS(X)
   FILL_MORE(X)
#undef X
   HOOK(CreateQueryPool);
   HOOK(DestroyQueryPool);
   return NULL;
}

EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL xmx_GetDeviceProcAddr(VkDevice device, const char *name);
EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL xmx_GetInstanceProcAddr(VkInstance instance, const char *name);

/* XMX_LAYER_SUBMIT_BARRIER=drop on a device it applies to (pf: what the layer hands out for the name without the
 * mode, not NULL): the three submission commands, the command pools (for their queue families), and a watcher for
 * every command buffer command. A command buffer command that is not in the Vulkan headers the layer was built with
 * cannot be watched: once the application has asked for one that the driver has, no further command buffer is taken
 * for a barrier command buffer on this device (those taken before stay: they cannot change without a new begin). */
static PFN_vkVoidFunction
sub_proc(struct xdevice *d, const char *name, PFN_vkVoidFunction pf)
{
   HOOK(QueueSubmit);
   HOOK(QueueSubmit2);
   HOOK(QueueSubmit2KHR);
   HOOK(CreateCommandPool);
   if (strncmp(name, "vkCmd", 5))
      return pf;
   const struct xsub_cmd *w = sub_find(name);
   if (w)
      return w->fn;
   if (!atomic_exchange(&d->sub_blind, true))
      xlog("submit: the application asked for %s, a command buffer command that the Vulkan headers this layer was "
           "built with (%u) do not have: no further command buffer is taken for a barrier command buffer", name,
           XSUB_HEADER_VERSION);
   return pf;
}

/* the same where only the instance is known: for a vkd3d-proton instance while the switch says drop. The functions
 * work on every device (sub_setup); a command the layer cannot watch counts for all devices. */
static PFN_vkVoidFunction
sub_instance_proc(const char *name, PFN_vkVoidFunction pf)
{
   HOOK(QueueSubmit);
   HOOK(QueueSubmit2);
   HOOK(QueueSubmit2KHR);
   HOOK(CreateCommandPool);
   if (strncmp(name, "vkCmd", 5))
      return pf;
   const struct xsub_cmd *w = sub_find(name);
   if (w)
      return w->fn;
   if (!atomic_exchange(&sub_blind_all, true))
      xlog("submit: the application asked for %s through vkGetInstanceProcAddr, a command buffer command that the "
           "Vulkan headers this layer was built with (%u) do not have: no further command buffer is taken for a "
           "barrier command buffer", name, XSUB_HEADER_VERSION);
   return pf;
}

/* the layer's function for a device command without XMX_LAYER_SUBMIT_BARRIER, as before that mode */
static PFN_vkVoidFunction
layer_device_proc(VkDevice device, const char *name)
{
   PFN_vkVoidFunction pf = xpace_proc(device, name);
   if (pf)
      return pf;
   pf = xhl_proc(device, name);   /* XMX_LAYER_HEAP_LOG only */
   if (pf)
      return pf;
   DEVICE_HOOKS;
   struct xdevice *d = dev_of(device);
   if ((pf = tool_hook(name)) || (pf = fsr_hook(name, d && d->fsr_want)) || (pf = fill_hook(name, d && d->fill_want)))
      return d && d->gdpa(device, name) ? pf : NULL;
   if (!strcmp(name, "vkCmdDispatchBaseKHR"))
      return (PFN_vkVoidFunction)x_CmdDispatchBase;
   if (!strcmp(name, "vkGetDeviceProcAddr"))
      return (PFN_vkVoidFunction)xmx_GetDeviceProcAddr;
   return d ? d->gdpa(device, name) : NULL;
}

EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
xmx_GetDeviceProcAddr(VkDevice device, const char *name)
{
   PFN_vkVoidFunction pf = layer_device_proc(device, name);
   if (pf && xsub_mode() == XSUB_DROP) {
      struct xdevice *d = dev_of(device);
      if (d && d->sub)
         return sub_proc(d, name, pf);
   }
   return pf;
}

/* the layer's function for a name asked through vkGetInstanceProcAddr without XMX_LAYER_SUBMIT_BARRIER, as before
 * that mode */
static PFN_vkVoidFunction
layer_instance_proc(VkInstance instance, const char *name)
{
   HOOK(CreateInstance);
   HOOK(DestroyInstance);
   HOOK(CreateDevice);
   HOOK(EnumerateDeviceExtensionProperties);
   HOOK(GetPhysicalDeviceFeatures2);
   if (!strcmp(name, "vkGetPhysicalDeviceFeatures2KHR"))
      return (PFN_vkVoidFunction)x_GetPhysicalDeviceFeatures2;
   DEVICE_HOOKS;
   /* (the maps first: this function is also asked before the layer has seen any instance) */
   struct xinstance *in = NULL;
   if (instance) {
      call_once(&maps_once, maps_init);
      in = xmap_get(&instances, DKEY(instance));
   }
   PFN_vkVoidFunction pf = tool_hook(name);
   if (!pf)
      pf = fsr_hook(name, in && in->fsr_want);
   if (!pf)
      pf = fill_hook(name, in && in->fill_want);
   if (pf)
      return in && in->gipa(instance, name) ? pf : NULL;
   if (!strcmp(name, "vkGetInstanceProcAddr"))
      return (PFN_vkVoidFunction)xmx_GetInstanceProcAddr;
   if (!strcmp(name, "vkGetDeviceProcAddr"))
      return (PFN_vkVoidFunction)xmx_GetDeviceProcAddr;
   return in ? in->gipa(instance, name) : NULL;
}

EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
xmx_GetInstanceProcAddr(VkInstance instance, const char *name)
{
   PFN_vkVoidFunction pf = layer_instance_proc(instance, name);
   /* (only for the names sub_instance_proc has something for: the loader asks for others before the layer has
    * seen any instance) */
   if (pf && instance && xsub_mode() == XSUB_DROP &&
       (!strncmp(name, "vkCmd", 5) || !strncmp(name, "vkQueueSubmit", 13) || !strcmp(name, "vkCreateCommandPool"))) {
      call_once(&maps_once, maps_init);
      struct xinstance *in = xmap_get(&instances, DKEY(instance));
      if (in && in->sub)
         return sub_instance_proc(name, pf);
   }
   return pf;
}

EXPORT VKAPI_ATTR VkResult VKAPI_CALL
xmx_NegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface *v)
{
   if (v->loaderLayerInterfaceVersion > 2)
      v->loaderLayerInterfaceVersion = 2;
   v->pfnGetInstanceProcAddr = xmx_GetInstanceProcAddr;
   v->pfnGetDeviceProcAddr = xmx_GetDeviceProcAddr;
   v->pfnGetPhysicalDeviceProcAddr = NULL;
   return VK_SUCCESS;
}
