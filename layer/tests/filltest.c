/* filltest.c - a device test and a benchmark of XMX_LAYER_FILL=cs (src/fill.h): is a buffer the same after a
 * vkCmdFillBuffer that the layer records as a compute dispatch as after the driver's own fill, and is the
 * application's state around it untouched? No window.
 *
 *   filltest            runs the cases twice in child processes, (a) with XMX_LAYER_FILL=off and (b) with
 *                       XMX_LAYER_FILL=cs, prints both tables and compares them, and checks in the layer's log of (b)
 *                       that exactly the fills the rules allow were replaced. "RESULT filltest PASS|FAIL ..." and
 *                       exit code 0 or 1. Without the layer in the loader's path both runs test the driver's fill.
 *                       (Both runs name the switch: unset, it is cs for vkd3d-proton and off for everything else.)
 *   filltest cases      one run of the cases in this environment ("CASE <name> PASS|FAIL|SKIP ...")
 *   filltest bench      the benchmark in both modes: GPU time (time stamps) and wall time per fill of the three
 *                       sizes the game has, between compute dispatches and between render passes, medians of 40
 *                       runs, as "RESULT ..." lines in cmdbench's format with mode=driver or mode=cs, then the two
 *                       side by side ("RESULT fillcmp ...")
 *   filltest benchrun   one run of the benchmark in this environment
 *   filltest frames     for the layer's command profile (XMX_LAYER_DRAWPROF_CMDS), which works per present: records
 *                       and submits FILLTEST_FRAMES frames (default 18) of a fixed command list - a pass with two
 *                       draws, XeSS frame generation's three rounds of dispatches and clears, the game's fill
 *                       between two dispatches, a small fill - each followed by a present without a swap chain
 *                       (not valid Vulkan: the layer sees a present, the driver has nothing to show) and a pause of
 *                       FILLTEST_FRAME_MS (default 300). FILLTEST_CTL=<file> is created after a sixth of the
 *                       frames and removed after half of them (the profile's control file <csv>.on)
 *
 * The cases: fills of the sizes Wuthering Waves and XeSS frame generation use (8208648, 4608000 and 7154840 bytes) at
 * offsets 0, 4, 12, 4096 and 65532; sizes around the layer's threshold and around the shader's 64-byte chunks and
 * 4096-byte groups; VK_WHOLE_SIZE, also of a buffer whose size is not a multiple of 4; values other than 0; a
 * device-local buffer, read back through vkCmdCopyBuffer; several fills in one command buffer between dispatches,
 * as XeSS frame generation records them; a fill as the first command; a buffer handle that is destroyed and
 * created again at another address; four threads that record fills into buffers of their own at the same time
 * while buffers are created and destroyed. Every byte of the buffer outside the range must keep its pattern.
 * State: an application compute pipeline with push constants (at byte 0, at byte 16, in two parts, with graphics
 * stages in the range, or none) and two descriptor sets: dispatch, fill, dispatch with nothing bound again, and the
 * second dispatch must add the same number as the first; a draw with graphics push constants and a descriptor set
 * bound before the fill. Order: a fill between two dispatches of one pipeline that read the range, and after a
 * dispatch that writes it, with the barriers vkd3d-proton puts around a native clear. Cases a dispatch must not stand
 * in for: conditional rendering whose predicate fails, a pipeline statistics query, a secondary command buffer, a
 * buffer without the device address usage.
 *
 * Environment: FILLTEST_DEVICE=<index>; FILLTEST_OUT=<folder> for the layer's logs of the two runs (default: the
 * current folder); FILLTEST_RECORD_ONLY=1 records and submits everything but checks no result (a driver without a
 * GPU behind it, e.g. ANV on the no-op DRM shim); FILLTEST_RUNS=<n> timed runs per benchmark variant (default 40);
 * FILLTEST_QUICK=1 a short benchmark; FILLTEST_ONLY=<group>[,<group>...] runs only those groups of cases (sizes,
 * edges, whole, nobda, local, xess, first, state, draw, order, conditional, statistics, secondary, reuse, threads);
 * FILLTEST_MARK=1 prints "@@ <case>" to stderr when a case is done (to find its lines in a driver's debug output,
 * e.g. INTEL_DEBUG=pc); FILLTEST_FRAMES, FILLTEST_FRAME_MS and FILLTEST_CTL for "filltest frames" (above).
 * FILLTEST_ENGINE=<name> is the Vulkan engine name the test gives (default: none; "vkd3d" is the one the layer's
 * default is for: with it, "filltest cases" without XMX_LAYER_FILL must have its fills replaced, and without it not).
 * XMX_LAYER_FILL_MIN is read as the layer reads it, to know which fills it has to replace;
 * XMX_LAYER_FILL_ANY_DRIVER=1 lets the layer replace fills on a driver that is not ANV (lavapipe).
 * Built by tests/build-filltest.sh (gcc, glslangValidator, the Vulkan headers). */
#define _POSIX_C_SOURCE 200809L   /* not _GNU_SOURCE, which makes glibc 2.38 the oldest it runs with */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "filltest_spv.h"   /* generated by build-filltest.sh */

#define CHECK_VK(x)                                                    \
   do {                                                                \
      VkResult r_ = (x);                                               \
      if (r_ != VK_SUCCESS) {                                          \
         printf("FAIL %s = %d (line %d)\n", #x, (int)r_, __LINE__);    \
         exit(2);                                                      \
      }                                                                \
   } while (0)

#define INST_FNS(X) \
   X(CreateInstance) X(EnumeratePhysicalDevices) X(GetPhysicalDeviceProperties2) X(GetPhysicalDeviceFeatures2) \
   X(GetPhysicalDeviceQueueFamilyProperties) X(GetPhysicalDeviceMemoryProperties) \
   X(EnumerateDeviceExtensionProperties) X(CreateDevice) X(GetDeviceProcAddr)
#define DEV_FNS(X) \
   X(GetDeviceQueue) X(CreateCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer) X(EndCommandBuffer) \
   X(QueueSubmit) X(QueueWaitIdle) X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) \
   X(AllocateMemory) X(BindBufferMemory) X(MapMemory) X(CreateImage) X(GetImageMemoryRequirements) \
   X(BindImageMemory) X(CreateImageView) X(CreateShaderModule) X(DestroyShaderModule) \
   X(CreateDescriptorSetLayout) X(CreatePipelineLayout) X(CreateComputePipelines) X(CreateGraphicsPipelines) \
   X(CreateDescriptorPool) X(AllocateDescriptorSets) X(UpdateDescriptorSets) X(CreateQueryPool) \
   X(GetQueryPoolResults) X(CmdBindPipeline) X(CmdBindDescriptorSets) X(CmdPushConstants) X(CmdDispatch) \
   X(CmdFillBuffer) X(CmdCopyBuffer) X(CmdPipelineBarrier2) X(CmdBeginRendering) X(CmdEndRendering) \
   X(CmdSetViewport) X(CmdSetScissor) X(CmdDraw) X(CmdCopyImageToBuffer) X(CmdExecuteCommands) X(CmdBeginQuery) \
   X(CmdEndQuery) X(CmdResetQueryPool) X(CmdWriteTimestamp) X(DeviceWaitIdle) X(DestroyDevice) X(DestroyPipeline) \
   X(GetBufferDeviceAddress)
#define X(n) static PFN_vk##n vk##n;
INST_FNS(X)
DEV_FNS(X)
#undef X
static PFN_vkCmdBeginConditionalRenderingEXT vkCmdBeginConditionalRenderingEXT;
static PFN_vkCmdEndConditionalRenderingEXT vkCmdEndConditionalRenderingEXT;
static PFN_vkResetQueryPool vkResetQueryPool;
static PFN_vkQueuePresentKHR vkQueuePresentKHR;
static bool want_present;                       /* the frames mode: VK_KHR_surface and VK_KHR_swapchain enabled */

static VkInstance inst;
static VkPhysicalDevice pd;
static VkDevice dev;
static VkQueue queue;
static uint32_t qfam;
static VkCommandPool pool;
static VkCommandBuffer cb, cb2;                 /* a primary and a secondary one */
static VkPhysicalDeviceMemoryProperties mp;
static VkPhysicalDeviceProperties2 props = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
static VkPhysicalDeviceDriverProperties drv = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
static bool has_cond, has_stats, has_host_reset, record_only, quick;
static uint64_t fill_min = 65536;               /* XMX_LAYER_FILL_MIN, as the layer reads it */
static int runs = 40;

/* ---- buffers ---- */
struct tbuf {
   VkBuffer b;
   VkDeviceSize size;
   uint32_t *map;     /* NULL: not mapped (checked through a copy) */
   bool bda;          /* created with the device address usage: the layer may replace its fills */
};

static uint32_t
memory_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid)
{
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
      if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want &&
          !(mp.memoryTypes[i].propertyFlags & avoid))
         return i;
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
      if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want)
         return i;
   printf("FAIL no memory type for 0x%x\n", (unsigned)want);
   exit(2);
}

static const VkMemoryAllocateFlagsInfo bda_alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, NULL,
                                                     VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT, 0 };

/* host: memory the test maps; else device-local memory that is not host-visible where the driver has such a type */
static struct tbuf
make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, bool bda, bool host)
{
   struct tbuf t = { .size = size, .bda = bda };
   const VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
                                    .usage = usage | (bda ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0) };
   CHECK_VK(vkCreateBuffer(dev, &bci, NULL, &t.b));
   VkMemoryRequirements mr;
   vkGetBufferMemoryRequirements(dev, t.b, &mr);
   const VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = bda ? &bda_alloc : NULL, .allocationSize = mr.size,
      .memoryTypeIndex = host ? memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                               VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)
                              : memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT),
   };
   VkDeviceMemory mem;
   CHECK_VK(vkAllocateMemory(dev, &mai, NULL, &mem));
   CHECK_VK(vkBindBufferMemory(dev, t.b, mem, 0));
   if (host) {
      void *m;
      CHECK_VK(vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, &m));
      t.map = m;
   }
   return t;
}

/* the pattern of a test buffer: word i, and 0x5a in the bytes after the last whole word */
#define PAT(i) (0xa5000000u | (((uint32_t)(i) * 2654435761u) >> 8))
static void
pattern(uint32_t *m, VkDeviceSize size)
{
   const size_t words = size / 4;
   for (size_t i = 0; i < words; i++)
      m[i] = PAT(i);
   memset((uint8_t *)m + words * 4, 0x5a, size & 3);
}

/* what the fills of a case make of a buffer */
struct range {
   VkDeviceSize off, bytes;
   uint32_t value;
};
static uint32_t *expected;   /* scratch, as large as the largest test buffer */

/* the number of wrong words (and bytes after the last word); *first: the first one's index */
static size_t
verify(const uint32_t *m, VkDeviceSize size, const struct range *r, unsigned nr, size_t *first)
{
   const size_t words = size / 4;
   pattern(expected, size);
   for (unsigned k = 0; k < nr; k++)
      for (size_t i = r[k].off / 4; i < (r[k].off + r[k].bytes) / 4; i++)
         expected[i] = r[k].value;
   size_t bad = 0;
   for (size_t i = 0; i < words; i++)
      if (m[i] != expected[i] && !bad++)
         *first = i;
   for (size_t i = words * 4; i < size; i++)
      if (((const uint8_t *)m)[i] != 0x5a && !bad++)
         *first = i / 4;
   return bad;
}

/* ---- the results ---- */
static int ncases, nfailed;
static uint64_t exp_fills, exp_cs;   /* vkCmdFillBuffer calls so far, and those the layer has to replace */

static bool mark;   /* FILLTEST_MARK */

static void __attribute__((format(printf, 3, 4)))
result(const char *name, int ok, const char *fmt, ...)
{
   if (mark) {
      fprintf(stderr, "@@ %s\n", name);
      fflush(stderr);
   }
   char detail[200];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(detail, sizeof(detail), fmt, ap);
   va_end(ap);
   ncases++;
   if (ok == 0)
      nfailed++;
   /* (what follows " # " is not compared between the two runs: the detail of a case that is not counted) */
   printf("CASE %-46s %s%s%s\n", name, record_only ? "RECORDED" : ok < 0 ? "SKIP" : ok ? "PASS" : "FAIL",
          ok < 0 ? " # " : " ", record_only ? "" : detail);
   fflush(stdout);
}

/* ---- commands ---- */
static void
begin(void)
{
   const VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
   CHECK_VK(vkBeginCommandBuffer(cb, &bi));
}

static void
submit(void)
{
   CHECK_VK(vkEndCommandBuffer(cb));
   const VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
   CHECK_VK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
   CHECK_VK(vkQueueWaitIdle(queue));
}

static void
barrier(VkCommandBuffer c, VkPipelineStageFlags2 ss, VkAccessFlags2 sa, VkPipelineStageFlags2 ds, VkAccessFlags2 da)
{
   const VkMemoryBarrier2 b = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = ss, .srcAccessMask = sa,
                                .dstStageMask = ds, .dstAccessMask = da };
   const VkDependencyInfo di = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1,
                                 .pMemoryBarriers = &b };
   vkCmdPipelineBarrier2(c, &di);
}

/* The barriers vkd3d-proton records around a native clear of a buffer in the UNORDERED_ACCESS state: its shader
 * stages to the CLEAR stage before it, and back after it. */
#define ST_SHADERS (VK_PIPELINE_STAGE_2_PRE_RASTERIZATION_SHADERS_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | \
                    VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT)
static void
barrier_to_clear(VkCommandBuffer c)
{
   barrier(c, ST_SHADERS, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_2_CLEAR_BIT,
           VK_ACCESS_2_TRANSFER_WRITE_BIT);
}

static void
barrier_from_clear(VkCommandBuffer c)
{
   barrier(c, VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, ST_SHADERS,
           VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
}

/* a fill; replaceable: nothing in the command buffer forbids the layer to replace it */
static void
fill(VkCommandBuffer c, const struct tbuf *t, VkDeviceSize off, VkDeviceSize size, uint32_t value, bool replaceable)
{
   vkCmdFillBuffer(c, t->b, off, size, value);
   const VkDeviceSize bytes = size == VK_WHOLE_SIZE ? (t->size - off) & ~(VkDeviceSize)3 : size;
   const uint64_t groups = (bytes / 4 + 1023) / 1024;
   exp_fills++;
   if (replaceable && t->bda && bytes && bytes >= fill_min &&
       groups <= props.properties.limits.maxComputeWorkGroupCount[0])
      exp_cs++;
}

/* ---- the test's objects ---- */
#define X_SIZE 23134208u            /* XeSS frame generation's buffer: it fills 8208648 bytes at 0 and 4608000 at 18481152 */
#define G_SIZE (32u << 20)          /* the game's: 7154840 bytes at 524288 */
#define W_SIZE ((1u << 20) + 2)     /* a size that is not a multiple of 4 */
#define IMG 64u
static struct tbuf X, G, W, N, D, S, ubo, res, cnt, pred, readback;
static VkDescriptorSetLayout dl_ubo, dl_res, dl_scan;
static VkDescriptorSet ds_ubo, ds_res, ds_scan;
/* the application's compute pipelines: 0 push constants at byte 0, 1 at byte 16, 2 none, 3 at byte 0 in a range that
 * also has the graphics stages, 4 at byte 0 of a 32-byte range (pushed in two parts) */
#define NSTATE 5
static VkPipelineLayout l_state[NSTATE], l_scan, l_gfx[2], l_model;
static VkPipeline p_state[NSTATE], p_scan, p_write, p_gfx[2], p_model;
static bool model_bad[NSTATE], model_order_bad[2];   /* the driver fails a sequence the test records itself */
static VkImage image;
static VkImageView image_view;
static VkQueryPool stat_pool, ts_pool;
static const uint32_t ubo_data[4] = { 7, 5, 200, 0 };

static VkShaderModule
module(const uint32_t *code, size_t bytes)
{
   const VkShaderModuleCreateInfo mi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = bytes,
                                         .pCode = code };
   VkShaderModule m;
   CHECK_VK(vkCreateShaderModule(dev, &mi, NULL, &m));
   return m;
}

static VkPipelineLayout
layout(uint32_t nsets, const VkDescriptorSetLayout *sets, VkShaderStageFlags stages, uint32_t off, uint32_t size)
{
   const VkPushConstantRange r = { stages, off, size };
   const VkPipelineLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                           .setLayoutCount = nsets, .pSetLayouts = sets,
                                           .pushConstantRangeCount = size ? 1 : 0, .pPushConstantRanges = &r };
   VkPipelineLayout l;
   CHECK_VK(vkCreatePipelineLayout(dev, &li, NULL, &l));
   return l;
}

/* the shader module is destroyed right after the pipeline is created, as vkd3d-proton does */
static VkPipeline
compute_pipeline(VkPipelineLayout l, const uint32_t *code, size_t bytes)
{
   const VkShaderModule m = module(code, bytes);
   const VkComputePipelineCreateInfo ci = {
      .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
      .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                 .module = m, .pName = "main" },
      .layout = l,
   };
   VkPipeline p;
   CHECK_VK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, NULL, &p));
   vkDestroyShaderModule(dev, m, NULL);
   return p;
}

static VkPipeline
graphics_pipeline(VkPipelineLayout l, const uint32_t *fs, size_t fs_bytes)
{
   const VkShaderModule vsm = module(filltest_vert, sizeof(filltest_vert)), fsm = module(fs, fs_bytes);
   const VkPipelineShaderStageCreateInfo st[2] = {
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
        .module = vsm, .pName = "main" },
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
        .module = fsm, .pName = "main" },
   };
   const VkPipelineVertexInputStateCreateInfo vis = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
   const VkPipelineInputAssemblyStateCreateInfo ias = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
   const VkPipelineViewportStateCreateInfo vps = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                                   .viewportCount = 1, .scissorCount = 1 };
   const VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                       .polygonMode = VK_POLYGON_MODE_FILL,
                                                       .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1.0f };
   const VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                     .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
   const VkPipelineColorBlendAttachmentState cba = { .colorWriteMask = 0xf };
   const VkPipelineColorBlendStateCreateInfo cbs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                                     .attachmentCount = 1, .pAttachments = &cba };
   const VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
   const VkPipelineDynamicStateCreateInfo dys = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                                  .dynamicStateCount = 2, .pDynamicStates = dyn };
   const VkFormat fmt = VK_FORMAT_R8G8B8A8_UNORM;
   const VkPipelineRenderingCreateInfo pri = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                               .colorAttachmentCount = 1, .pColorAttachmentFormats = &fmt };
   const VkGraphicsPipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &pri,
                                             .stageCount = 2, .pStages = st, .pVertexInputState = &vis,
                                             .pInputAssemblyState = &ias, .pViewportState = &vps,
                                             .pRasterizationState = &rs, .pMultisampleState = &ms,
                                             .pColorBlendState = &cbs, .pDynamicState = &dys, .layout = l };
   VkPipeline p;
   CHECK_VK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &ci, NULL, &p));
   vkDestroyShaderModule(dev, vsm, NULL);
   vkDestroyShaderModule(dev, fsm, NULL);
   return p;
}

static VkDescriptorSetLayout
set_layout(uint32_t n, VkDescriptorType type, VkShaderStageFlags stages)
{
   VkDescriptorSetLayoutBinding b[2];
   for (uint32_t i = 0; i < n; i++)
      b[i] = (VkDescriptorSetLayoutBinding){ i, type, 1, stages, NULL };
   const VkDescriptorSetLayoutCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                .bindingCount = n, .pBindings = b };
   VkDescriptorSetLayout l;
   CHECK_VK(vkCreateDescriptorSetLayout(dev, &ci, NULL, &l));
   return l;
}

static void
write_set(VkDescriptorSet s, uint32_t binding, VkDescriptorType type, VkBuffer b, VkDeviceSize off, VkDeviceSize range)
{
   const VkDescriptorBufferInfo bi = { b, off, range };
   const VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s,
                                    .dstBinding = binding, .descriptorCount = 1, .descriptorType = type,
                                    .pBufferInfo = &bi };
   vkUpdateDescriptorSets(dev, 1, &w, 0, NULL);
}

static void
make_objects(void)
{
   const VkBufferUsageFlags all = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                  VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
   X = make_buffer(X_SIZE, all, true, true);
   G = make_buffer(G_SIZE, all, true, true);
   W = make_buffer(W_SIZE, all, true, true);
   N = make_buffer(1u << 20, all, false, true);        /* no device address */
   D = make_buffer(X_SIZE, all, true, false);          /* device-local */
   S = make_buffer(X_SIZE, all, false, true);          /* the staging buffer for D */
   ubo = make_buffer(16, all, false, true);
   res = make_buffer(256, all, false, true);
   cnt = make_buffer(16, all, false, true);
   readback = make_buffer(IMG * IMG * 4, all, false, true);
   memcpy(ubo.map, ubo_data, sizeof(ubo_data));
   expected = malloc(G_SIZE);
   if (has_cond) {
      pred = make_buffer(16, VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT, false, true);
      memset(pred.map, 0, 16);   /* the predicate fails */
   }

   dl_ubo = set_layout(1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_SHADER_STAGE_ALL);
   dl_res = set_layout(1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_SHADER_STAGE_COMPUTE_BIT);
   dl_scan = set_layout(2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_SHADER_STAGE_COMPUTE_BIT);
   const VkDescriptorPoolSize sizes[2] = { { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4 },
                                           { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8 } };
   const VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 4,
                                            .poolSizeCount = 2, .pPoolSizes = sizes };
   VkDescriptorPool dp;
   CHECK_VK(vkCreateDescriptorPool(dev, &dpi, NULL, &dp));
   const VkDescriptorSetLayout dls[3] = { dl_ubo, dl_res, dl_scan };
   VkDescriptorSet sets[3];
   const VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                             .descriptorPool = dp, .descriptorSetCount = 3, .pSetLayouts = dls };
   CHECK_VK(vkAllocateDescriptorSets(dev, &dai, sets));
   ds_ubo = sets[0];
   ds_res = sets[1];
   ds_scan = sets[2];
   write_set(ds_ubo, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, ubo.b, 0, 16);
   write_set(ds_res, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, res.b, 0, 256);
   write_set(ds_scan, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, X.b, 0, VK_WHOLE_SIZE);
   write_set(ds_scan, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, cnt.b, 0, 16);

   const VkDescriptorSetLayout st_sets[2] = { dl_ubo, dl_res };
   const VkShaderStageFlags c = VK_SHADER_STAGE_COMPUTE_BIT;
   const VkShaderStageFlags g = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
   l_state[0] = layout(2, st_sets, c, 0, 16);
   l_state[1] = layout(2, st_sets, c, 16, 16);
   l_state[2] = layout(2, st_sets, 0, 0, 0);
   l_state[3] = layout(2, st_sets, c | g, 0, 32);
   l_state[4] = layout(2, st_sets, c, 0, 32);
   p_state[0] = compute_pipeline(l_state[0], filltest_state_pc0, sizeof(filltest_state_pc0));
   p_state[1] = compute_pipeline(l_state[1], filltest_state_pc16, sizeof(filltest_state_pc16));
   p_state[2] = compute_pipeline(l_state[2], filltest_state_nopc, sizeof(filltest_state_nopc));
   p_state[3] = compute_pipeline(l_state[3], filltest_state_pc0, sizeof(filltest_state_pc0));
   p_state[4] = compute_pipeline(l_state[4], filltest_state_pc0, sizeof(filltest_state_pc0));
   l_scan = layout(1, &dl_scan, c, 0, 12);
   p_scan = compute_pipeline(l_scan, filltest_scan, sizeof(filltest_scan));
   p_write = compute_pipeline(l_scan, filltest_write, sizeof(filltest_write));
   /* the layer's fill pipeline, made by the test: 16 bytes of compute push constants, no descriptor set */
   l_model = layout(0, NULL, c, 0, 16);
   p_model = compute_pipeline(l_model, filltest_model, sizeof(filltest_model));
   l_gfx[0] = layout(1, &dl_ubo, g, 16, 16);
   l_gfx[1] = layout(1, &dl_ubo, g, 0, 16);
   p_gfx[0] = graphics_pipeline(l_gfx[0], filltest_frag_pc16, sizeof(filltest_frag_pc16));
   p_gfx[1] = graphics_pipeline(l_gfx[1], filltest_frag_pc0, sizeof(filltest_frag_pc0));

   const VkImageCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                                   .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = { IMG, IMG, 1 }, .mipLevels = 1,
                                   .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                                   .tiling = VK_IMAGE_TILING_OPTIMAL,
                                   .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT };
   CHECK_VK(vkCreateImage(dev, &ici, NULL, &image));
   VkMemoryRequirements mr;
   vkGetImageMemoryRequirements(dev, image, &mr);
   const VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                                      .memoryTypeIndex = memory_type(mr.memoryTypeBits,
                                                                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0) };
   VkDeviceMemory mem;
   CHECK_VK(vkAllocateMemory(dev, &mai, NULL, &mem));
   CHECK_VK(vkBindImageMemory(dev, image, mem, 0));
   const VkImageViewCreateInfo vci = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image,
                                       .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
                                       .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
   CHECK_VK(vkCreateImageView(dev, &vci, NULL, &image_view));
   /* the image stays in the GENERAL layout */
   begin();
   const VkImageMemoryBarrier2 ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                                      .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                      .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                                      .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = image,
                                      .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
   const VkDependencyInfo di = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1,
                                 .pImageMemoryBarriers = &ib };
   vkCmdPipelineBarrier2(cb, &di);
   submit();

   if (has_stats) {
      const VkQueryPoolCreateInfo qi = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                         .queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS, .queryCount = 2,
                                         .pipelineStatistics =
                                            VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT };
      CHECK_VK(vkCreateQueryPool(dev, &qi, NULL, &stat_pool));
   }
}

/* at the end: the pipelines, then the device (the layer then writes its counters into its log) */
static void
destroy_all(void)
{
   vkDeviceWaitIdle(dev);
   for (int k = 0; k < NSTATE; k++)
      vkDestroyPipeline(dev, p_state[k], NULL);
   vkDestroyPipeline(dev, p_scan, NULL);
   vkDestroyPipeline(dev, p_write, NULL);
   vkDestroyPipeline(dev, p_gfx[0], NULL);
   vkDestroyPipeline(dev, p_gfx[1], NULL);
   vkDestroyPipeline(dev, p_model, NULL);
   vkDestroyDevice(dev, NULL);
}

/* ---- recording helpers ---- */
/* the application's compute state of variant k, pushed and bound */
static const uint32_t state_pc[8] = { 11, 22, 3, 0, 99, 98, 97, 96 };
static void
bind_state(VkCommandBuffer c, int k)
{
   const uint32_t *pc = state_pc;
   const VkDescriptorSet sets[2] = { ds_ubo, ds_res };
   vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, p_state[k]);
   vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, l_state[k], 0, 2, sets, 0, NULL);
   const VkShaderStageFlags cs = VK_SHADER_STAGE_COMPUTE_BIT;
   switch (k) {
   case 0: vkCmdPushConstants(c, l_state[0], cs, 0, 16, pc); break;
   case 1: vkCmdPushConstants(c, l_state[1], cs, 16, 16, pc); break;
   case 2: break;
   case 3:
      vkCmdPushConstants(c, l_state[3], cs | VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32, pc);
      break;
   case 4:
      vkCmdPushConstants(c, l_state[4], cs, 0, 8, pc);
      vkCmdPushConstants(c, l_state[4], cs, 8, 16, pc + 2);
      break;
   }
}
/* what one dispatch of variant k adds, and to which word of `res` */
#define STATE_ADD(k) ((k) == 2 ? 7u : 7u + 11u * 3u + 22u)
#define STATE_SLOT(k) ((k) == 2 ? 5u : 3u)

/* The "model" of a replaced fill: the test records what the layer records (src/layer.c, fill_emit) - its barriers,
 * its pipeline with the address, word count and value pushed, the dispatch, then the application's pipeline bound
 * again and, if the application pushed them, its compute push constants of bytes 0 to 15. A case that fails with
 * the model fails by the driver, not by the layer. */
static void
model_fill(VkCommandBuffer c, const struct tbuf *t, VkDeviceSize off, VkDeviceSize bytes, uint32_t value,
           VkPipeline app, const uint32_t *app_pc)
{
   const VkBufferDeviceAddressInfo ai = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = t->b };
   const struct { uint64_t addr; uint32_t words, value; } pc = { vkGetBufferDeviceAddress(dev, &ai) + off,
                                                                 (uint32_t)(bytes / 4), value };
   barrier(c, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
           VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT);
   vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, p_model);
   vkCmdPushConstants(c, l_model, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, &pc);
   vkCmdDispatch(c, (uint32_t)((bytes / 4 + 1023) / 1024), 1, 1);
   barrier(c, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT,
           VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0);
   if (app != VK_NULL_HANDLE)
      vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, app);
   if (app_pc)
      vkCmdPushConstants(c, l_model, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, app_pc);
}

static void
rendering(VkCommandBuffer c, int draws)
{
   const VkRenderingAttachmentInfo ca = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                          .imageView = image_view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                          .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                          .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
   const VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, { IMG, IMG } },
                                .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca };
   vkCmdBeginRendering(c, &ri);
   for (int i = 0; i < draws; i++)
      vkCmdDraw(c, 3, 1, 0, 0);
   vkCmdEndRendering(c);
}

static void
graphics_state(VkCommandBuffer c, int g, const float *color)
{
   const VkViewport vp = { 0, 0, (float)IMG, (float)IMG, 0, 1 };
   const VkRect2D sc = { { 0, 0 }, { IMG, IMG } };
   vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, p_gfx[g]);
   vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, l_gfx[g], 0, 1, &ds_ubo, 0, NULL);
   vkCmdPushConstants(c, l_gfx[g], VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, g ? 0 : 16, 16, color);
   vkCmdSetViewport(c, 0, 1, &vp);
   vkCmdSetScissor(c, 0, 1, &sc);
}

/* ---- the cases ---- */
/* the buffer of a case against its fills, then the case's own check (verdict: 1 passed, 0 failed, -1 not counted) */
static void
check_buffer(const char *name, const struct tbuf *t, const struct range *r, unsigned nr, int verdict,
             const char *more)
{
   size_t first = 0;
   const size_t bad = record_only ? 0 : verify(t->map, t->size, r, nr, &first);
   if (bad)
      result(name, 0, "%zu wrong words, the first at byte %zu: 0x%08x, expected 0x%08x", bad, first * 4,
             t->map[first], expected[first]);
   else
      result(name, verdict, "%s", more);
}

/* one fill as the only command of a command buffer */
static void
case_plain(struct tbuf *t, const char *tname, VkDeviceSize off, VkDeviceSize size, uint32_t value)
{
   char name[80], what[80];
   if (size == VK_WHOLE_SIZE)
      snprintf(name, sizeof(name), "fill %s whole @%llu 0x%08x", tname, (unsigned long long)off, value);
   else
      snprintf(name, sizeof(name), "fill %s %llu @%llu 0x%08x", tname, (unsigned long long)size,
               (unsigned long long)off, value);
   const VkDeviceSize bytes = size == VK_WHOLE_SIZE ? (t->size - off) & ~(VkDeviceSize)3 : size;
   pattern(t->map, t->size);
   begin();
   fill(cb, t, off, size, value, true);
   submit();
   const struct range r = { off, bytes, value };
   snprintf(what, sizeof(what), "%llu bytes", (unsigned long long)bytes);
   check_buffer(name, t, &r, 1, true, what);
}

/* a device-local buffer: the pattern comes through a copy, the fill is read back through a copy */
static void
case_device_local(VkDeviceSize off, VkDeviceSize size, uint32_t value)
{
   char name[80];
   snprintf(name, sizeof(name), "device-local, copy, fill %llu @%llu, copy", (unsigned long long)size,
            (unsigned long long)off);
   const VkBufferCopy whole = { 0, 0, X_SIZE };
   const VkPipelineStageFlags2 copy = VK_PIPELINE_STAGE_2_COPY_BIT, clear = VK_PIPELINE_STAGE_2_CLEAR_BIT;
   pattern(S.map, S.size);
   begin();
   vkCmdCopyBuffer(cb, S.b, D.b, 1, &whole);
   barrier(cb, copy, VK_ACCESS_2_TRANSFER_WRITE_BIT, clear, VK_ACCESS_2_TRANSFER_WRITE_BIT);
   fill(cb, &D, off, size, value, true);
   barrier(cb, copy | clear, VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT, copy,
           VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT);
   vkCmdCopyBuffer(cb, D.b, S.b, 1, &whole);
   submit();
   const struct range r = { off, size, value };
   check_buffer(name, &S, &r, 1, true, "read back through vkCmdCopyBuffer");
}

/* XeSS frame generation's command list: for each of three generated frames a dispatch, the two clears of its
 * buffer, more dispatches */
static void
case_xess(void)
{
   pattern(X.map, X.size);
   memset(res.map, 0, 256);
   begin();
   for (int i = 0; i < 3; i++) {
      bind_state(cb, 0);
      vkCmdDispatch(cb, 1, 1, 1);
      barrier_to_clear(cb);
      fill(cb, &X, 0, 8208648, 0, true);
      fill(cb, &X, 18481152, 4608000, 0, true);
      barrier_from_clear(cb);
      bind_state(cb, 1);
      vkCmdDispatch(cb, 1, 1, 1);
      barrier(cb, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT,
              VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
   }
   submit();
   const struct range r[2] = { { 0, 8208648, 0 }, { 18481152, 4608000, 0 } };
   const uint32_t want = 6 * STATE_ADD(0);
   char what[80];
   snprintf(what, sizeof(what), "the six dispatches added %u (expected %u)", res.map[3], want);
   check_buffer("XeSS-FG: 3 x (dispatch, 2 fills, dispatch)", &X, r, 2, record_only || res.map[3] == want, what);
}

/* The verdict of a case that also exists as a model. A model that fails is the driver's failure: the test's failure
 * on ANV, whose behaviour the layer is written for, and only noted on another driver (-1), where the same case with
 * the layer's fill is then not counted either. */
static int
state_verdict(bool good, bool model, bool *bad)
{
   const bool anv = drv.driverID == VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA;
   if (model) {
      *bad = !good;
      return good ? 1 : anv ? 0 : -1;
   }
   return *bad && !anv ? -1 : good;
}

/* Dispatch, fill, dispatch with nothing bound again: the second dispatch runs the application's pipeline with the
 * application's push constants and descriptor sets, so both add the same number. */
static void
case_state(int k, const char *what_state, bool model)
{
   char name[80], what[160];
   snprintf(name, sizeof(name), "%s: dispatch, fill, dispatch; %s", model ? "model" : "state", what_state);
   pattern(G.map, G.size);
   memset(res.map, 0, 256);
   begin();
   bind_state(cb, k);
   vkCmdDispatch(cb, 1, 1, 1);
   barrier(cb, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT,
           VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
   if (model)   /* (the application pushed bytes 0 to 15 in every variant but 1 and 2) */
      model_fill(cb, &G, 524288, 7154840, 0, p_state[k], k == 1 || k == 2 ? NULL : state_pc);
   else
      fill(cb, &G, 524288, 7154840, 0, true);
   vkCmdDispatch(cb, 1, 1, 1);
   submit();
   const struct range r = { 524288, 7154840, 0 };
   const uint32_t got = res.map[STATE_SLOT(k)], want = 2 * STATE_ADD(k);
   char others[60] = "";   /* a dispatch with other push constants adds to another word */
   for (unsigned i = 0; i < 64; i++)
      if (i != STATE_SLOT(k) && res.map[i] != 0)
         snprintf(others + strlen(others), sizeof(others) - strlen(others), ", word %u is %u", i, res.map[i]);
   snprintf(what, sizeof(what), "the two dispatches added %u (expected %u)%s", got, want, others);
   check_buffer(name, &G, &r, 1, state_verdict(record_only || (got == want && !others[0]), model, &model_bad[k]),
                what);
}

/* a fill as the first command, then the application binds its state and dispatches */
static void
case_first(void)
{
   char what[80];
   pattern(X.map, X.size);
   memset(res.map, 0, 256);
   begin();
   fill(cb, &X, 4096, 4608000, 0x01010101, true);
   bind_state(cb, 0);
   vkCmdDispatch(cb, 1, 1, 1);
   submit();
   const struct range r = { 4096, 4608000, 0x01010101 };
   snprintf(what, sizeof(what), "the dispatch added %u (expected %u)", res.map[3], STATE_ADD(0));
   check_buffer("fill first, then bind and dispatch", &X, &r, 1, record_only || res.map[3] == STATE_ADD(0), what);
}

/* Graphics state bound before a fill is the state of the draw after it: pipeline, descriptor set, viewport and the
 * graphics push constants (g 0: at byte 16, next to compute push constants at byte 0; g 1: at byte 0, where the
 * compute stage has other values - only on a driver that keeps the push constants of the two bind points apart). */
static void
case_draw(int g)
{
   static const float color[4] = { 51 / 255.0f, 102 / 255.0f, 153 / 255.0f, 0 };
   const char *name = g ? "draw after a fill, graphics push constants at byte 0"
                        : "draw after a fill, graphics push constants at byte 16";
   if (g && drv.driverID != VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA) {
      result(name, -1, "this driver keeps one block of push constants for all stages");
      return;
   }
   pattern(X.map, X.size);
   memset(readback.map, 0, IMG * IMG * 4);
   begin();
   graphics_state(cb, g, color);
   rendering(cb, 1);
   bind_state(cb, 0);
   vkCmdDispatch(cb, 1, 1, 1);
   fill(cb, &X, 12, 7154840, 0, true);
   rendering(cb, 1);
   barrier(cb, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
           VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
   const VkBufferImageCopy bic = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                   .imageExtent = { IMG, IMG, 1 } };
   vkCmdCopyImageToBuffer(cb, image, VK_IMAGE_LAYOUT_GENERAL, readback.b, 1, &bic);
   submit();
   uint32_t bad = 0;
   for (uint32_t i = 0; i < IMG * IMG; i++)
      bad += readback.map[i] != 0xc8996633u;   /* R 51, G 102, B 153 from the push constants, A 200 from the buffer */
   char what[80];
   snprintf(what, sizeof(what), "%u of %u pixels wrong (first pixel 0x%08x, expected 0xc8996633)", bad, IMG * IMG,
            readback.map[0]);
   const struct range r = { 12, 7154840, 0 };
   check_buffer(name, &X, &r, 1, record_only || !bad, what);
}

/* A fill between two dispatches of one pipeline that read the range (write 0), or after a dispatch that writes it
 * (write 1), with vkd3d-proton's barriers. The first scan has to see the range before the fill, the second after it. */
static void
case_order(int write, bool model)
{
   const VkDeviceSize off = 4096, bytes = 8208648;
   const uint32_t n = (uint32_t)(bytes / 4), value = 0xdeadbeef, groups = (n + 1023) / 1024;
   const uint32_t pc[4] = { n, value, (uint32_t)(off / 4), 0 };   /* (12 bytes pushed; the model pushes 16 again) */
   pattern(X.map, X.size);
   if (write)   /* the range is not the pattern before the writing dispatch */
      memset((uint8_t *)X.map + off, 0, bytes);
   memset(cnt.map, 0, 16);
   write_set(ds_scan, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, X.b, off, bytes);
   begin();
   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, write ? p_write : p_scan);
   vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, l_scan, 0, 1, &ds_scan, 0, NULL);
   vkCmdPushConstants(cb, l_scan, VK_SHADER_STAGE_COMPUTE_BIT, 0, 12, pc);
   vkCmdDispatch(cb, groups, 1, 1);
   barrier_to_clear(cb);
   if (model)
      model_fill(cb, &X, off, bytes, value, write ? p_write : p_scan, pc);
   else
      fill(cb, &X, off, bytes, value, true);
   barrier_from_clear(cb);
   if (write)
      vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p_scan);
   vkCmdDispatch(cb, groups, 1, 1);
   submit();
   const struct range r = { off, bytes, value };
   const uint32_t want0 = write ? 0 : n;
   char what[120];
   snprintf(what, sizeof(what), "scans counted %u pattern words (expected %u) and %u filled words (expected %u)",
            cnt.map[0], want0, cnt.map[1], n);
   char name[80];
   snprintf(name, sizeof(name), "%s: %s", model ? "model" : "order",
            write ? "dispatch writing the range, fill, scan" : "scan, fill, scan (one pipeline)");
   check_buffer(name, &X, &r, 1,
                state_verdict(record_only || (cnt.map[0] == want0 && cnt.map[1] == n), model, &model_order_bad[write]),
                what);
}

/* conditional rendering whose predicate fails discards the dispatch, never the fill */
static void
case_conditional(void)
{
   const char *name = "conditional rendering (predicate fails): fill not discarded";
   if (!has_cond) {
      result(name, -1, "no VK_EXT_conditional_rendering");
      return;
   }
   pattern(X.map, X.size);
   memset(res.map, 0, 256);
   begin();
   bind_state(cb, 0);
   const VkConditionalRenderingBeginInfoEXT ci = { .sType = VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT,
                                                   .buffer = pred.b };
   vkCmdBeginConditionalRenderingEXT(cb, &ci);
   vkCmdDispatch(cb, 1, 1, 1);                      /* discarded */
   fill(cb, &X, 0, 4608000, 0x7f7f7f7f, false);
   vkCmdEndConditionalRenderingEXT(cb);
   barrier(cb, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT,
           VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
   vkCmdDispatch(cb, 1, 1, 1);
   fill(cb, &X, 8388608, 4608000, 0x7f7f7f7f, true);
   submit();
   const struct range r[2] = { { 0, 4608000, 0x7f7f7f7f }, { 8388608, 4608000, 0x7f7f7f7f } };
   char what[80];
   snprintf(what, sizeof(what), "the dispatches added %u (expected %u: one discarded)", res.map[3], STATE_ADD(0));
   check_buffer(name, &X, r, 2, record_only || res.map[3] == STATE_ADD(0), what);
}

/* a fill inside a pipeline statistics query: no compute shader invocation may be counted for it by the layer */
static void
case_statistics(void)
{
   const char *name = "pipeline statistics query around a fill";
   if (!has_stats) {
      result(name, -1, "no pipeline statistics queries");
      return;
   }
   pattern(X.map, X.size);
   begin();
   vkCmdResetQueryPool(cb, stat_pool, 0, 2);
   vkCmdBeginQuery(cb, stat_pool, 0, 0);
   fill(cb, &X, 0, 8208648, 0, false);
   vkCmdEndQuery(cb, stat_pool, 0);
   bind_state(cb, 0);
   vkCmdBeginQuery(cb, stat_pool, 1, 0);
   vkCmdDispatch(cb, 1, 1, 1);
   vkCmdEndQuery(cb, stat_pool, 1);
   fill(cb, &X, 8388608, 4608000, 0, true);
   submit();
   uint64_t q[2] = { 0, 0 };
   if (!record_only)
      CHECK_VK(vkGetQueryPoolResults(dev, stat_pool, 0, 2, sizeof(q), q, 8, VK_QUERY_RESULT_64_BIT |
                                                                              VK_QUERY_RESULT_WAIT_BIT));
   const struct range r[2] = { { 0, 8208648, 0 }, { 8388608, 4608000, 0 } };
   char what[100];
   snprintf(what, sizeof(what), "compute invocations counted: %llu around the fill, %llu around one dispatch",
            (unsigned long long)q[0], (unsigned long long)q[1]);
   check_buffer(name, &X, r, 2, record_only || q[1] >= 1, what);
}

static void
case_secondary(void)
{
   pattern(X.map, X.size);
   const VkCommandBufferInheritanceInfo ii = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO };
   const VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                         .pInheritanceInfo = &ii };
   CHECK_VK(vkBeginCommandBuffer(cb2, &bi));
   fill(cb2, &X, 65532, 7154840, 0x3c3c3c3c, false);
   CHECK_VK(vkEndCommandBuffer(cb2));
   begin();
   vkCmdExecuteCommands(cb, 1, &cb2);
   submit();
   const struct range r = { 65532, 7154840, 0x3c3c3c3c };
   check_buffer("fill in a secondary command buffer", &X, &r, 1, true, "");
}

/* A buffer is destroyed and another created, which may get the same handle: the layer must not use the old one's
 * address or size. Six buffers of different sizes at different offsets of one allocation. */
static void
case_reuse(void)
{
   const VkDeviceSize block = 16u << 20;
   VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 1u << 20,
                              .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                       VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT };
   VkBuffer b;
   CHECK_VK(vkCreateBuffer(dev, &bci, NULL, &b));
   VkMemoryRequirements mr;
   vkGetBufferMemoryRequirements(dev, b, &mr);
   vkDestroyBuffer(dev, b, NULL);
   const VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &bda_alloc,
                                      .allocationSize = block,
                                      .memoryTypeIndex = memory_type(mr.memoryTypeBits,
                                                                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0) };
   VkDeviceMemory mem;
   void *m;
   CHECK_VK(vkAllocateMemory(dev, &mai, NULL, &mem));
   CHECK_VK(vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, &m));
   size_t bad = 0, first = 0;
   for (unsigned k = 0; k < 6; k++) {
      const VkDeviceSize size = (1u << 20) + k * 262144u + (k & 1 ? 4 : 0);
      const VkDeviceSize at = (VkDeviceSize)(5 - k) * (2u << 20);      /* multiples of 2 MiB, going down */
      struct tbuf t = { .size = size, .bda = true };
      bci.size = size;
      CHECK_VK(vkCreateBuffer(dev, &bci, NULL, &t.b));
      vkGetBufferMemoryRequirements(dev, t.b, &mr);
      CHECK_VK(vkBindBufferMemory(dev, t.b, mem, at));
      pattern(m, block);
      begin();
      fill(cb, &t, 8, VK_WHOLE_SIZE, 0xf0f0f000u + k, true);
      submit();
      /* the whole allocation: the buffer's range filled, everything else untouched */
      const struct range r = { at + 8, (size - 8) & ~(VkDeviceSize)3, 0xf0f0f000u + k };
      if (!record_only)
         bad += verify(m, block, &r, 1, &first);
      vkDestroyBuffer(dev, t.b, NULL);
   }
   result("six buffers created and destroyed in turn", !bad, "%zu wrong words", bad);
}

/* FILLTEST_ONLY: is this group of cases to be run? */
static bool
group(const char *name)
{
   const char *e = getenv("FILLTEST_ONLY");
   if (!e || !*e)
      return true;
   const size_t n = strlen(name);
   for (const char *p = e; (p = strstr(p, name)); p += n)
      if ((p == e || p[-1] == ',') && (p[n] == 0 || p[n] == ','))
         return true;
   return false;
}

/* Four threads, each with a command pool, a command buffer and a buffer of its own, record and submit fills at the
 * same time (the queue is locked for a submit), and each destroys and creates its buffer again every eighth round:
 * what the layer keeps per buffer and per command buffer is used from several threads. */
#define NTHREADS 4
#define TROUNDS 48
static pthread_mutex_t queue_lock = PTHREAD_MUTEX_INITIALIZER;
struct tstate {
   int id;
   size_t bad;
   uint64_t fills, cs;
};

static void *
thread_main(void *arg)
{
   struct tstate *t = arg;
   const VkDeviceSize size = (2u << 20) + (VkDeviceSize)t->id * 4096;
   const VkCommandPoolCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                         .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                         .queueFamilyIndex = qfam };
   VkCommandPool tp;
   VkCommandBuffer tcb;
   CHECK_VK(vkCreateCommandPool(dev, &cpi, NULL, &tp));
   const VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                             .commandPool = tp, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                             .commandBufferCount = 1 };
   CHECK_VK(vkAllocateCommandBuffers(dev, &cai, &tcb));
   /* one allocation, the thread's buffer bound to it again and again */
   const VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
                                    .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                             VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT };
   VkBuffer b;
   CHECK_VK(vkCreateBuffer(dev, &bci, NULL, &b));
   VkMemoryRequirements mr;
   vkGetBufferMemoryRequirements(dev, b, &mr);
   const VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &bda_alloc,
                                      .allocationSize = mr.size,
                                      .memoryTypeIndex = memory_type(mr.memoryTypeBits,
                                                                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0) };
   VkDeviceMemory mem;
   void *map;
   CHECK_VK(vkAllocateMemory(dev, &mai, NULL, &mem));
   CHECK_VK(vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, &map));
   CHECK_VK(vkBindBufferMemory(dev, b, mem, 0));
   uint32_t *m = map;
   const size_t words = size / 4;
   for (int r = 0; r < TROUNDS; r++) {
      if (r && r % 8 == 0) {
         vkDestroyBuffer(dev, b, NULL);
         CHECK_VK(vkCreateBuffer(dev, &bci, NULL, &b));
         vkGetBufferMemoryRequirements(dev, b, &mr);
         CHECK_VK(vkBindBufferMemory(dev, b, mem, 0));
      }
      const VkDeviceSize off = (VkDeviceSize)((r * 37 + t->id * 11) % 64) * 4;
      const VkDeviceSize bytes = 65536 + (VkDeviceSize)((r * 8191 + t->id * 127) % 400000) * 4;
      const uint32_t value = 0x70000000u | (uint32_t)(t->id << 16) | (uint32_t)r;
      for (size_t i = 0; i < words; i++)
         m[i] = PAT(i);
      const VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
      CHECK_VK(vkBeginCommandBuffer(tcb, &bi));
      vkCmdFillBuffer(tcb, b, off, bytes, value);
      CHECK_VK(vkEndCommandBuffer(tcb));
      t->fills++;
      t->cs += bytes >= fill_min;
      const VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
                                .pCommandBuffers = &tcb };
      pthread_mutex_lock(&queue_lock);
      CHECK_VK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
      CHECK_VK(vkQueueWaitIdle(queue));
      pthread_mutex_unlock(&queue_lock);
      for (size_t i = 0; !record_only && i < words; i++)
         t->bad += m[i] != (i >= off / 4 && i < (off + bytes) / 4 ? value : PAT(i));
   }
   vkDestroyBuffer(dev, b, NULL);
   return NULL;
}

static void
case_threads(void)
{
   pthread_t th[NTHREADS];
   struct tstate ts[NTHREADS];
   size_t bad = 0;
   for (int i = 0; i < NTHREADS; i++) {
      ts[i] = (struct tstate){ .id = i };
      if (pthread_create(&th[i], NULL, thread_main, &ts[i])) {
         printf("FAIL pthread_create\n");
         exit(2);
      }
   }
   for (int i = 0; i < NTHREADS; i++) {
      pthread_join(th[i], NULL);
      bad += ts[i].bad;
      exp_fills += ts[i].fills;
      exp_cs += ts[i].cs;
   }
   result("four threads recording fills at the same time", !bad, "%zu wrong words in %d fills", bad,
          NTHREADS * TROUNDS);
}

static int
run_cases(void)
{
   static const VkDeviceSize real[3] = { 8208648, 4608000, 7154840 };
   static const VkDeviceSize offs[5] = { 0, 4, 12, 4096, 65532 };
   static const uint32_t vals[5] = { 0, 0, 0xdeadbeef, 0, 0xffffffff };
   make_objects();
   /* the sizes of the game and of XeSS frame generation at five offsets, then as they fill them */
   if (group("sizes")) {
      for (unsigned s = 0; s < 3; s++)
         for (unsigned o = 0; o < 5; o++)
            case_plain(&X, "X", offs[o], real[s], vals[(s + o) % 5]);
      case_plain(&X, "X", 18481152, 4608000, 0);
      case_plain(&G, "G", 524288, 7154840, 0);
   }
   /* around the default threshold (65536), around a chunk (64 bytes) and a group (4096 bytes) of the shader */
   static const VkDeviceSize sizes[] = { 65532, 65536, 65540, 65596, 65600, 65604, 69632, 69636, 1048576, 1048572,
                                         1048580, 4096000, 4095996, 4096004, 4, 8, 60, 64, 68, 124, 128, 1020, 1024,
                                         1028, 4092, 4096, 4100 };
   for (unsigned i = 0; group("edges") && i < sizeof(sizes) / sizeof(sizes[0]); i++)
      case_plain(&X, "X", i & 1 ? 60 : 0, sizes[i], 0x01010101u * (i % 3));
   /* VK_WHOLE_SIZE, to the end of a buffer whose size is not a multiple of 4, and the whole of the largest one */
   if (group("whole")) {
      case_plain(&X, "X", 16, VK_WHOLE_SIZE, 0x12345678);
      case_plain(&W, "W", 8, VK_WHOLE_SIZE, 0);
      case_plain(&W, "W", 0, 1048576, 0x80000001);
      case_plain(&G, "G", 0, VK_WHOLE_SIZE, 0);
      case_plain(&G, "G", 0, G_SIZE, 0xa5a5a5a5);
   }
   /* a buffer without the device address usage: the driver's fill */
   if (group("nobda"))
      case_plain(&N, "N", 4, 1048572, 0x55aa55aa);
   if (group("local")) {
      case_device_local(0, 8208648, 0);
      case_device_local(4100, 7154840, 0xcafef00d);
   }
   if (group("xess"))
      case_xess();
   if (group("first"))
      case_first();
   static const char *const state_names[NSTATE] = { "push constants at byte 0", "push constants at byte 16",
                                                    "no push constants", "a range with graphics stages",
                                                    "push constants in two parts" };
   for (int k = 0; group("state") && k < NSTATE; k++) {
      case_state(k, state_names[k], true);
      case_state(k, state_names[k], false);
   }
   if (group("draw")) {
      case_draw(0);
      case_draw(1);
   }
   for (int w = 0; group("order") && w < 2; w++) {
      case_order(w, true);
      case_order(w, false);
   }
   if (group("conditional"))
      case_conditional();
   if (group("statistics"))
      case_statistics();
   if (group("secondary"))
      case_secondary();
   if (group("reuse"))
      case_reuse();
   if (group("threads"))
      case_threads();
   destroy_all();
   printf("EXPECT fills=%llu cs=%llu\n", (unsigned long long)exp_fills, (unsigned long long)exp_cs);
   printf("filltest cases: %d cases, %d failed\n", ncases, nfailed);
   return nfailed ? 1 : 0;
}

/* ---- the benchmark: a batch with N fills against the same batch without them (cmdbench's method) ---- */
static int
cmp_d(const void *a, const void *b)
{
   const double x = *(const double *)a, y = *(const double *)b;
   return x < y ? -1 : x > y;
}

static double
quant(const double *v, int n, double q)
{
   double *s = malloc(n * sizeof(*s));
   memcpy(s, v, n * sizeof(*s));
   qsort(s, n, sizeof(*s), cmp_d);
   const double pos = q * (n - 1);
   const int i = (int)pos;
   const double r = i + 1 < n ? s[i] + (s[i + 1] - s[i]) * (pos - i) : s[i];
   free(s);
   return r;
}

static double
now_us(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

struct bvar {
   const char *name;
   const struct tbuf *buf;   /* NULL: the batch without fills */
   VkDeviceSize off, bytes;
   const char *what;
};

/* a batch: n x { the context's own command; the fill of the variant }.
 * compute: a small dispatch, then vkd3d-proton's barriers around the fill (XeSS frame generation's command list);
 * else: a render pass with one small draw (a fill between passes). */
static void
record_batch(VkCommandBuffer c, bool compute, const struct bvar *v, int n)
{
   static const float color[4] = { 0.5f, 0.5f, 0.5f, 0 };
   if (!compute)
      graphics_state(c, 0, color);
   for (int i = 0; i < n; i++) {
      if (compute) {
         bind_state(c, 0);
         vkCmdDispatch(c, 1, 1, 1);
         barrier_to_clear(c);
      } else {
         rendering(c, 1);
      }
      if (v->buf)
         vkCmdFillBuffer(c, v->buf->b, v->off, v->bytes, 0);
      if (compute)
         barrier_from_clear(c);
   }
}

static void
bench_scenario(const char *name, bool compute, const struct bvar *v, int nv, int n)
{
   const int drop = quick ? 1 : 5, total = runs + drop;
   VkCommandBuffer cbs[8];
   const VkCommandBufferAllocateInfo cbai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                              .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                              .commandBufferCount = (uint32_t)nv };
   CHECK_VK(vkAllocateCommandBuffers(dev, &cbai, cbs));
   for (int i = 0; i < nv; i++) {
      const VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
      CHECK_VK(vkBeginCommandBuffer(cbs[i], &bi));
      if (!has_host_reset)
         vkCmdResetQueryPool(cbs[i], ts_pool, 2 * i, 2);
      /* the same start for every variant, so that the first time stamp follows work of the context's kind */
      record_batch(cbs[i], compute, &v[0], 1);
      vkCmdWriteTimestamp(cbs[i], VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, ts_pool, 2 * i);
      record_batch(cbs[i], compute, &v[i], n);
      vkCmdWriteTimestamp(cbs[i], VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, ts_pool, 2 * i + 1);
      CHECK_VK(vkEndCommandBuffer(cbs[i]));
   }
   double *g = calloc((size_t)nv * total, sizeof(*g)), *w = calloc((size_t)nv * total, sizeof(*w));
   for (int r = 0; r < (record_only ? 1 : total); r++)
      for (int i = 0; i < nv; i++) {
         if (has_host_reset)
            vkResetQueryPool(dev, ts_pool, 2 * i, 2);
         const VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
                                   .pCommandBuffers = &cbs[i] };
         const double t0 = now_us();
         CHECK_VK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
         CHECK_VK(vkQueueWaitIdle(queue));
         w[i * total + r] = now_us() - t0;
         if (record_only)
            continue;
         uint64_t ts[2];
         CHECK_VK(vkGetQueryPoolResults(dev, ts_pool, 2 * i, 2, sizeof(ts), ts, 8,
                                        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
         g[i * total + r] = (double)(ts[1] - ts[0]) * props.properties.limits.timestampPeriod / 1000.0;
      }
   if (record_only) {
      printf("== %s: %d variants recorded and submitted once (FILLTEST_RECORD_ONLY)\n", name, nv);
      free(g);
      free(w);
      return;
   }
   printf("== %s: %d x { %s; X }, %d runs of each variant (the first %d dropped), medians\n", name, n,
          compute ? "small dispatch, barrier to the clear stage; X; barrier back" : "render pass with a 64x64 draw",
          total, drop);
   printf("   %-18s %10s %10s %8s %8s %10s %8s  %s\n", "variant", "batch ms", "per X us", "p25", "p75", "wall/X us",
          "GB/s", "X");
   double *d = malloc(runs * sizeof(*d)), *dw = malloc(runs * sizeof(*dw));
   for (int i = 0; i < nv; i++) {
      const double ms = quant(&g[i * total + drop], runs, 0.5) / 1000.0;
      if (i == 0) {
         printf("   %-18s %10.3f %10s %8s %8s %10s %8s  %s\n", v[i].name, ms, "-", "", "", "", "", v[i].what);
         printf("RESULT %s %s n=%d batch_ms=%.4f\n", name, v[i].name, n, ms);
         continue;
      }
      for (int r = 0; r < runs; r++) {
         d[r] = (g[i * total + drop + r] - g[drop + r]) / n;
         dw[r] = (w[i * total + drop + r] - w[drop + r]) / n;
      }
      const double med = quant(d, runs, 0.5), p25 = quant(d, runs, 0.25), p75 = quant(d, runs, 0.75);
      const double wmed = quant(dw, runs, 0.5);
      char rate[32] = "";
      if (med > 0)
         snprintf(rate, sizeof(rate), "%.1f", (double)v[i].bytes / med / 1000.0);
      printf("   %-18s %10.3f %10.3f %8.3f %8.3f %10.3f %8s  %s\n", v[i].name, ms, med, p25, p75, wmed, rate,
             v[i].what);
      printf("RESULT %s %s n=%d batch_ms=%.4f base=%s per_us=%.4f p25=%.4f p75=%.4f wall_per_us=%.4f%s%s\n", name,
             v[i].name, n, ms, v[0].name, med, p25, p75, wmed, rate[0] ? " gb_s=" : "", rate);
   }
   fflush(stdout);
   free(d);
   free(dw);
   free(g);
   free(w);
}

static int
run_bench(void)
{
   make_objects();
   const VkQueryPoolCreateInfo qi = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                      .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 16 };
   CHECK_VK(vkCreateQueryPool(dev, &qi, NULL, &ts_pool));
   memset(X.map, 0x11, X.size);
   memset(G.map, 0x11, G.size);
   const struct bvar v[4] = {
      { "base", NULL, 0, 0, "nothing" },
      { "fill_8208648", &X, 0, 8208648, "vkCmdFillBuffer, 8208648 bytes of 0 (XeSS-FG)" },
      { "fill_4608000", &X, 18481152, 4608000, "vkCmdFillBuffer, 4608000 bytes of 0 (XeSS-FG)" },
      { "fill_7154840", &G, 524288, 7154840, "vkCmdFillBuffer, 7154840 bytes of 0 (the game)" },
   };
   const int n = quick ? 2 : 6;
   bench_scenario("fill_compute", true, v, 4, n);
   bench_scenario("fill_3d", false, v, 4, n);
   destroy_all();
   printf("filltest benchrun: done\n");
   return 0;
}

/* ---- frames with presents, for the layer's command profile ---- */
static int
run_frames(void)
{
   static const float color[4] = { 0.25f, 0.5f, 0.75f, 0 };
   const char *e, *ctl = getenv("FILLTEST_CTL");
   const int frames = (e = getenv("FILLTEST_FRAMES")) && atoi(e) > 0 ? atoi(e) : 18;
   const long ms = (e = getenv("FILLTEST_FRAME_MS")) && atoi(e) >= 0 ? atoi(e) : 300;
   if (!vkQueuePresentKHR) {
      printf("FAIL no vkQueuePresentKHR (VK_KHR_swapchain)\n");
      return 2;
   }
   make_objects();
   pattern(X.map, X.size);
   pattern(G.map, G.size);
   for (int f = 0; f < frames; f++) {
      if (ctl && f == frames / 6) {
         FILE *c = fopen(ctl, "w");
         if (c)
            fclose(c);
      }
      if (ctl && f == frames / 2)
         remove(ctl);
      begin();
      graphics_state(cb, 0, color);
      rendering(cb, 2);
      for (int i = 0; i < 3; i++) {
         bind_state(cb, 0);
         vkCmdDispatch(cb, 1, 1, 1);
         barrier_to_clear(cb);
         fill(cb, &X, 0, 8208648, 0, true);
         fill(cb, &X, 18481152, 4608000, 0, true);
         barrier_from_clear(cb);
         bind_state(cb, 1);
         vkCmdDispatch(cb, 1, 1, 1);
         barrier(cb, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT,
                 VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
      }
      bind_state(cb, 0);
      vkCmdDispatch(cb, 1, 1, 1);
      fill(cb, &G, 524288, 7154840, 0, true);
      vkCmdDispatch(cb, 1, 1, 1);
      fill(cb, &G, 3211264, 2036, 0, true);
      submit();
      const VkPresentInfoKHR pi = { .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
      vkQueuePresentKHR(queue, &pi);
      const struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
      nanosleep(&ts, NULL);
   }
   destroy_all();
   printf("filltest frames: %d frames, each 2 draws, 8 dispatches of two pipelines and 8 fills (7 of at least %llu "
          "bytes)\n", frames, (unsigned long long)fill_min);
   printf("EXPECT fills=%llu cs=%llu\n", (unsigned long long)exp_fills, (unsigned long long)exp_cs);
   return 0;
}

/* ---- the device ---- */
static void
init(void)
{
   void *lib = dlopen("libvulkan.so.1", RTLD_NOW);
   PFN_vkGetInstanceProcAddr gipa = lib ? (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr") : NULL;
   if (!gipa) {
      printf("FAIL no Vulkan loader\n");
      exit(2);
   }
   vkCreateInstance = (PFN_vkCreateInstance)gipa(VK_NULL_HANDLE, "vkCreateInstance");
   const char *engine = getenv("FILLTEST_ENGINE");
   const VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "filltest",
                                   .pEngineName = engine && *engine ? engine : NULL,
                                   .apiVersion = VK_API_VERSION_1_3 };
   const char *iext[1] = { "VK_KHR_surface" };
   const VkInstanceCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
                                      .enabledExtensionCount = want_present ? 1 : 0,
                                      .ppEnabledExtensionNames = iext };
   CHECK_VK(vkCreateInstance(&ici, NULL, &inst));
#define X(n) vk##n = (PFN_vk##n)gipa(inst, "vk" #n);
   INST_FNS(X)
#undef X
   VkPhysicalDevice pds[16];
   uint32_t npd = 16;
   vkEnumeratePhysicalDevices(inst, &npd, pds);
   const uint32_t want = getenv("FILLTEST_DEVICE") ? (uint32_t)atoi(getenv("FILLTEST_DEVICE")) : 0;
   if (want >= npd) {
      printf("FAIL no physical device %u (%u found)\n", want, npd);
      exit(2);
   }
   pd = pds[want];
   props.pNext = &drv;
   vkGetPhysicalDeviceProperties2(pd, &props);
   vkGetPhysicalDeviceMemoryProperties(pd, &mp);
   uint32_t nq = 16;
   VkQueueFamilyProperties qf[16];
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf);
   for (qfam = 0; qfam < nq; qfam++)
      if ((qf[qfam].queueFlags & VK_QUEUE_GRAPHICS_BIT) && (qf[qfam].queueFlags & VK_QUEUE_COMPUTE_BIT))
         break;
   if (qfam == nq) {
      printf("FAIL no queue family with graphics and compute\n");
      exit(2);
   }
   uint32_t next = 0;
   vkEnumerateDeviceExtensionProperties(pd, NULL, &next, NULL);
   VkExtensionProperties *ext = calloc(next ? next : 1, sizeof(*ext));
   vkEnumerateDeviceExtensionProperties(pd, NULL, &next, ext);
   bool cond_ext = false;
   for (uint32_t i = 0; i < next; i++)
      cond_ext |= !strcmp(ext[i].extensionName, "VK_EXT_conditional_rendering");
   free(ext);
   VkPhysicalDeviceConditionalRenderingFeaturesEXT fc = {
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT
   };
   VkPhysicalDeviceVulkan13Features f13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                            cond_ext ? &fc : NULL };
   VkPhysicalDeviceVulkan12Features f12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13 };
   VkPhysicalDeviceFeatures2 f2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12 };
   vkGetPhysicalDeviceFeatures2(pd, &f2);
   if (!f12.bufferDeviceAddress || !f13.synchronization2 || !f13.dynamicRendering) {
      printf("FAIL the device lacks bufferDeviceAddress, synchronization2 or dynamicRendering\n");
      exit(2);
   }
   has_cond = cond_ext && fc.conditionalRendering;
   has_stats = f2.features.pipelineStatisticsQuery;
   has_host_reset = f12.hostQueryReset;
   /* enable only what the test uses */
   VkPhysicalDeviceConditionalRenderingFeaturesEXT ec = {
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT, NULL, VK_TRUE, VK_FALSE
   };
   VkPhysicalDeviceVulkan13Features e13 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                            .pNext = has_cond ? &ec : NULL, .synchronization2 = VK_TRUE,
                                            .dynamicRendering = VK_TRUE };
   VkPhysicalDeviceVulkan12Features e12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                                            .pNext = &e13, .bufferDeviceAddress = VK_TRUE,
                                            .hostQueryReset = has_host_reset };
   VkPhysicalDeviceFeatures2 e2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &e12,
                                    .features = { .pipelineStatisticsQuery = has_stats } };
   const float prio = 1;
   const VkDeviceQueueCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                         .queueFamilyIndex = qfam, .queueCount = 1, .pQueuePriorities = &prio };
   const char *exts[2];
   uint32_t nexts = 0;
   if (has_cond)
      exts[nexts++] = "VK_EXT_conditional_rendering";
   if (want_present)
      exts[nexts++] = "VK_KHR_swapchain";
   const VkDeviceCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &e2,
                                    .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci,
                                    .enabledExtensionCount = nexts, .ppEnabledExtensionNames = exts };
   CHECK_VK(vkCreateDevice(pd, &dci, NULL, &dev));
#define X(n) vk##n = (PFN_vk##n)vkGetDeviceProcAddr(dev, "vk" #n);
   DEV_FNS(X)
#undef X
   vkResetQueryPool = (PFN_vkResetQueryPool)vkGetDeviceProcAddr(dev, "vkResetQueryPool");
   vkQueuePresentKHR = (PFN_vkQueuePresentKHR)vkGetDeviceProcAddr(dev, "vkQueuePresentKHR");
   if (has_cond) {
      vkCmdBeginConditionalRenderingEXT =
         (PFN_vkCmdBeginConditionalRenderingEXT)vkGetDeviceProcAddr(dev, "vkCmdBeginConditionalRenderingEXT");
      vkCmdEndConditionalRenderingEXT =
         (PFN_vkCmdEndConditionalRenderingEXT)vkGetDeviceProcAddr(dev, "vkCmdEndConditionalRenderingEXT");
   }
   vkGetDeviceQueue(dev, qfam, 0, &queue);
   const VkCommandPoolCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                         .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                         .queueFamilyIndex = qfam };
   CHECK_VK(vkCreateCommandPool(dev, &cpi, NULL, &pool));
   VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
                                       .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
   CHECK_VK(vkAllocateCommandBuffers(dev, &cai, &cb));
   cai.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
   CHECK_VK(vkAllocateCommandBuffers(dev, &cai, &cb2));
   const char *e = getenv("XMX_LAYER_FILL_MIN");
   if (e && *e) {
      char *end;
      const unsigned long long v = strtoull(e, &end, 0);
      if (end != e && !*end)
         fill_min = v;
   }
   const char *sw = getenv("XMX_LAYER_FILL"), *en = getenv("FILLTEST_ENGINE");
   printf("filltest: %s, driver %s %s, queue family %u, engine %s, XMX_LAYER_FILL=%s, threshold %llu bytes%s%s\n",
          props.properties.deviceName, drv.driverName, drv.driverInfo, qfam, en && *en ? en : "(none)",
          sw ? sw : "(unset)", (unsigned long long)fill_min, has_cond ? "" : ", no conditional rendering",
          has_stats ? "" : ", no pipeline statistics");
   fflush(stdout);
}

/* ---- the two runs ---- */
/* runs "filltest <sub>" with XMX_LAYER_FILL=off (cs false) or cs, the layer's log into `log`; its output, each line
 * printed with the prefix; returns the exit code (-1: not run). The switch is named in both runs: unset, it means cs
 * for an application whose engine is vkd3d and off for any other (src/fill.h). */
static int
child(const char *sub, bool cs, const char *log, const char *prefix, char **text)
{
   int fd[2];
   if (pipe(fd))
      return -1;
   fflush(stdout);
   const pid_t pid = fork();
   if (pid < 0)
      return -1;
   if (pid == 0) {
      setenv("XMX_LAYER_FILL", cs ? "cs" : "off", 1);
      setenv("XMX_LAYER_LOG", log, 1);
      dup2(fd[1], 1);
      close(fd[0]);
      close(fd[1]);
      execl("/proc/self/exe", "filltest", sub, (char *)NULL);
      _exit(127);
   }
   close(fd[1]);
   size_t cap = 1 << 16, len = 0;
   char *buf = malloc(cap);
   for (;;) {
      if (len + 4096 > cap)
         buf = realloc(buf, cap *= 2);
      const ssize_t k = read(fd[0], buf + len, cap - len - 1);
      if (k <= 0)
         break;
      len += (size_t)k;
   }
   buf[len] = 0;
   close(fd[0]);
   int status = 0;
   waitpid(pid, &status, 0);
   for (char *p = buf; *p;) {
      char *nl = strchr(p, '\n');
      const int n = nl ? (int)(nl - p) : (int)strlen(p);
      printf("%s%.*s\n", prefix, n, p);
      p += n + (nl ? 1 : 0);
   }
   fflush(stdout);
   *text = buf;
   return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

/* the layer's log of a run: 0 no layer (no log), 1 the switch is off, 2 the layer says it does nothing on this
 * device (why), 3 it replaces fills (the last counters: calls and replaced) */
static int
layer_state(const char *log, unsigned long long *calls, unsigned long long *replaced, char *why, size_t whylen)
{
   FILE *f = fopen(log, "r");
   if (!f)
      return 0;
   char line[2048];
   int st = 1;
   *calls = *replaced = 0;
   while (fgets(line, sizeof(line), f)) {
      const char *p;
      if ((p = strstr(line, "fill: XMX_LAYER_FILL=cs does nothing on this device: "))) {
         snprintf(why, whylen, "%s", p + strlen("fill: XMX_LAYER_FILL=cs does nothing on this device: "));
         why[strcspn(why, "\n")] = 0;
         st = 2;
      } else if (strstr(line, "fill: XMX_LAYER_FILL=cs: vkCmdFillBuffer of at least ")) {
         st = 3;
      } else if ((p = strstr(line, "fill: ")) && strstr(p, " vkCmdFillBuffer calls (")) {
         unsigned long long a = 0, b = 0, c = 0;
         if (sscanf(p, "fill: %llu vkCmdFillBuffer calls (%llu bytes): %llu replaced", &a, &b, &c) == 3) {
            *calls = a;
            *replaced = c;
         }
      }
   }
   fclose(f);
   return st;
}

/* the lines of a run's output that start with `key`, one after another */
static const char *
next_line(const char *text, const char *key, char *out, size_t n)
{
   const size_t kl = strlen(key);
   for (const char *p = text; p && *p;) {
      const char *nl = strchr(p, '\n');
      const size_t len = nl ? (size_t)(nl - p) : strlen(p);
      if (len >= kl && !strncmp(p, key, kl)) {
         snprintf(out, n, "%.*s", (int)len, p);
         return nl ? nl + 1 : p + len;
      }
      p = nl ? nl + 1 : NULL;
   }
   return NULL;
}

static void
log_paths(char *off, char *cs, size_t n)
{
   const char *o = getenv("FILLTEST_OUT");
   snprintf(off, n, "%s/filltest_layer_off.log", o && *o ? o : ".");
   snprintf(cs, n, "%s/filltest_layer_cs.log", o && *o ? o : ".");
   remove(off);
   remove(cs);
}

static int
run_both(void)
{
   char log_off[600], log_cs[600], *t_off = NULL, *t_cs = NULL, why[300] = "";
   log_paths(log_off, log_cs, sizeof(log_off));
   const int e_off = child("cases", false, log_off, "[driver] ", &t_off);
   const int e_cs = child("cases", true, log_cs, "[cs]     ", &t_cs);
   bool ok = e_off == 0 && e_cs == 0;
   if (!ok)
      printf("filltest: a run failed (exit codes %d and %d)\n", e_off, e_cs);
   /* the two tables: the same cases with the same verdicts and details */
   char a[400], b[400];
   const char *pa = t_off, *pb = t_cs;
   int n = 0, diff = 0;
   for (;;) {
      pa = next_line(pa, "CASE ", a, sizeof(a));
      pb = next_line(pb, "CASE ", b, sizeof(b));
      if (!pa || !pb)
         break;
      n++;
      if (strstr(a, " # "))
         *strstr(a, " # ") = 0;
      if (strstr(b, " # "))
         *strstr(b, " # ") = 0;
      if (strcmp(a, b)) {
         if (!diff++)
            printf("filltest: the two runs differ:\n   driver: %s\n   cs:     %s\n", a, b);
      }
   }
   if (pa || pb || !n) {
      printf("filltest: the two runs do not have the same cases\n");
      ok = false;
   }
   if (diff)
      ok = false;
   /* what the layer did in the second run */
   unsigned long long calls = 0, replaced = 0, c0 = 0, r0 = 0, fills = 0, want = 0;
   char dummy[300];
   const int s_off = layer_state(log_off, &c0, &r0, dummy, sizeof(dummy));
   const int s_cs = layer_state(log_cs, &calls, &replaced, why, sizeof(why));
   if (next_line(t_cs, "EXPECT ", a, sizeof(a)))
      sscanf(a, "EXPECT fills=%llu cs=%llu", &fills, &want);
   const char *layer = s_cs == 0 ? "absent" : s_cs == 1 ? "off" : s_cs == 2 ? "refused" : "cs";
   if (s_cs == 0) {
      printf("filltest: no layer log: VK_LAYER_XESS_xmx is not loaded, both runs tested the driver's fill\n");
   } else if (s_cs != 3) {
      printf("filltest: the layer did not replace fills%s%s\n", why[0] ? ": " : "", why);
      ok = false;
   } else if (calls != fills || replaced != want) {
      printf("filltest: the layer saw %llu fills and replaced %llu; the cases have %llu fills, %llu of them to be "
             "replaced\n", calls, replaced, fills, want);
      ok = false;
   }
   if (s_off == 3 || r0) {
      printf("filltest: the layer replaced fills in the run with XMX_LAYER_FILL=off\n");
      ok = false;
   }
   printf("RESULT filltest %s cases=%d differences=%d layer=%s fills=%llu replaced=%llu expected=%llu\n",
          ok ? "PASS" : "FAIL", n, diff, layer, calls, replaced, want);
   free(t_off);
   free(t_cs);
   return ok ? 0 : 1;
}

static int
bench_both(void)
{
   char log_off[600], log_cs[600], *t[2] = { NULL, NULL }, why[300] = "";
   log_paths(log_off, log_cs, sizeof(log_off));
   const int e_off = child("benchrun", false, log_off, "[driver] ", &t[0]);
   const int e_cs = child("benchrun", true, log_cs, "[cs]     ", &t[1]);
   unsigned long long calls = 0, replaced = 0;
   const int s_cs = layer_state(log_cs, &calls, &replaced, why, sizeof(why));
   /* every result with its mode, then the two modes side by side */
   for (int m = 0; m < 2; m++) {
      char line[400];
      for (const char *p = t[m]; (p = next_line(p, "RESULT ", line, sizeof(line)));)
         printf("%s mode=%s\n", line, m ? "cs" : "driver");
   }
   char a[400], b[400];
   const char *pa = t[0], *pb = t[1];
   while ((pa = next_line(pa, "RESULT ", a, sizeof(a))) && (pb = next_line(pb, "RESULT ", b, sizeof(b)))) {
      char sa[64], va[64], sb[64], vb[64];
      const char *ua = strstr(a, " per_us="), *ub = strstr(b, " per_us=");
      const char *wa = strstr(a, " wall_per_us="), *wb = strstr(b, " wall_per_us=");
      if (!ua || !ub || !wa || !wb || sscanf(a, "RESULT %63s %63s", sa, va) != 2 ||
          sscanf(b, "RESULT %63s %63s", sb, vb) != 2 || strcmp(sa, sb) || strcmp(va, vb))
         continue;
      const double da = atof(ua + 8), db = atof(ub + 8);
      printf("RESULT fillcmp %s %s driver_us=%.3f cs_us=%.3f ratio=%.2f wall_driver_us=%.3f wall_cs_us=%.3f\n", sa,
             va, da, db, db > 0 ? da / db : 0.0, atof(wa + 13), atof(wb + 13));
   }
   const bool ok = e_off == 0 && e_cs == 0;
   printf("RESULT fillbench %s layer=%s fills=%llu replaced=%llu%s%s\n", ok ? "DONE" : "FAIL",
          s_cs == 0 ? "absent" : s_cs == 1 ? "off" : s_cs == 2 ? "refused" : "cs", calls, replaced,
          why[0] ? " why=" : "", why);
   free(t[0]);
   free(t[1]);
   return ok ? 0 : 1;
}

int
main(int argc, char **argv)
{
   const char *mode = argc > 1 ? argv[1] : "both";
   const char *e;
   record_only = (e = getenv("FILLTEST_RECORD_ONLY")) && !strcmp(e, "1");
   quick = (e = getenv("FILLTEST_QUICK")) && !strcmp(e, "1");
   mark = (e = getenv("FILLTEST_MARK")) && !strcmp(e, "1");
   if ((e = getenv("FILLTEST_RUNS")) && atoi(e) > 0)
      runs = atoi(e);
   else if (quick)
      runs = 3;
   if (!strcmp(mode, "both"))
      return run_both();
   if (!strcmp(mode, "bench"))
      return bench_both();
   if (!strcmp(mode, "cases") || !strcmp(mode, "benchrun") || !strcmp(mode, "frames")) {
      want_present = !strcmp(mode, "frames");
      init();
      return !strcmp(mode, "cases") ? run_cases() : !strcmp(mode, "frames") ? run_frames() : run_bench();
   }
   printf("usage: filltest [cases | bench | benchrun | frames]\n");
   return 2;
}
