/* submittest.c - a device test of XMX_LAYER_SUBMIT_BARRIER (src/submit.h): queue submissions shaped like
 * vkd3d-proton's, with its reusable full-barrier command buffer at their end, must do the same with the barrier
 * command buffer left out (drop) as with it (keep); and command buffers that only look like it must stay. No window.
 *
 *   submittest          runs the cases in child processes: with XMX_LAYER_SUBMIT_BARRIER=keep, with =drop, and a
 *                       few of them with =drop under another engine name. Prints the tables, compares the first
 *                       two, and checks in the layer's log of the drop run that it took exactly the command buffers
 *                       for barrier command buffers, and left out exactly the submitted ones, that the rules
 *                       allow (the test keeps count with the rules written a second time). "RESULT submittest
 *                       PASS|FAIL ..." and exit code 0 or 1. Without the layer in the loader's path all runs test
 *                       the driver alone.
 *   submittest cases    one run of the cases in this environment ("CASE <name> PASS|FAIL|SKIP ...")
 *   submittest bench    in both modes: the time one submission of a small command buffer and the barrier command
 *                       buffer takes (submitted and waited for one by one, and 64 at a time), and the time one
 *                       recorded command costs the application ("RESULT submitbench ...", "RESULT cmdcost ...")
 *   submittest benchrun one run of the benchmark in this environment
 *
 * The cases, by group (SUBMITTEST_ONLY=<group>[,<group>...] runs only those):
 *   shape    submissions as vkd3d-proton makes them, on every queue family: 1 to 25 command buffers and the barrier
 *            command buffer with a timeline semaphore and a fence; a first submit info with one command buffer and
 *            a binary semaphore the second one waits for; a last submit info that only signals; the barrier command
 *            buffer alone; empty calls; vkQueueSubmit, vkQueueSubmit2 and vkQueueSubmit2KHR. The command buffers
 *            copy one word along a buffer, each from where the one before it put it, and the host reads the buffer
 *            back after every submission: every command buffer ran, in order, and its result is visible.
 *   place    the barrier command buffer where it must stay: in front of or between other command buffers, in a
 *            submit info that another one with command buffers follows, in a submit info with a pNext chain, in a
 *            call of more than eight submit infos; and where it goes: two of them at the end, in a submit info of
 *            their own.
 *   look     command buffers begun like the barrier command buffer that are not one: with a copy, a fill, an
 *            update, a dispatch or a draw next to the barrier (each of which must then happen), with a second
 *            barrier, with other masks, with a buffer barrier, with vkCmdExecuteCommands, empty, not ended, begun
 *            with other flags; and the same barrier through vkCmdPipelineBarrier and vkCmdPipelineBarrier2KHR,
 *            which does make one.
 *   life     a barrier command buffer recorded again with work in it, and again as a barrier; reset; freed and its
 *            handle given out again; its pool reset; its pool destroyed; more of them than the layer keeps.
 *   cross    what vkd3d-proton has the barrier for: a submission reads what the one before it wrote with nothing
 *            between them but that barrier command buffer. A compute shader writes a buffer, the next submission's
 *            reads it as a storage buffer, a uniform buffer and a texel buffer; a fill, then the same reads; a
 *            copy into a vertex buffer, then a draw that fetches it. The host reads the results after each.
 *   threads  four threads with command buffers and barrier command buffers of their own submit at the same time
 *            (the queue is theirs in turn, as the application has to see to), one of them recording its barrier
 *            command buffer again between submissions.
 *
 * Environment: SUBMITTEST_DEVICE=<index>; SUBMITTEST_OUT=<folder> for the layer's logs of the runs (default: the
 * current folder); SUBMITTEST_RECORD_ONLY=1 records and submits everything but checks no result and does not wait
 * for long (a driver without a GPU behind it, e.g. ANV on the no-op DRM shim); SUBMITTEST_ROUNDS=<n> submissions
 * per case (default 20); SUBMITTEST_ONLY (above); SUBMITTEST_MARK=1 prints "@@ <case>" to stderr before and after
 * a case (to find its lines in a driver's debug output, e.g. INTEL_DEBUG=submit); SUBMITTEST_ENGINE=<name> the
 * engine name the instance is created with (default vkd3d: the layer's mode is for vkd3d-proton only);
 * SUBMITTEST_FAMILIES=<mask> uses only the queue families whose bits are set (default: all but video queues);
 * SUBMITTEST_SWAPCHAIN=1 enables VK_KHR_surface and VK_KHR_swapchain without ever making a swap chain (the layer's
 * XMX_LAYER_PACE wraps the queue commands only on a device that has that extension); with it,
 * SUBMITTEST_CTL=<file> and SUBMITTEST_PRESENT=early|late are for the layer's command profile
 * (XMX_LAYER_DRAWPROF=<csv>, whose control file <csv>.on is that file; it looks at it at presents): the file is
 * created and a present without a swap chain is made (not valid Vulkan: the layer sees a present, the driver has
 * nothing to show) before the barrier command buffers are recorded (early: they are recorded while the profile
 * records) or after (late); at the end the file is removed and two presents, 2.3 s apart, let the layer write
 * its report.
 * XMX_LAYER_SUBMIT_BARRIER_ANY_DRIVER=1 lets the layer act on a driver that is not ANV on xe (lavapipe).
 * Built by tests/build-submittest.sh (gcc, glslangValidator, the Vulkan headers). */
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

#include "submittest_spv.h"   /* generated by build-submittest.sh */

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
   X(GetDeviceQueue) X(CreateCommandPool) X(DestroyCommandPool) X(ResetCommandPool) X(AllocateCommandBuffers) \
   X(FreeCommandBuffers) X(BeginCommandBuffer) X(EndCommandBuffer) X(ResetCommandBuffer) X(QueueSubmit) \
   X(QueueSubmit2) X(QueueWaitIdle) X(DeviceWaitIdle) X(CreateBuffer) X(GetBufferMemoryRequirements) \
   X(AllocateMemory) X(BindBufferMemory) X(MapMemory) X(CreateSemaphore) X(CreateFence) X(WaitForFences) \
   X(ResetFences) X(WaitSemaphores) X(CmdCopyBuffer) X(CmdFillBuffer) X(CmdUpdateBuffer) X(CmdPipelineBarrier) \
   X(CmdPipelineBarrier2) X(CmdExecuteCommands) X(CmdBindPipeline) X(CmdBindDescriptorSets) X(CmdPushConstants) \
   X(CmdDispatch) X(CmdBeginRendering) X(CmdEndRendering) X(CmdDraw) X(CmdBindVertexBuffers) \
   X(CmdCopyImageToBuffer) X(CmdSetBlendConstants) X(CreateShaderModule) X(DestroyShaderModule) \
   X(CreateDescriptorSetLayout) X(CreatePipelineLayout) X(CreateComputePipelines) X(CreateGraphicsPipelines) \
   X(CreateDescriptorPool) X(AllocateDescriptorSets) X(UpdateDescriptorSets) X(CreateBufferView) X(CreateImage) \
   X(GetImageMemoryRequirements) X(BindImageMemory) X(CreateImageView) X(DestroyPipeline) X(DestroyDevice)
#define X(n) static PFN_vk##n vk##n;
INST_FNS(X)
DEV_FNS(X)
#undef X
static PFN_vkQueuePresentKHR vkQueuePresentKHR;               /* NULL without SUBMITTEST_SWAPCHAIN=1 */
static PFN_vkQueueSubmit2KHR vkQueueSubmit2KHR;               /* NULL without VK_KHR_synchronization2 */
static PFN_vkCmdPipelineBarrier2KHR vkCmdPipelineBarrier2KHR;

static VkInstance inst;
static VkPhysicalDevice pd;
static VkDevice dev;
static VkPhysicalDeviceMemoryProperties mp;
static VkPhysicalDeviceProperties2 props = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
static VkPhysicalDeviceDriverProperties drv = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
static bool record_only, mark, has_frame_boundary;
static int rounds = 20;
static uint64_t wait_ns = 20000000000ull;   /* how long a wait may take */

/* a queue family and its one queue; eligible: graphics or compute, where the layer's rule lets it act */
struct fam {
   uint32_t index;
   VkQueueFlags flags;
   VkQueue queue;
   pthread_mutex_t lock;   /* a queue is used by one thread at a time */
   bool eligible;
};
static struct fam fams[8];
static uint32_t nfam;
static struct fam *gfx;   /* the first family with graphics and compute */

/* ---- what the layer has to do, by the rules written a second time ----
 * The command buffers it has to take for barrier command buffers (marks), and the counters of its log line. */
enum { J_OTHER, J_BARRIER, J_EMPTY, J_LAYER, J_FAMILY, J_UNKNOWN, J_OPEN, J_FULL, J_N };
static const char *const j_names[J_N] = { "another command", "another barrier", "no barrier", "the layer's time stamps",
                                          "queue family", "unknown command", "not ended", "table full" };
#define SLOTS 64   /* the layer's XSUB_SLOTS */
static struct {
   pthread_mutex_t m;
   VkCommandBuffer marks[SLOTS];
   unsigned n;
   unsigned long long calls, infos, dropped, kept, marked, forgotten, rejected[J_N];
} model = { .m = PTHREAD_MUTEX_INITIALIZER };

static bool
model_marked_locked(VkCommandBuffer cb)
{
   for (unsigned i = 0; i < model.n; i++)
      if (model.marks[i] == cb)
         return true;
   return false;
}

/* the command buffer is begun again, reset or freed */
static void
model_gone(VkCommandBuffer cb)
{
   pthread_mutex_lock(&model.m);
   for (unsigned i = 0; i < model.n; i++)
      if (model.marks[i] == cb) {
         model.marks[i] = model.marks[--model.n];
         model.forgotten++;
         break;
      }
   pthread_mutex_unlock(&model.m);
}

/* A primary command buffer of family f was begun with exactly SIMULTANEOUS_USE and recorded as `what`: J_N = the full
 * barrier and nothing else, ended; else why it is no barrier command buffer. (Its begin forgot what it was.) */
static void
model_candidate(const struct fam *f, VkCommandBuffer cb, int what)
{
   model_gone(cb);
   pthread_mutex_lock(&model.m);
   if (!f->eligible)
      model.rejected[J_FAMILY]++;
   else if (what != J_N)
      model.rejected[what]++;
   else if (model.n == SLOTS)
      model.rejected[J_FULL]++;
   else {
      model.marks[model.n++] = cb;
      model.marked++;
   }
   pthread_mutex_unlock(&model.m);
}

/* One call: the barrier command buffers at its very end are left out. Walks the call's command buffers from the last
 * one backwards, whatever submit info they are in; the first one that is no barrier command buffer ends it, and so
 * does one whose submit info (chain: it has a pNext chain the layer does not know, or is protected) or own entry
 * (cb_chain) the layer must not touch, which stays. Returns the number left out. */
struct flat {
   VkCommandBuffer cb;
   bool chain, cb_chain;
};
static unsigned
model_call(uint32_t ninfos, const struct flat *cbs, unsigned ncbs)
{
   unsigned dropped = 0;
   pthread_mutex_lock(&model.m);
   model.calls++;
   model.infos += ninfos;
   if (ninfos > 8) {
      if (ncbs && model_marked_locked(cbs[ncbs - 1].cb))
         model.kept++;
   } else {
      for (unsigned k = ncbs; k-- > 0;) {
         if (!model_marked_locked(cbs[k].cb))
            break;
         if (cbs[k].chain || cbs[k].cb_chain) {
            model.kept++;
            break;
         }
         dropped++;
      }
   }
   model.dropped += dropped;
   pthread_mutex_unlock(&model.m);
   return dropped;
}

/* ---- the results ---- */
static int ncases, nfailed;
static pthread_mutex_t out_m = PTHREAD_MUTEX_INITIALIZER;

static void
mark_case(const char *name, const char *when)
{
   if (mark) {
      fprintf(stderr, "@@ %s %s\n", when, name);
      fflush(stderr);
   }
}

static void __attribute__((format(printf, 3, 4)))
result(const char *name, int ok, const char *fmt, ...)
{
   char detail[240];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(detail, sizeof(detail), fmt, ap);
   va_end(ap);
   pthread_mutex_lock(&out_m);
   ncases++;
   if (ok == 0)
      nfailed++;
   /* (what follows " # " is not compared between the runs) */
   printf("CASE %-58s %s%s%s\n", name, ok < 0 ? "SKIP" : record_only ? "RECORDED" : ok ? "PASS" : "FAIL",
          ok < 0 ? " # " : " ", record_only && ok >= 0 ? "" : detail);
   fflush(stdout);
   pthread_mutex_unlock(&out_m);
   mark_case(name, "end");
}

/* ---- buffers ---- */
struct tbuf {
   VkBuffer b;
   VkDeviceSize size;
   uint32_t *map;
};

static uint32_t
memory_type(uint32_t bits, VkMemoryPropertyFlags want)
{
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
      if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want)
         return i;
   printf("FAIL no memory type for 0x%x\n", (unsigned)want);
   exit(2);
}

/* a buffer in memory the test maps */
static struct tbuf
make_buffer(VkDeviceSize size, VkBufferUsageFlags usage)
{
   struct tbuf t = { .size = size };
   const VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage };
   CHECK_VK(vkCreateBuffer(dev, &bci, NULL, &t.b));
   VkMemoryRequirements mr;
   vkGetBufferMemoryRequirements(dev, t.b, &mr);
   const VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
      .memoryTypeIndex = memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
   };
   VkDeviceMemory mem;
   CHECK_VK(vkAllocateMemory(dev, &mai, NULL, &mem));
   CHECK_VK(vkBindBufferMemory(dev, t.b, mem, 0));
   void *m;
   CHECK_VK(vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, &m));
   t.map = m;
   memset(m, 0, (size_t)size);
   return t;
}

/* ---- command buffers ---- */
static VkCommandPool
make_pool(const struct fam *f, VkCommandPoolCreateFlags flags)
{
   const VkCommandPoolCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = flags,
                                         .queueFamilyIndex = f->index };
   VkCommandPool pool;
   CHECK_VK(vkCreateCommandPool(dev, &cpi, NULL, &pool));
   return pool;
}

static void
alloc_cbs(VkCommandPool pool, VkCommandBufferLevel level, uint32_t n, VkCommandBuffer *out)
{
   const VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                             .commandPool = pool, .level = level, .commandBufferCount = n };
   CHECK_VK(vkAllocateCommandBuffers(dev, &cai, out));
}

static void
begin(VkCommandBuffer cb, VkCommandBufferUsageFlags flags)
{
   const VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = flags };
   CHECK_VK(vkBeginCommandBuffer(cb, &bi));
}
#define SIM VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT

/* the barrier vkd3d-proton records (vkd3d_queue_create), and what is not it */
enum {
   B_FULL,       /* vkCmdPipelineBarrier2: all commands / memory write -> all commands + host / memory read + host read */
   B_FULL1,      /* the same through vkCmdPipelineBarrier */
   B_FULLKHR,    /* ... through vkCmdPipelineBarrier2KHR */
   B_NOHOST,     /* without the host: a barrier between commands only */
   B_SRCSTAGE,   /* from the compute stage only */
   B_ACCESS,     /* shader writes only */
   B_TWO,        /* two memory barriers in the call */
   B_BUFFER,     /* with a buffer barrier */
   B_FULL1_BUF,  /* vkCmdPipelineBarrier with a buffer barrier */
   B_FULL1_SRC,  /* vkCmdPipelineBarrier without the host */
};
static void
cmd_barrier(VkCommandBuffer cb, int kind, VkBuffer buf)
{
   VkMemoryBarrier2 m[2] = { { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                               .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
                               .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT,
                               .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_HOST_READ_BIT } };
   const VkBufferMemoryBarrier2 bb = { .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
                                       .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                       .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
                                       .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                       .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT,
                                       .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                       .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .buffer = buf,
                                       .size = VK_WHOLE_SIZE };
   VkDependencyInfo di = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = m };
   if (kind == B_FULL1 || kind == B_FULL1_BUF || kind == B_FULL1_SRC) {
      const VkMemoryBarrier m1 = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                                   .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT |
                                                    (kind == B_FULL1_SRC ? 0 : VK_ACCESS_HOST_READ_BIT) };
      const VkBufferMemoryBarrier b1 = { .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
                                         .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                                         .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT,
                                         .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                         .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .buffer = buf,
                                         .size = VK_WHOLE_SIZE };
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                           VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | (kind == B_FULL1_SRC ? 0 : VK_PIPELINE_STAGE_HOST_BIT),
                           0, 1, &m1, kind == B_FULL1_BUF ? 1 : 0, &b1, 0, NULL);
      return;
   }
   switch (kind) {
   case B_NOHOST:
      m[0].dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
      m[0].dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT;
      break;
   case B_SRCSTAGE:
      m[0].srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
      break;
   case B_ACCESS:
      m[0].srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
      break;
   case B_TWO:
      m[1] = m[0];
      di.memoryBarrierCount = 2;
      break;
   case B_BUFFER:
      di.bufferMemoryBarrierCount = 1;
      di.pBufferMemoryBarriers = &bb;
      break;
   default:
      break;
   }
   if (kind == B_FULLKHR)
      vkCmdPipelineBarrier2KHR(cb, &di);
   else
      vkCmdPipelineBarrier2(cb, &di);
}

/* a command buffer recorded as vkd3d-proton's barrier command buffer */
static void
record_barrier(const struct fam *f, VkCommandBuffer cb)
{
   begin(cb, SIM);
   cmd_barrier(cb, B_FULL, VK_NULL_HANDLE);
   CHECK_VK(vkEndCommandBuffer(cb));
   model_candidate(f, cb, J_N);
}

/* ---- waits ---- */
static bool
wait_fence(VkFence fence)
{
   const VkResult r = vkWaitForFences(dev, 1, &fence, VK_TRUE, wait_ns);
   if (r != VK_SUCCESS && !(record_only && r == VK_TIMEOUT)) {
      printf("FAIL vkWaitForFences = %d\n", (int)r);
      exit(2);
   }
   CHECK_VK(vkResetFences(dev, 1, &fence));
   return r == VK_SUCCESS;
}

static bool
wait_timeline(VkSemaphore s, uint64_t v)
{
   const VkSemaphoreWaitInfo wi = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1,
                                    .pSemaphores = &s, .pValues = &v };
   const VkResult r = vkWaitSemaphores(dev, &wi, wait_ns);
   if (r != VK_SUCCESS && !(record_only && r == VK_TIMEOUT)) {
      printf("FAIL vkWaitSemaphores = %d\n", (int)r);
      exit(2);
   }
   return r == VK_SUCCESS;
}

/* ---- a thread's command buffers: the chain ----
 * Command buffer j of the chain copies word j - 1 of the buffer to word j (the first one: the seed, which the host
 * wrote into another buffer before the submission), behind a barrier for the copy before it. After a submission of
 * the first n of them, words 0 to n - 1 hold the seed if and only if all n ran, in order. */
#define MAXW 25
struct ctx {
   struct fam *f;
   VkCommandPool pool;    /* the work, with RESET_COMMAND_BUFFER */
   VkCommandPool bpool;   /* the barrier command buffer's, as vkd3d-proton's barrier pool */
   VkCommandBuffer bar, w[MAXW];
   struct tbuf src, buf;
   VkSemaphore tl, tl2, bin;
   uint64_t tlv, tl2v;
   VkFence fence;
   uint32_t seed;
};

static VkSemaphore
make_semaphore(bool timeline)
{
   const VkSemaphoreTypeCreateInfo ti = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                                          .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE };
   const VkSemaphoreCreateInfo si = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = timeline ? &ti : NULL };
   VkSemaphore s;
   CHECK_VK(vkCreateSemaphore(dev, &si, NULL, &s));
   return s;
}

static void
record_copy(VkCommandBuffer cb, VkCommandBufferUsageFlags flags, bool after_write, VkBuffer src, VkDeviceSize so,
            VkBuffer dst, VkDeviceSize doff)
{
   begin(cb, flags);
   if (after_write) {
      /* the copy before this one wrote what this one reads */
      const VkBufferMemoryBarrier2 bb = { .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
                                          .srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                                          .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                          .dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                                          .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                          .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .buffer = src,
                                          .size = VK_WHOLE_SIZE };
      const VkDependencyInfo di = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .bufferMemoryBarrierCount = 1,
                                    .pBufferMemoryBarriers = &bb };
      vkCmdPipelineBarrier2(cb, &di);
   }
   const VkBufferCopy r = { so, doff, 4 };
   vkCmdCopyBuffer(cb, src, dst, 1, &r);
   CHECK_VK(vkEndCommandBuffer(cb));
}

/* bflags: the flags of the barrier command buffer's pool (vkd3d-proton: none; RESET_COMMAND_BUFFER for a test that
 * records it again) */
static void
ctx_init(struct ctx *c, struct fam *f, VkCommandPoolCreateFlags bflags)
{
   memset(c, 0, sizeof(*c));
   c->f = f;
   c->pool = make_pool(f, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT);
   c->bpool = make_pool(f, bflags);
   alloc_cbs(c->pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, MAXW, c->w);
   alloc_cbs(c->bpool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1, &c->bar);
   c->src = make_buffer(64, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
   c->buf = make_buffer(4 * (MAXW + 8), VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
   c->tl = make_semaphore(true);
   c->tl2 = make_semaphore(true);
   c->bin = make_semaphore(false);
   const VkFenceCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
   CHECK_VK(vkCreateFence(dev, &fi, NULL, &c->fence));
   record_copy(c->w[0], 0, false, c->src.b, 0, c->buf.b, 0);
   for (uint32_t j = 1; j < MAXW; j++)
      record_copy(c->w[j], 0, true, c->buf.b, 4 * (j - 1), c->buf.b, 4 * j);
   record_barrier(f, c->bar);
   c->seed = 0x51000000u + f->index * 0x10000u;
}

/* how a submission of the chain is put together */
enum {
   SH_FENCE = 1,        /* the call's fence, waited for */
   SH_TIMELINE = 2,     /* the last submit info with command buffers signals the timeline semaphore, waited for */
   SH_TRANSITION = 4,   /* a first submit info with the first command buffer signals a binary semaphore that the
                         * second one waits for (vkd3d-proton's initial transitions) */
   SH_TAIL = 8,         /* a last submit info without command buffers signals a second timeline semaphore (its
                         * swap chain blit) */
   SH_LEGACY = 16,      /* vkQueueSubmit */
   SH_KHR = 32,         /* vkQueueSubmit2KHR */
   SH_OWN = 64,         /* the tail command buffers in a submit info of their own */
   SH_CHAIN = 128,      /* a pNext chain on the submit info of the tail command buffers that the layer does not
                         * know: VkFrameBoundaryEXT, with SH_LEGACY VkDeviceGroupSubmitInfo */
   SH_MANY = 256,       /* every command buffer in a submit info of its own (the tail with the last one) */
};
struct shape {
   uint32_t ncb;                /* command buffers of the chain */
   VkCommandBuffer head;        /* in front of them */
   VkCommandBuffer mid;         /* after the first of them */
   VkCommandBuffer tail[3];     /* after them */
   uint32_t ntail;
   unsigned flags;
};

/* Submits it, waits, and checks that every command buffer of the chain ran in order and that the host sees it.
 * *dropped: what the rules allow the layer to leave out of this call. */
#define MAXI 28
static bool
chain_submit(struct ctx *c, const struct shape *s, unsigned *dropped, char *why, size_t whylen)
{
   VkCommandBufferSubmitInfo cbi[MAXW + 8];
   VkCommandBuffer cbl[MAXW + 8];
   struct flat flat[MAXW + 8];
   VkSubmitInfo2 si[MAXI];
   VkSubmitInfo sl[MAXI];
   uint32_t first[MAXI + 1], ni = 0, n = 0;
   memset(cbi, 0, sizeof(cbi));
   memset(si, 0, sizeof(si));
   memset(sl, 0, sizeof(sl));
   memset(flat, 0, sizeof(flat));
#define PUSH(cb_)                                                        \
   do {                                                                  \
      cbi[n].sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;        \
      cbi[n].commandBuffer = cbl[n] = flat[n].cb = (cb_);                 \
      n++;                                                               \
   } while (0)
#define CUT() (first[++ni] = n)
   first[0] = 0;
   if (s->head)
      PUSH(s->head);
   for (uint32_t j = 0; j < s->ncb; j++) {
      PUSH(c->w[j]);
      if (j == 0 && s->mid)
         PUSH(s->mid);
      if (((s->flags & SH_TRANSITION) && j == 0) || ((s->flags & SH_MANY) && j + 1 < s->ncb))
         CUT();
   }
   if ((s->flags & SH_OWN) && n > first[ni])
      CUT();
   const uint32_t tail_info = ni;
   for (uint32_t k = 0; k < s->ntail; k++)
      PUSH(s->tail[k]);
   CUT();
   const uint32_t last_cb_info = ni - 1;   /* the last submit info with command buffers (or the only, empty one) */
   if (s->flags & SH_TAIL)
      CUT();
   /* the semaphores */
   const VkSemaphoreSubmitInfo bin_signal = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = c->bin,
                                              .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT };
   const VkSemaphoreSubmitInfo tl_signal = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = c->tl,
                                             .value = c->tlv + 1, .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT };
   const VkSemaphoreSubmitInfo tl2_signal = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = c->tl2,
                                              .value = c->tl2v + 1,
                                              .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT };
   const VkFrameBoundaryEXT fb = { .sType = VK_STRUCTURE_TYPE_FRAME_BOUNDARY_EXT };
   /* (vkQueueSubmit: the values of the timeline semaphores a submit info signals; a binary one's is ignored) */
   const uint64_t zero = 0, tl_value = c->tlv + 1, tl2_value = c->tl2v + 1;
   const VkPipelineStageFlags all = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
   VkTimelineSemaphoreSubmitInfo ts[MAXI];
   memset(ts, 0, sizeof(ts));
   for (uint32_t i = 0; i < ni; i++) {
      si[i].sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
      si[i].commandBufferInfoCount = first[i + 1] - first[i];
      si[i].pCommandBufferInfos = &cbi[first[i]];
      sl[i].sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
      sl[i].commandBufferCount = first[i + 1] - first[i];
      sl[i].pCommandBuffers = &cbl[first[i]];
      ts[i].sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
      if ((s->flags & SH_TRANSITION) && i == 0) {
         si[i].signalSemaphoreInfoCount = 1;
         si[i].pSignalSemaphoreInfos = &bin_signal;
         sl[i].signalSemaphoreCount = 1;
         sl[i].pSignalSemaphores = &c->bin;
         ts[i].signalSemaphoreValueCount = 1;
         ts[i].pSignalSemaphoreValues = &zero;
         sl[i].pNext = &ts[i];
      }
      if ((s->flags & SH_TRANSITION) && i == 1) {
         si[i].waitSemaphoreInfoCount = 1;
         si[i].pWaitSemaphoreInfos = &bin_signal;
         sl[i].waitSemaphoreCount = 1;
         sl[i].pWaitSemaphores = &c->bin;
         sl[i].pWaitDstStageMask = &all;
         ts[i].waitSemaphoreValueCount = 1;
         ts[i].pWaitSemaphoreValues = &zero;
         sl[i].pNext = &ts[i];
      }
      if ((s->flags & SH_TIMELINE) && i == last_cb_info) {
         si[i].signalSemaphoreInfoCount = 1;
         si[i].pSignalSemaphoreInfos = &tl_signal;
         sl[i].signalSemaphoreCount = 1;
         sl[i].pSignalSemaphores = &c->tl;
         ts[i].signalSemaphoreValueCount = 1;
         ts[i].pSignalSemaphoreValues = &tl_value;
         sl[i].pNext = &ts[i];
      }
      if ((s->flags & SH_TAIL) && i == ni - 1) {
         si[i].signalSemaphoreInfoCount = 1;
         si[i].pSignalSemaphoreInfos = &tl2_signal;
         sl[i].signalSemaphoreCount = 1;
         sl[i].pSignalSemaphores = &c->tl2;
         ts[i].signalSemaphoreValueCount = 1;
         ts[i].pSignalSemaphoreValues = &tl2_value;
         sl[i].pNext = &ts[i];
      }
      if ((s->flags & SH_CHAIN) && i == tail_info) {
         si[i].pNext = &fb;
         for (uint32_t k = first[i]; k < first[i + 1]; k++)
            flat[k].chain = true;
      }
   }
   /* (vkQueueSubmit: the device masks of a group of one device, an entry per command buffer and semaphore) */
   static const uint32_t zeros[4] = { 0 };
   uint32_t ones[MAXW + 8];
   for (uint32_t k = 0; k < MAXW + 8; k++)
      ones[k] = 1;
   VkDeviceGroupSubmitInfo dg = { .sType = VK_STRUCTURE_TYPE_DEVICE_GROUP_SUBMIT_INFO };
   if ((s->flags & SH_CHAIN) && (s->flags & SH_LEGACY)) {
      dg.pNext = sl[tail_info].pNext;
      dg.waitSemaphoreCount = sl[tail_info].waitSemaphoreCount;
      dg.pWaitSemaphoreDeviceIndices = zeros;
      dg.commandBufferCount = sl[tail_info].commandBufferCount;
      dg.pCommandBufferDeviceMasks = ones;
      dg.signalSemaphoreCount = sl[tail_info].signalSemaphoreCount;
      dg.pSignalSemaphoreDeviceIndices = zeros;
      sl[tail_info].pNext = &dg;
   }
#undef PUSH
#undef CUT
   /* the seed of this submission */
   c->seed++;
   c->src.map[0] = c->seed;
   *dropped = model_call(ni, flat, n);
   const VkFence fence = (s->flags & SH_FENCE) ? c->fence : VK_NULL_HANDLE;
   pthread_mutex_lock(&c->f->lock);
   VkResult r;
   if (s->flags & SH_LEGACY)
      r = vkQueueSubmit(c->f->queue, ni, sl, fence);
   else if (s->flags & SH_KHR)
      r = vkQueueSubmit2KHR(c->f->queue, ni, si, fence);
   else
      r = vkQueueSubmit2(c->f->queue, ni, si, fence);
   if (r == VK_SUCCESS && !(s->flags & (SH_FENCE | SH_TIMELINE | SH_TAIL)))
      r = vkQueueWaitIdle(c->f->queue);
   pthread_mutex_unlock(&c->f->lock);
   if (r != VK_SUCCESS) {
      snprintf(why, whylen, "the submission returned %d", (int)r);
      return false;
   }
   bool done = true;
   if (s->flags & SH_TIMELINE)
      done &= wait_timeline(c->tl, ++c->tlv);
   if (s->flags & SH_TAIL)
      done &= wait_timeline(c->tl2, ++c->tl2v);
   if (s->flags & SH_FENCE)
      done &= wait_fence(c->fence);
   if (record_only) {
      if (!done) {
         /* nothing completes on a driver without a GPU: no state may be left pending for the next case */
         pthread_mutex_lock(&c->f->lock);
         vkQueueWaitIdle(c->f->queue);
         pthread_mutex_unlock(&c->f->lock);
      }
      return true;
   }
   for (uint32_t j = 0; j < s->ncb; j++)
      if (c->buf.map[j] != c->seed) {
         snprintf(why, whylen, "after %u command buffers word %u is 0x%x, not 0x%x", s->ncb, j, c->buf.map[j],
                  c->seed);
         return false;
      }
   return true;
}

/* `rounds` submissions of a shape; want: the barrier command buffers the rules let the layer leave out of each, on a
 * family where it acts */
static void
chain_case(struct ctx *c, const char *name, const struct shape *s, unsigned want)
{
   char full[160], why[200] = "";
   snprintf(full, sizeof(full), "fam%u %s", c->f->index, name);
   mark_case(full, "begin");
   bool ok = true;
   unsigned dropped = 0;
   for (int r = 0; r < rounds && ok; r++) {
      ok = chain_submit(c, s, &dropped, why, sizeof(why));
      if (ok && dropped != (c->f->eligible ? want : 0)) {
         snprintf(why, sizeof(why), "the test's rules leave %u command buffers out, the case says %u", dropped,
                  c->f->eligible ? want : 0);
         ok = false;
      }
   }
   result(full, ok, "%s", ok ? "" : why);
}

/* ---- shape: what vkd3d-proton submits ---- */
static void
group_shape(struct ctx *c)
{
   static const uint32_t counts[] = { 1, 2, 11, MAXW };
   char name[100];
   for (unsigned k = 0; k < 4; k++) {
      snprintf(name, sizeof(name), "shape: %u command buffers + barrier, timeline, fence", counts[k]);
      chain_case(c, name, &(struct shape){ .ncb = counts[k], .tail = { c->bar }, .ntail = 1,
                                            .flags = SH_TIMELINE | SH_FENCE }, 1);
   }
   chain_case(c, "shape: 3 + barrier, timeline only",
              &(struct shape){ .ncb = 3, .tail = { c->bar }, .ntail = 1, .flags = SH_TIMELINE }, 1);
   chain_case(c, "shape: 3 + barrier, no semaphore, no fence",
              &(struct shape){ .ncb = 3, .tail = { c->bar }, .ntail = 1 }, 1);
   chain_case(c, "shape: transition info, then 4 + barrier",
              &(struct shape){ .ncb = 5, .tail = { c->bar }, .ntail = 1, .flags = SH_TRANSITION | SH_TIMELINE }, 1);
   chain_case(c, "shape: 2 + barrier, then an info that only signals",
              &(struct shape){ .ncb = 2, .tail = { c->bar }, .ntail = 1, .flags = SH_TIMELINE | SH_TAIL }, 1);
   chain_case(c, "shape: the barrier alone, fence",
              &(struct shape){ .ncb = 0, .tail = { c->bar }, .ntail = 1, .flags = SH_FENCE }, 1);
   chain_case(c, "shape: the barrier alone, timeline and an info that only signals",
              &(struct shape){ .ncb = 0, .tail = { c->bar }, .ntail = 1, .flags = SH_TIMELINE | SH_TAIL }, 1);
   chain_case(c, "shape: 3 command buffers, no barrier",
              &(struct shape){ .ncb = 3, .flags = SH_TIMELINE | SH_FENCE }, 0);
   chain_case(c, "shape: an info without command buffers that signals",
              &(struct shape){ .ncb = 0, .flags = SH_TIMELINE | SH_FENCE }, 0);
   chain_case(c, "shape: vkQueueSubmit, 3 + barrier, timeline, fence",
              &(struct shape){ .ncb = 3, .tail = { c->bar }, .ntail = 1, .flags = SH_LEGACY | SH_TIMELINE | SH_FENCE },
              1);
   chain_case(c, "shape: vkQueueSubmit, transition info, 2 + barrier, tail",
              &(struct shape){ .ncb = 3, .tail = { c->bar }, .ntail = 1,
                               .flags = SH_LEGACY | SH_TRANSITION | SH_TIMELINE | SH_TAIL }, 1);
   chain_case(c, "shape: vkQueueSubmit, the barrier alone",
              &(struct shape){ .ncb = 0, .tail = { c->bar }, .ntail = 1, .flags = SH_LEGACY | SH_FENCE }, 1);
   if (vkQueueSubmit2KHR)
      chain_case(c, "shape: vkQueueSubmit2KHR, 3 + barrier, timeline, fence",
                 &(struct shape){ .ncb = 3, .tail = { c->bar }, .ntail = 1, .flags = SH_KHR | SH_TIMELINE | SH_FENCE },
                 1);
   else
      result("shape: vkQueueSubmit2KHR", -1, "no VK_KHR_synchronization2");
   /* calls without any submit info: with a fence, and without */
   snprintf(name, sizeof(name), "fam%u shape: empty calls", c->f->index);
   mark_case(name, "begin");
   bool ok = true;
   for (int r = 0; r < rounds; r++) {
      model_call(0, NULL, 0);
      model_call(0, NULL, 0);
      model_call(0, NULL, 0);
      pthread_mutex_lock(&c->f->lock);
      CHECK_VK(vkQueueSubmit2(c->f->queue, 0, NULL, c->fence));
      CHECK_VK(vkQueueSubmit2(c->f->queue, 0, NULL, VK_NULL_HANDLE));
      CHECK_VK(vkQueueSubmit(c->f->queue, 0, NULL, VK_NULL_HANDLE));
      pthread_mutex_unlock(&c->f->lock);
      ok &= wait_fence(c->fence) || record_only;
   }
   result(name, ok, "%s", ok ? "" : "the fence of an empty call was not signalled");
}

/* ---- place: where the barrier command buffer stays, and where two go ---- */
static void
group_place(struct ctx *c)
{
   VkCommandBuffer bar2;
   alloc_cbs(c->bpool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1, &bar2);
   record_barrier(c->f, bar2);
   chain_case(c, "place: barrier, then 2 command buffers (stays)",
              &(struct shape){ .ncb = 2, .head = c->bar, .flags = SH_TIMELINE | SH_FENCE }, 0);
   chain_case(c, "place: barrier between 2 command buffers (stays)",
              &(struct shape){ .ncb = 2, .mid = c->bar, .flags = SH_TIMELINE | SH_FENCE }, 0);
   chain_case(c, "place: 1 + barrier, then an info with a command buffer (stays)",
              &(struct shape){ .ncb = 2, .mid = c->bar, .flags = SH_TRANSITION | SH_TIMELINE }, 0);
   chain_case(c, "place: barrier in both infos (the last one goes)",
              &(struct shape){ .ncb = 2, .mid = c->bar, .tail = { bar2 }, .ntail = 1,
                               .flags = SH_TRANSITION | SH_TIMELINE }, 1);
   chain_case(c, "place: front, between and end (the last one goes)",
              &(struct shape){ .ncb = 3, .head = c->bar, .mid = c->bar, .tail = { c->bar }, .ntail = 1,
                               .flags = SH_FENCE }, 1);
   chain_case(c, "place: 2 + two barrier command buffers (both go)",
              &(struct shape){ .ncb = 2, .tail = { c->bar, bar2 }, .ntail = 2, .flags = SH_TIMELINE | SH_FENCE }, 2);
   chain_case(c, "place: 2 + the same barrier command buffer twice (both go)",
              &(struct shape){ .ncb = 2, .tail = { c->bar, c->bar }, .ntail = 2, .flags = SH_FENCE }, 2);
   chain_case(c, "place: 2, then an info with two barriers, then a tail (both go)",
              &(struct shape){ .ncb = 2, .tail = { c->bar, bar2 }, .ntail = 2,
                               .flags = SH_OWN | SH_TIMELINE | SH_TAIL }, 2);
   chain_case(c, "place: vkQueueSubmit, 2, then an info with two barriers (both go)",
              &(struct shape){ .ncb = 2, .tail = { c->bar, bar2 }, .ntail = 2, .flags = SH_LEGACY | SH_OWN | SH_FENCE },
              2);
   chain_case(c, "place: 9 infos, the last with 1 + barrier (stays: too many infos)",
              &(struct shape){ .ncb = 9, .tail = { c->bar }, .ntail = 1, .flags = SH_MANY | SH_FENCE }, 0);
   chain_case(c, "place: 8 infos, the last with 1 + barrier (goes)",
              &(struct shape){ .ncb = 8, .tail = { c->bar }, .ntail = 1, .flags = SH_MANY | SH_FENCE }, 1);
   chain_case(c, "place: vkQueueSubmit, 2 + barrier, device masks chained (stays)",
              &(struct shape){ .ncb = 2, .tail = { c->bar }, .ntail = 1,
                               .flags = SH_LEGACY | SH_CHAIN | SH_TIMELINE | SH_FENCE }, 0);
   if (has_frame_boundary)
      chain_case(c, "place: 2 + barrier in an info with a pNext chain (stays)",
                 &(struct shape){ .ncb = 2, .tail = { c->bar }, .ntail = 1, .flags = SH_CHAIN | SH_FENCE }, 0);
   else
      result("place: 2 + barrier in an info with a pNext chain (stays)", -1, "no VK_EXT_frame_boundary");
   pthread_mutex_lock(&c->f->lock);
   vkQueueWaitIdle(c->f->queue);
   pthread_mutex_unlock(&c->f->lock);
   model_gone(bar2);
   vkFreeCommandBuffers(dev, c->bpool, 1, &bar2);
}

/* ---- compute and graphics pipelines (groups look and cross) ---- */
#define XWORDS 65536u
static struct {
   bool ok;
   VkPipelineLayout layout;
   VkPipeline write, check;
   VkDescriptorSet set;
   struct tbuf x, res;
} cs;
static struct {
   bool ok;
   VkPipeline pipe;
   VkPipelineLayout layout;
   VkImage img;
   VkImageView view;
   struct tbuf vb, stage, back;
} gr;

static VkShaderModule
shader(const uint32_t *code, size_t bytes)
{
   const VkShaderModuleCreateInfo mi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = bytes,
                                         .pCode = code };
   VkShaderModule m;
   CHECK_VK(vkCreateShaderModule(dev, &mi, NULL, &m));
   return m;
}

static void
init_compute(void)
{
   cs.x = make_buffer(4 * XWORDS, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                                     VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
   cs.res = make_buffer(4 * XWORDS, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
   const VkDescriptorSetLayoutBinding b[4] = {
      { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
      { 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
      { 2, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
      { 3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
   };
   const VkDescriptorSetLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                .bindingCount = 4, .pBindings = b };
   VkDescriptorSetLayout sl;
   CHECK_VK(vkCreateDescriptorSetLayout(dev, &li, NULL, &sl));
   const VkPushConstantRange pr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 12 };
   const VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                            .pSetLayouts = &sl, .pushConstantRangeCount = 1,
                                            .pPushConstantRanges = &pr };
   CHECK_VK(vkCreatePipelineLayout(dev, &pli, NULL, &cs.layout));
   VkComputePipelineCreateInfo ci[2];
   memset(ci, 0, sizeof(ci));
   for (int k = 0; k < 2; k++) {
      ci[k].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
      ci[k].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
      ci[k].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
      ci[k].stage.module = k ? shader(submittest_check, sizeof(submittest_check))
                             : shader(submittest_write, sizeof(submittest_write));
      ci[k].stage.pName = "main";
      ci[k].layout = cs.layout;
   }
   CHECK_VK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci[0], NULL, &cs.write));
   CHECK_VK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci[1], NULL, &cs.check));
   const VkDescriptorPoolSize ps[3] = { { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 },
                                        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1 },
                                        { VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1 } };
   const VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1,
                                            .poolSizeCount = 3, .pPoolSizes = ps };
   VkDescriptorPool dp;
   CHECK_VK(vkCreateDescriptorPool(dev, &dpi, NULL, &dp));
   const VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                            .descriptorPool = dp, .descriptorSetCount = 1, .pSetLayouts = &sl };
   CHECK_VK(vkAllocateDescriptorSets(dev, &ai, &cs.set));
   const VkBufferViewCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, .buffer = cs.x.b,
                                       .format = VK_FORMAT_R32_UINT, .range = VK_WHOLE_SIZE };
   VkBufferView view;
   CHECK_VK(vkCreateBufferView(dev, &vi, NULL, &view));
   const VkDescriptorBufferInfo bx = { cs.x.b, 0, VK_WHOLE_SIZE }, bu = { cs.x.b, 0, 4096 },
                                br = { cs.res.b, 0, VK_WHOLE_SIZE };
   const VkWriteDescriptorSet w[4] = {
      { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = cs.set, .dstBinding = 0, .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bx },
      { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = cs.set, .dstBinding = 1, .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &bu },
      { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = cs.set, .dstBinding = 2, .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, .pTexelBufferView = &view },
      { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = cs.set, .dstBinding = 3, .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &br },
   };
   vkUpdateDescriptorSets(dev, 4, w, 0, NULL);
   cs.ok = true;
}

/* a dispatch of the write or the check shader over the whole buffer: no barrier of its own */
static void
cmd_dispatch(VkCommandBuffer cb, bool check, uint32_t round, uint32_t fill)
{
   const uint32_t pc[3] = { round, XWORDS, fill };
   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, check ? cs.check : cs.write);
   vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, cs.layout, 0, 1, &cs.set, 0, NULL);
   vkCmdPushConstants(cb, cs.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 12, pc);
   vkCmdDispatch(cb, XWORDS / 64, 1, 1);
}

#define XF(round, i) ((uint32_t)(i) * 2654435761u + (uint32_t)(round) * 40503u + 1u)
#define TW 16u   /* the render target's width and height */

static void
init_graphics(void)
{
   const VkImageCreateInfo ii = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                                  .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = { TW, TW, 1 }, .mipLevels = 1,
                                  .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                  .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT };
   CHECK_VK(vkCreateImage(dev, &ii, NULL, &gr.img));
   VkMemoryRequirements mr;
   vkGetImageMemoryRequirements(dev, gr.img, &mr);
   const VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                                      .memoryTypeIndex = memory_type(mr.memoryTypeBits, 0) };
   VkDeviceMemory mem;
   CHECK_VK(vkAllocateMemory(dev, &mai, NULL, &mem));
   CHECK_VK(vkBindImageMemory(dev, gr.img, mem, 0));
   const VkImageViewCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = gr.img,
                                      .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
                                      .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
   CHECK_VK(vkCreateImageView(dev, &vi, NULL, &gr.view));
   gr.vb = make_buffer(64, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
   gr.stage = make_buffer(64, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
   gr.back = make_buffer(4 * TW * TW, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
   const VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
   CHECK_VK(vkCreatePipelineLayout(dev, &pli, NULL, &gr.layout));
   const VkPipelineShaderStageCreateInfo st[2] = {
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
        .module = shader(submittest_vert, sizeof(submittest_vert)), .pName = "main" },
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
        .module = shader(submittest_frag, sizeof(submittest_frag)), .pName = "main" },
   };
   const VkVertexInputBindingDescription vb = { 0, 4, VK_VERTEX_INPUT_RATE_VERTEX };
   const VkVertexInputAttributeDescription va = { 0, 0, VK_FORMAT_R8G8B8A8_UNORM, 0 };
   const VkPipelineVertexInputStateCreateInfo vis = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
                                                      .vertexBindingDescriptionCount = 1,
                                                      .pVertexBindingDescriptions = &vb,
                                                      .vertexAttributeDescriptionCount = 1,
                                                      .pVertexAttributeDescriptions = &va };
   const VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                       .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
   const VkViewport vp = { 0, 0, TW, TW, 0, 1 };
   const VkRect2D sc = { { 0, 0 }, { TW, TW } };
   const VkPipelineViewportStateCreateInfo vs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                                  .viewportCount = 1, .pViewports = &vp, .scissorCount = 1,
                                                  .pScissors = &sc };
   const VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                       .polygonMode = VK_POLYGON_MODE_FILL,
                                                       .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1 };
   const VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                     .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
   const VkPipelineColorBlendAttachmentState att = { .colorWriteMask = 0xf };
   const VkPipelineColorBlendStateCreateInfo cb = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                                    .attachmentCount = 1, .pAttachments = &att };
   const VkFormat fmt = VK_FORMAT_R8G8B8A8_UNORM;
   const VkPipelineRenderingCreateInfo ri = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                              .colorAttachmentCount = 1, .pColorAttachmentFormats = &fmt };
   const VkGraphicsPipelineCreateInfo gi = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri,
                                             .stageCount = 2, .pStages = st, .pVertexInputState = &vis,
                                             .pInputAssemblyState = &ia, .pViewportState = &vs,
                                             .pRasterizationState = &rs, .pMultisampleState = &ms,
                                             .pColorBlendState = &cb, .layout = gr.layout };
   CHECK_VK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gi, NULL, &gr.pipe));
   gr.ok = true;
}

static void
image_barrier(VkCommandBuffer cb, VkPipelineStageFlags2 ss, VkAccessFlags2 sa, VkImageLayout from,
              VkPipelineStageFlags2 ds, VkAccessFlags2 da, VkImageLayout to)
{
   const VkImageMemoryBarrier2 ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = ss,
                                      .srcAccessMask = sa, .dstStageMask = ds, .dstAccessMask = da, .oldLayout = from,
                                      .newLayout = to, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = gr.img,
                                      .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
   const VkDependencyInfo di = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1,
                                 .pImageMemoryBarriers = &ib };
   vkCmdPipelineBarrier2(cb, &di);
}

/* a pass that draws the triangle with the colours of the vertex buffer over the whole target (the target's old
 * contents are not kept), with the image barriers a pass has to have and none for the vertex buffer */
static void
cmd_draw(VkCommandBuffer cb)
{
   image_barrier(cb, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0, VK_IMAGE_LAYOUT_UNDEFINED,
                 VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
   const VkRenderingAttachmentInfo at = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = gr.view,
                                          .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                          .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                          .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
   const VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, { TW, TW } },
                                .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &at };
   vkCmdBeginRendering(cb, &ri);
   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, gr.pipe);
   const VkDeviceSize zero = 0;
   vkCmdBindVertexBuffers(cb, 0, 1, &gr.vb.b, &zero);
   vkCmdDraw(cb, 3, 1, 0, 0);
   vkCmdEndRendering(cb);
}

/* the target into the read-back buffer */
static void
cmd_readback(VkCommandBuffer cb)
{
   image_barrier(cb, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                 VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
   const VkBufferImageCopy r = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                 .imageExtent = { TW, TW, 1 } };
   vkCmdCopyImageToBuffer(cb, gr.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, gr.back.b, 1, &r);
}

/* every pixel of the read-back buffer is the colour */
static bool
pixels_are(uint32_t colour, char *why, size_t whylen)
{
   for (uint32_t i = 0; i < TW * TW; i++)
      if (gr.back.map[i] != colour) {
         snprintf(why, whylen, "pixel %u is 0x%08x, not 0x%08x", i, gr.back.map[i], colour);
         return false;
      }
   return true;
}

/* one call with these command buffers in one submit info and a fence, waited for; returns what the rules leave out */
static unsigned
submit_wait(struct ctx *c, uint32_t n, const VkCommandBuffer *cbs)
{
   VkCommandBufferSubmitInfo cbi[8];
   struct flat flat[8];
   memset(cbi, 0, sizeof(cbi));
   memset(flat, 0, sizeof(flat));
   for (uint32_t i = 0; i < n; i++) {
      cbi[i].sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
      cbi[i].commandBuffer = flat[i].cb = cbs[i];
   }
   const VkSubmitInfo2 si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = n,
                              .pCommandBufferInfos = cbi };
   const unsigned dropped = model_call(1, flat, n);
   pthread_mutex_lock(&c->f->lock);
   CHECK_VK(vkQueueSubmit2(c->f->queue, 1, &si, c->fence));
   pthread_mutex_unlock(&c->f->lock);
   if (!wait_fence(c->fence)) {
      pthread_mutex_lock(&c->f->lock);
      vkQueueWaitIdle(c->f->queue);
      pthread_mutex_unlock(&c->f->lock);
   }
   return dropped;
}

/* ---- look: begun like the barrier command buffer, but not one ---- */
/* A command buffer of its own pool, begun with SIMULTANEOUS_USE, with `record` in it, submitted `rounds` times
 * behind one command buffer of the chain. The word its copy, fill or update writes must be there every time (the
 * host clears it in between). what: J_N if the rules take it for a barrier command buffer, else why not. */
struct look {
   struct ctx *c;
   VkCommandBuffer cb;
   uint32_t value;    /* what it writes into word LOOKW of the chain's buffer, 0: nothing */
   bool draws;        /* it draws: the target must have the vertex buffer's colour */
};
#define LOOKW (MAXW + 2)

static void
look_case(struct look *l, const char *name, int what)
{
   struct ctx *c = l->c;
   char full[160], why[200] = "";
   snprintf(full, sizeof(full), "fam%u %s", c->f->index, name);
   mark_case(full, "begin");
   model_candidate(c->f, l->cb, what);
   const unsigned want = c->f->eligible && what == J_N ? 1 : 0;
   bool ok = true;
   for (int r = 0; r < rounds && ok; r++) {
      c->buf.map[LOOKW] = 0;
      c->src.map[0] = ++c->seed;
      const uint32_t colour = 0xff000000u | (c->seed & 0xffffffu);
      if (l->draws) {
         for (int v = 0; v < 3; v++)
            gr.vb.map[v] = colour;
         memset(gr.back.map, 0, 4 * TW * TW);
      }
      const VkCommandBuffer cbs[2] = { c->w[0], l->cb };
      const unsigned dropped = submit_wait(c, 2, cbs);
      if (dropped != want) {
         snprintf(why, sizeof(why), "the test's rules leave %u command buffers out, the case says %u", dropped, want);
         ok = false;
      } else if (record_only) {
         continue;
      } else if (c->buf.map[0] != c->seed) {
         snprintf(why, sizeof(why), "the command buffer in front of it did not run");
         ok = false;
      } else if (l->value && c->buf.map[LOOKW] != l->value) {
         snprintf(why, sizeof(why), "its write did not happen: the word is 0x%x, not 0x%x", c->buf.map[LOOKW],
                  l->value);
         ok = false;
      } else if (l->draws) {
         /* the draw is in the look-alike, the copy of the target in a command buffer after it */
         begin(c->w[1], 0);
         cmd_readback(c->w[1]);
         CHECK_VK(vkEndCommandBuffer(c->w[1]));
         submit_wait(c, 1, &c->w[1]);
         ok = pixels_are(colour, why, sizeof(why));
      }
   }
   result(full, ok, "%s", ok ? "" : why);
}

static void
group_look(struct ctx *c)
{
   VkCommandPool pool = make_pool(c->f, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT);
   VkCommandBuffer cb, sec;
   alloc_cbs(pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1, &cb);
   alloc_cbs(pool, VK_COMMAND_BUFFER_LEVEL_SECONDARY, 1, &sec);
   struct look l = { .c = c, .cb = cb };
   const bool fill_ok = c->f->flags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT);
   const uint32_t word = 0x600dc0deu;
   const VkBufferCopy copyw = { 4, 4 * LOOKW, 4 };   /* word 1 of the source, which is `word`, into word LOOKW */

   c->src.map[1] = word;
   begin(cb, SIM);
   cmd_barrier(cb, B_FULL, VK_NULL_HANDLE);
   vkCmdCopyBuffer(cb, c->src.b, c->buf.b, 1, &copyw);
   CHECK_VK(vkEndCommandBuffer(cb));
   l.value = word;
   look_case(&l, "look: barrier, then a copy", J_OTHER);

   begin(cb, SIM);
   vkCmdCopyBuffer(cb, c->src.b, c->buf.b, 1, &copyw);
   cmd_barrier(cb, B_FULL, VK_NULL_HANDLE);
   CHECK_VK(vkEndCommandBuffer(cb));
   look_case(&l, "look: a copy, then the barrier", J_OTHER);

   if (fill_ok) {
      begin(cb, SIM);
      cmd_barrier(cb, B_FULL, VK_NULL_HANDLE);
      vkCmdFillBuffer(cb, c->buf.b, 4 * LOOKW, 4, word);
      CHECK_VK(vkEndCommandBuffer(cb));
      look_case(&l, "look: barrier, then a fill", J_OTHER);

      begin(cb, SIM);
      cmd_barrier(cb, B_FULL, VK_NULL_HANDLE);
      vkCmdUpdateBuffer(cb, c->buf.b, 4 * LOOKW, 4, &word);
      CHECK_VK(vkEndCommandBuffer(cb));
      look_case(&l, "look: barrier, then an update", J_OTHER);
   } else {
      result("look: barrier, then a fill", -1, "a transfer-only queue family");
      result("look: barrier, then an update", -1, "a transfer-only queue family");
   }
   l.value = 0;

   if (cs.ok && (c->f->flags & VK_QUEUE_COMPUTE_BIT)) {
      /* a dispatch: the check shader over the buffer the host filled, its verdicts read back */
      for (uint32_t i = 0; i < XWORDS; i++)
         cs.x.map[i] = XF(7, i);
      memset(cs.res.map, 0, 4 * XWORDS);
      begin(cb, SIM);
      cmd_barrier(cb, B_FULL, VK_NULL_HANDLE);
      cmd_dispatch(cb, true, 7, 0);
      CHECK_VK(vkEndCommandBuffer(cb));
      look_case(&l, "look: barrier, then a dispatch", J_OTHER);
      uint32_t bad = 0;
      for (uint32_t i = 0; i < XWORDS && !record_only; i++)
         bad += cs.res.map[i] != (0xc0de0000u | 7u << 8);
      char full[100];
      snprintf(full, sizeof(full), "fam%u look: ... the dispatch ran", c->f->index);
      result(full, !bad, "%u of %u words without the dispatch's verdict", bad, XWORDS);
   } else {
      result("look: barrier, then a dispatch", -1, "no compute on this queue family");
   }

   if (gr.ok && (c->f->flags & VK_QUEUE_GRAPHICS_BIT)) {
      begin(cb, SIM);
      cmd_barrier(cb, B_FULL, VK_NULL_HANDLE);
      cmd_draw(cb);
      CHECK_VK(vkEndCommandBuffer(cb));
      l.draws = true;
      /* (the pass begins with an image barrier: the first thing after the full barrier is another barrier) */
      look_case(&l, "look: barrier, then a draw", J_BARRIER);
      l.draws = false;
   } else {
      result("look: barrier, then a draw", -1, "no graphics on this queue family");
   }

   static const struct {
      int kind;
      const char *name;
      bool is_barrier;
   } kinds[] = {
      { B_NOHOST, "look: a barrier without the host", false },
      { B_SRCSTAGE, "look: a barrier from the transfer stages only", false },
      { B_ACCESS, "look: a barrier for transfer writes only", false },
      { B_TWO, "look: two memory barriers in one call", false },
      { B_BUFFER, "look: the barrier with a buffer barrier", false },
      { B_FULL1_BUF, "look: vkCmdPipelineBarrier with a buffer barrier", false },
      { B_FULL1_SRC, "look: vkCmdPipelineBarrier without the host", false },
      { B_FULL1, "look: the barrier through vkCmdPipelineBarrier (is one)", true },
      { B_FULLKHR, "look: the barrier through vkCmdPipelineBarrier2KHR (is one)", true },
   };
   for (unsigned k = 0; k < sizeof(kinds) / sizeof(kinds[0]); k++) {
      if (kinds[k].kind == B_FULLKHR && !vkCmdPipelineBarrier2KHR) {
         result(kinds[k].name, -1, "no VK_KHR_synchronization2");
         continue;
      }
      begin(cb, SIM);
      cmd_barrier(cb, kinds[k].kind, c->buf.b);
      CHECK_VK(vkEndCommandBuffer(cb));
      look_case(&l, kinds[k].name, kinds[k].is_barrier ? J_N : J_BARRIER);
   }

   begin(cb, SIM);
   cmd_barrier(cb, B_FULL, VK_NULL_HANDLE);
   cmd_barrier(cb, B_FULL, VK_NULL_HANDLE);
   CHECK_VK(vkEndCommandBuffer(cb));
   look_case(&l, "look: the barrier twice", J_BARRIER);

   begin(cb, SIM);
   CHECK_VK(vkEndCommandBuffer(cb));
   look_case(&l, "look: begun and ended, nothing in it", J_EMPTY);

   /* a secondary command buffer with the barrier (no candidate: not primary), executed by a primary one begun like
    * the barrier command buffer */
   const VkCommandBufferInheritanceInfo inh = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO };
   const VkCommandBufferBeginInfo sbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = SIM,
                                          .pInheritanceInfo = &inh };
   CHECK_VK(vkBeginCommandBuffer(sec, &sbi));
   cmd_barrier(sec, B_FULL, VK_NULL_HANDLE);
   vkCmdCopyBuffer(sec, c->src.b, c->buf.b, 1, &copyw);
   CHECK_VK(vkEndCommandBuffer(sec));
   begin(cb, SIM);
   vkCmdExecuteCommands(cb, 1, &sec);
   CHECK_VK(vkEndCommandBuffer(cb));
   l.value = word;
   look_case(&l, "look: a secondary command buffer executed", J_OTHER);
   l.value = 0;

   /* the barrier alone, but not begun as vkd3d-proton begins it: no candidate at all */
   static const struct {
      VkCommandBufferUsageFlags flags;
      const char *name;
   } other[] = {
      { 0, "look: the barrier, begun without flags" },
      { VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, "look: the barrier, begun for one submission" },
      { SIM | VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, "look: the barrier, begun with both flags" },
   };
   for (unsigned k = 0; k < 3; k++) {
      char full[160], why[200] = "";
      snprintf(full, sizeof(full), "fam%u %s", c->f->index, other[k].name);
      mark_case(full, "begin");
      bool ok = true;
      for (int r = 0; r < rounds && ok; r++) {
         /* (recorded again for every submission: one of them is for one submission only) */
         model_gone(cb);
         begin(cb, other[k].flags);
         cmd_barrier(cb, B_FULL, VK_NULL_HANDLE);
         CHECK_VK(vkEndCommandBuffer(cb));
         c->src.map[0] = ++c->seed;
         const VkCommandBuffer cbs[2] = { c->w[0], cb };
         if (submit_wait(c, 2, cbs) != 0) {
            snprintf(why, sizeof(why), "the test's rules leave it out");
            ok = false;
         } else if (!record_only && c->buf.map[0] != c->seed) {
            snprintf(why, sizeof(why), "the command buffer in front of it did not run");
            ok = false;
         }
      }
      result(full, ok, "%s", ok ? "" : why);
   }

   /* begun as one, with the barrier in it, and never ended: reset instead */
   begin(cb, SIM);
   cmd_barrier(cb, B_FULL, VK_NULL_HANDLE);
   CHECK_VK(vkResetCommandBuffer(cb, 0));
   model_candidate(c->f, cb, J_OPEN);
   char full[100];
   snprintf(full, sizeof(full), "fam%u look: begun, the barrier, reset before its end", c->f->index);
   result(full, 1, "%s", "");

   model_gone(cb);
   vkDestroyCommandPool(dev, pool, NULL);
   /* the chain's second command buffer was recorded over (the draw's read-back): as it was */
   record_copy(c->w[1], 0, true, c->buf.b, 0, c->buf.b, 4);
}

/* ---- life: a barrier command buffer that changes ---- */
static void
group_life(struct ctx *c)
{
   char full[160], why[200] = "";
   VkCommandPool pool = make_pool(c->f, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT);
   VkCommandBuffer cb;
   alloc_cbs(pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1, &cb);
   const uint32_t word = 0x0badf00du;
   const VkBufferCopy copyw = { 4, 4 * LOOKW, 4 };
   c->src.map[1] = word;
   const unsigned one = c->f->eligible ? 1 : 0;

   /* barrier -> work -> barrier -> work, one submission each: left out exactly while it is the barrier */
   snprintf(full, sizeof(full), "fam%u life: recorded again and again, as the barrier and with a copy", c->f->index);
   mark_case(full, "begin");
   bool ok = true;
   for (int r = 0; r < rounds && ok; r++) {
      const bool work = r & 1;
      begin(cb, SIM);
      cmd_barrier(cb, B_FULL, VK_NULL_HANDLE);
      if (work)
         vkCmdCopyBuffer(cb, c->src.b, c->buf.b, 1, &copyw);
      CHECK_VK(vkEndCommandBuffer(cb));
      model_candidate(c->f, cb, work ? J_OTHER : J_N);
      c->buf.map[LOOKW] = 0;
      c->src.map[0] = ++c->seed;
      const VkCommandBuffer cbs[2] = { c->w[0], cb };
      const unsigned dropped = submit_wait(c, 2, cbs);
      if (dropped != (work ? 0 : one)) {
         snprintf(why, sizeof(why), "round %d: the test's rules leave %u command buffers out", r, dropped);
         ok = false;
      } else if (!record_only && (c->buf.map[0] != c->seed || c->buf.map[LOOKW] != (work ? word : 0))) {
         snprintf(why, sizeof(why), "round %d: words 0x%x and 0x%x", r, c->buf.map[0], c->buf.map[LOOKW]);
         ok = false;
      }
   }
   result(full, ok, "%s", ok ? "" : why);

   /* reset, then recorded for one submission with the copy */
   snprintf(full, sizeof(full), "fam%u life: reset, then recorded with a copy", c->f->index);
   mark_case(full, "begin");
   record_barrier(c->f, cb);
   CHECK_VK(vkResetCommandBuffer(cb, 0));
   model_gone(cb);
   record_copy(cb, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, false, c->src.b, 4, c->buf.b, 4 * LOOKW);
   c->buf.map[LOOKW] = 0;
   c->src.map[0] = ++c->seed;
   {
      const VkCommandBuffer cbs[2] = { c->w[0], cb };
      const unsigned dropped = submit_wait(c, 2, cbs);
      ok = dropped == 0 && (record_only || c->buf.map[LOOKW] == word);
      result(full, ok, "left out by the rules %u, the word 0x%x", dropped, c->buf.map[LOOKW]);
   }

   /* freed, and the next command buffer of the pool (very likely the same handle) recorded with the copy */
   snprintf(full, sizeof(full), "fam%u life: freed, a new one recorded with a copy", c->f->index);
   mark_case(full, "begin");
   record_barrier(c->f, cb);
   const VkCommandBuffer old = cb;
   model_gone(cb);
   vkFreeCommandBuffers(dev, pool, 1, &cb);
   alloc_cbs(pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1, &cb);
   begin(cb, SIM);
   vkCmdCopyBuffer(cb, c->src.b, c->buf.b, 1, &copyw);
   CHECK_VK(vkEndCommandBuffer(cb));
   model_candidate(c->f, cb, J_OTHER);
   c->buf.map[LOOKW] = 0;
   c->src.map[0] = ++c->seed;
   {
      const VkCommandBuffer cbs[2] = { c->w[0], cb };
      const unsigned dropped = submit_wait(c, 2, cbs);
      ok = dropped == 0 && (record_only || c->buf.map[LOOKW] == word);
      result(full, ok, "left out by the rules %u, the word 0x%x # the handle is %s", dropped, c->buf.map[LOOKW],
             cb == old ? "the same" : "another");
   }

   /* the pool reset: every command buffer of it is as new */
   snprintf(full, sizeof(full), "fam%u life: the pool reset, then recorded with a copy", c->f->index);
   mark_case(full, "begin");
   VkCommandBuffer four[4];
   alloc_cbs(pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 4, four);
   for (int k = 0; k < 4; k++)
      record_barrier(c->f, four[k]);
   record_barrier(c->f, cb);
   CHECK_VK(vkResetCommandPool(dev, pool, 0));
   for (int k = 0; k < 4; k++)
      model_gone(four[k]);
   model_gone(cb);
   record_copy(cb, 0, false, c->src.b, 4, c->buf.b, 4 * LOOKW);
   c->buf.map[LOOKW] = 0;
   c->src.map[0] = ++c->seed;
   {
      const VkCommandBuffer cbs[2] = { c->w[0], cb };
      const unsigned dropped = submit_wait(c, 2, cbs);
      ok = dropped == 0 && (record_only || c->buf.map[LOOKW] == word);
      result(full, ok, "left out by the rules %u, the word 0x%x", dropped, c->buf.map[LOOKW]);
   }

   /* more barrier command buffers than the layer keeps: those beyond its table are submitted as they are */
   snprintf(full, sizeof(full), "fam%u life: %u barrier command buffers", c->f->index, SLOTS + 6);
   mark_case(full, "begin");
   VkCommandPool many = make_pool(c->f, 0);
   VkCommandBuffer mcb[SLOTS + 6];
   alloc_cbs(many, VK_COMMAND_BUFFER_LEVEL_PRIMARY, SLOTS + 6, mcb);
   for (unsigned k = 0; k < SLOTS + 6; k++)
      record_barrier(c->f, mcb[k]);
   ok = true;
   unsigned total = 0;
   for (unsigned k = 0; k < SLOTS + 6 && ok; k += 5) {
      c->src.map[0] = ++c->seed;
      const VkCommandBuffer cbs[2] = { c->w[0], mcb[k] };
      total += submit_wait(c, 2, cbs);
      ok = record_only || c->buf.map[0] == c->seed;
   }
   result(full, ok, "%s # %u of the submitted ones left out by the rules", ok ? "" : "a command buffer did not run",
          total);
   /* the pool destroyed with them in it */
   for (unsigned k = 0; k < SLOTS + 6; k++)
      model_gone(mcb[k]);
   vkDestroyCommandPool(dev, many, NULL);
   for (int k = 0; k < 4; k++)
      model_gone(four[k]);
   model_gone(cb);
   vkDestroyCommandPool(dev, pool, NULL);
   /* the thread's own barrier command buffer is still one */
   chain_case(c, "life: afterwards, 2 + barrier", &(struct shape){ .ncb = 2, .tail = { c->bar }, .ntail = 1,
                                                                   .flags = SH_TIMELINE | SH_FENCE }, 1);
}

/* ---- cross: a submission reads what the one before it wrote, with only the barrier command buffer between ---- */
static void
group_cross(struct ctx *c)
{
   char full[160], why[200] = "";
   const unsigned one = c->f->eligible ? 1 : 0;
   if (cs.ok && (c->f->flags & VK_QUEUE_COMPUTE_BIT)) {
      for (int variant = 0; variant < 2; variant++) {
         snprintf(full, sizeof(full), "fam%u cross: %s, the next submission's shader reads it three ways",
                  c->f->index, variant ? "a fill" : "a compute shader writes");
         mark_case(full, "begin");
         bool ok = true;
         for (int r = 1; r <= rounds && ok; r++) {
            const uint32_t fill = variant ? 0x1000u + (uint32_t)r : 0;
            /* submission 1: the write, then the barrier command buffer */
            begin(c->w[0], 0);
            if (variant)
               vkCmdFillBuffer(c->w[0], cs.x.b, 0, VK_WHOLE_SIZE, fill);
            else
               cmd_dispatch(c->w[0], false, (uint32_t)r, 0);
            CHECK_VK(vkEndCommandBuffer(c->w[0]));
            const VkCommandBuffer s1[2] = { c->w[0], c->bar };
            unsigned dropped = submit_wait(c, 2, s1);
            /* the host reads what was written */
            for (uint32_t i = 0; i < XWORDS && ok && !record_only; i++)
               if (cs.x.map[i] != (variant ? fill : XF(r, i))) {
                  snprintf(why, sizeof(why), "round %d: the host reads 0x%x in word %u after the write", r,
                           cs.x.map[i], i);
                  ok = false;
               }
            /* submission 2: the reads, then the barrier command buffer */
            begin(c->w[1], 0);
            cmd_dispatch(c->w[1], true, (uint32_t)r, fill);
            CHECK_VK(vkEndCommandBuffer(c->w[1]));
            const VkCommandBuffer s2[2] = { c->w[1], c->bar };
            dropped += submit_wait(c, 2, s2);
            if (ok && dropped != 2 * one) {
               snprintf(why, sizeof(why), "the test's rules leave %u command buffers out", dropped);
               ok = false;
            }
            for (uint32_t i = 0; i < XWORDS && ok && !record_only; i++)
               if (cs.res.map[i] != (0xc0de0000u | ((uint32_t)r & 0xff) << 8)) {
                  snprintf(why, sizeof(why), "round %d: verdict 0x%x for word %u (1 storage, 2 uniform, 4 texel)", r,
                           cs.res.map[i], i);
                  ok = false;
               }
         }
         result(full, ok, "%s", ok ? "" : why);
      }
   } else {
      result("cross: compute", -1, "no compute on this queue family");
   }
   if (gr.ok && (c->f->flags & VK_QUEUE_GRAPHICS_BIT)) {
      snprintf(full, sizeof(full), "fam%u cross: a copy into the vertex buffer, the next submission draws with it",
               c->f->index);
      mark_case(full, "begin");
      bool ok = true;
      for (int r = 1; r <= rounds && ok; r++) {
         const uint32_t colour = 0xff000000u | (0x00123456u + 0x010203u * (uint32_t)r);
         for (int v = 0; v < 3; v++)
            gr.stage.map[v] = colour;
         memset(gr.back.map, 0, 4 * TW * TW);
         begin(c->w[0], 0);
         const VkBufferCopy rg = { 0, 0, 12 };
         vkCmdCopyBuffer(c->w[0], gr.stage.b, gr.vb.b, 1, &rg);
         CHECK_VK(vkEndCommandBuffer(c->w[0]));
         const VkCommandBuffer s1[2] = { c->w[0], c->bar };
         unsigned dropped = submit_wait(c, 2, s1);
         begin(c->w[1], 0);
         cmd_draw(c->w[1]);
         cmd_readback(c->w[1]);
         CHECK_VK(vkEndCommandBuffer(c->w[1]));
         const VkCommandBuffer s2[2] = { c->w[1], c->bar };
         dropped += submit_wait(c, 2, s2);
         if (dropped != 2 * one) {
            snprintf(why, sizeof(why), "the test's rules leave %u command buffers out", dropped);
            ok = false;
         } else if (!record_only) {
            ok = pixels_are(colour, why, sizeof(why));
         }
      }
      result(full, ok, "%s", ok ? "" : why);
   } else {
      result("cross: draw", -1, "no graphics on this queue family");
   }
   /* the chain's command buffers were recorded over: as they were */
   record_copy(c->w[0], 0, false, c->src.b, 0, c->buf.b, 0);
   record_copy(c->w[1], 0, true, c->buf.b, 0, c->buf.b, 4);
}

/* ---- threads ---- */
struct targ {
   struct ctx c;
   int id;
   bool rerecord;   /* records its barrier command buffer again before every other submission */
   bool ok;
   char why[200];
};

static void *
thread_main(void *arg)
{
   struct targ *t = arg;
   struct ctx *c = &t->c;
   const unsigned one = c->f->eligible ? 1 : 0;
   t->ok = true;
   for (int r = 0; r < rounds * 10 && t->ok; r++) {
      if (t->rerecord && (r & 1))
         record_barrier(c->f, c->bar);
      const struct shape s = { .ncb = 1 + (uint32_t)((r + t->id) % 6), .tail = { c->bar }, .ntail = 1,
                               .flags = (r % 3 == 0 ? SH_FENCE : SH_TIMELINE) | (r % 5 == 0 ? SH_TAIL : 0) |
                                        (r % 7 == 0 ? SH_LEGACY : 0) };
      unsigned dropped = 0;
      t->ok = chain_submit(c, &s, &dropped, t->why, sizeof(t->why));
      if (t->ok && dropped != one) {
         snprintf(t->why, sizeof(t->why), "the test's rules leave %u command buffers out", dropped);
         t->ok = false;
      }
   }
   return NULL;
}

static void
group_threads(void)
{
   enum { NT = 4 };
   static struct targ t[NT];
   pthread_t th[NT];
   mark_case("threads: 4 threads submit, one records its barrier again", "begin");
   for (int i = 0; i < NT; i++) {
      /* the families in turn: threads on one family share its queue, the others submit to queues of their own */
      t[i].id = i;
      t[i].rerecord = i == 1;
      ctx_init(&t[i].c, &fams[(uint32_t)i % nfam], t[i].rerecord ? VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT : 0);
   }
   for (int i = 0; i < NT; i++)
      pthread_create(&th[i], NULL, thread_main, &t[i]);
   bool ok = true;
   const char *why = "";
   for (int i = 0; i < NT; i++) {
      pthread_join(th[i], NULL);
      if (!t[i].ok) {
         ok = false;
         why = t[i].why;
      }
   }
   result("threads: 4 threads submit, one records its barrier again", ok, "%s", why);
}

/* ---- the device ---- */
/* the end of a run: the pipelines first (a debug build of Mesa asserts that none is left in its cache); the pools,
 * buffers and semaphores are left to the device, as the layer's other tests leave theirs */
static void
fini(void)
{
   CHECK_VK(vkDeviceWaitIdle(dev));
   if (cs.ok) {
      vkDestroyPipeline(dev, cs.write, NULL);
      vkDestroyPipeline(dev, cs.check, NULL);
   }
   if (gr.ok)
      vkDestroyPipeline(dev, gr.pipe, NULL);
   vkDestroyDevice(dev, NULL);
}

static bool
only(const char *group)
{
   const char *e = getenv("SUBMITTEST_ONLY");
   if (!e || !*e)
      return true;
   const size_t n = strlen(group);
   for (const char *p = e; *p;) {
      const char *q = strchr(p, ',');
      const size_t len = q ? (size_t)(q - p) : strlen(p);
      if (len == n && !strncmp(p, group, n))
         return true;
      p += len + (q ? 1 : 0);
   }
   return false;
}

static void
init(void)
{
   void *lib = dlopen("libvulkan.so.1", RTLD_NOW);
   if (!lib) {
      printf("FAIL no libvulkan.so.1\n");
      exit(2);
   }
   PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
   vkCreateInstance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
   const char *engine = getenv("SUBMITTEST_ENGINE");
   const VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "submittest",
                                   .pEngineName = engine && *engine ? engine : "vkd3d",
                                   .apiVersion = VK_API_VERSION_1_3 };
   const char *sc = getenv("SUBMITTEST_SWAPCHAIN");
   const bool swapchain = sc && !strcmp(sc, "1");
   static const char *const surface = "VK_KHR_surface";
   const VkInstanceCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
                                      .enabledExtensionCount = swapchain ? 1 : 0, .ppEnabledExtensionNames = &surface };
   CHECK_VK(vkCreateInstance(&ici, NULL, &inst));
#define X(n) vk##n = (PFN_vk##n)gipa(inst, "vk" #n);
   INST_FNS(X)
#undef X
   VkPhysicalDevice pds[8];
   uint32_t n = 8;
   vkEnumeratePhysicalDevices(inst, &n, pds);
   const char *e = getenv("SUBMITTEST_DEVICE");
   const uint32_t idx = e ? (uint32_t)atoi(e) : 0;
   if (idx >= n) {
      printf("FAIL no Vulkan device %u\n", idx);
      exit(2);
   }
   pd = pds[idx];
   props.pNext = &drv;
   vkGetPhysicalDeviceProperties2(pd, &props);
   vkGetPhysicalDeviceMemoryProperties(pd, &mp);
   if (props.properties.apiVersion < VK_API_VERSION_1_3) {
      printf("FAIL %s is not a Vulkan 1.3 device\n", props.properties.deviceName);
      exit(2);
   }
   VkPhysicalDeviceVulkan13Features f13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
   VkPhysicalDeviceVulkan12Features f12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13 };
   VkPhysicalDeviceFeatures2 f2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12 };
   vkGetPhysicalDeviceFeatures2(pd, &f2);
   if (!f12.timelineSemaphore || !f13.synchronization2) {
      printf("FAIL no timeline semaphores or no synchronization2\n");
      exit(2);
   }
   const bool rendering = f13.dynamicRendering;
   /* extensions: the KHR names of vkQueueSubmit2 and vkCmdPipelineBarrier2, and a structure for a submit info's chain */
   uint32_t ne = 0;
   vkEnumerateDeviceExtensionProperties(pd, NULL, &ne, NULL);
   VkExtensionProperties *ep = calloc(ne ? ne : 1, sizeof(*ep));
   vkEnumerateDeviceExtensionProperties(pd, NULL, &ne, ep);
   bool has_sync2 = false;
   for (uint32_t i = 0; i < ne; i++) {
      has_sync2 |= !strcmp(ep[i].extensionName, "VK_KHR_synchronization2");
      has_frame_boundary |= !strcmp(ep[i].extensionName, "VK_EXT_frame_boundary");
   }
   free(ep);
   const char *exts[3];
   uint32_t nx = 0;
   if (swapchain)
      exts[nx++] = "VK_KHR_swapchain";
   if (has_sync2)
      exts[nx++] = "VK_KHR_synchronization2";
   if (has_frame_boundary)
      exts[nx++] = "VK_EXT_frame_boundary";
   VkPhysicalDeviceFrameBoundaryFeaturesEXT fbf = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAME_BOUNDARY_FEATURES_EXT, NULL,
                                                    VK_TRUE };
   VkPhysicalDeviceVulkan13Features e13 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                            .pNext = has_frame_boundary ? &fbf : NULL, .synchronization2 = VK_TRUE,
                                            .dynamicRendering = rendering };
   VkPhysicalDeviceVulkan12Features e12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                                            .pNext = &e13, .timelineSemaphore = VK_TRUE };
   /* every queue family, one queue each */
   VkQueueFamilyProperties qf[8];
   nfam = 8;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &nfam, qf);
   static const float prio = 1;
   VkDeviceQueueCreateInfo qci[8];
   memset(qci, 0, sizeof(qci));
   uint32_t k = 0;
   const char *fm = getenv("SUBMITTEST_FAMILIES");
   const unsigned long fmask = fm && *fm ? strtoul(fm, NULL, 0) : ~0ul;
   for (uint32_t i = 0; i < nfam; i++) {
      /* (video queues take no copies) */
      if (!(qf[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT)) ||
          !(fmask >> i & 1))
         continue;
      fams[k].index = i;
      fams[k].flags = qf[i].queueFlags;
      fams[k].eligible = qf[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT);
      pthread_mutex_init(&fams[k].lock, NULL);
      qci[k].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
      qci[k].queueFamilyIndex = i;
      qci[k].queueCount = 1;
      qci[k].pQueuePriorities = &prio;
      if (!gfx && (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && (qf[i].queueFlags & VK_QUEUE_COMPUTE_BIT))
         gfx = &fams[k];
      k++;
   }
   nfam = k;
   if (!gfx) {
      printf("FAIL no queue family with graphics and compute\n");
      exit(2);
   }
   const VkDeviceCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &e12,
                                    .queueCreateInfoCount = nfam, .pQueueCreateInfos = qci,
                                    .enabledExtensionCount = nx, .ppEnabledExtensionNames = exts };
   CHECK_VK(vkCreateDevice(pd, &dci, NULL, &dev));
#define X(n) vk##n = (PFN_vk##n)vkGetDeviceProcAddr(dev, "vk" #n);
   DEV_FNS(X)
#undef X
   if (swapchain)
      vkQueuePresentKHR = (PFN_vkQueuePresentKHR)vkGetDeviceProcAddr(dev, "vkQueuePresentKHR");
   if (has_sync2) {
      vkQueueSubmit2KHR = (PFN_vkQueueSubmit2KHR)vkGetDeviceProcAddr(dev, "vkQueueSubmit2KHR");
      vkCmdPipelineBarrier2KHR = (PFN_vkCmdPipelineBarrier2KHR)vkGetDeviceProcAddr(dev, "vkCmdPipelineBarrier2KHR");
   }
   for (uint32_t i = 0; i < nfam; i++)
      vkGetDeviceQueue(dev, fams[i].index, 0, &fams[i].queue);
   init_compute();
   if (rendering)
      init_graphics();
   const char *sw = getenv("XMX_LAYER_SUBMIT_BARRIER");
   printf("submittest: %s, driver %s %s, engine %s, XMX_LAYER_SUBMIT_BARRIER=%s, %d rounds, queue families:",
          props.properties.deviceName, drv.driverName, drv.driverInfo, app.pEngineName, sw ? sw : "(unset)", rounds);
   for (uint32_t i = 0; i < nfam; i++)
      printf(" %u (0x%x%s)", fams[i].index, (unsigned)fams[i].flags, fams[i].eligible ? "" : ", the barrier stays");
   printf("\n");
   fflush(stdout);
}

/* SUBMITTEST_CTL and SUBMITTEST_PRESENT: the layer's command profile starts to record at a present */
static void
profile_present(bool on)
{
   const char *ctl = getenv("SUBMITTEST_CTL");
   if (!ctl || !vkQueuePresentKHR)
      return;
   const VkPresentInfoKHR pi = { .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
   const struct timespec wait = { 0, 300000000 }, dump = { 2, 300000000 };
   nanosleep(&wait, NULL);   /* (the layer looks at the file at most every 0.25 s) */
   if (on) {
      FILE *f = fopen(ctl, "w");
      if (f)
         fclose(f);
      vkQueuePresentKHR(gfx->queue, &pi);
   } else {
      remove(ctl);
      vkQueuePresentKHR(gfx->queue, &pi);
      nanosleep(&dump, NULL);
      vkQueuePresentKHR(gfx->queue, &pi);
   }
}

static int
run_cases(void)
{
   static struct ctx c[8];
   const char *when = getenv("SUBMITTEST_PRESENT");
   if (when && !strcmp(when, "early"))
      profile_present(true);
   for (uint32_t i = 0; i < nfam; i++)
      ctx_init(&c[i], &fams[i], 0);
   if (when && !strcmp(when, "late"))
      profile_present(true);
   for (uint32_t i = 0; i < nfam; i++) {
      if (only("shape"))
         group_shape(&c[i]);
      if (only("place"))
         group_place(&c[i]);
      if (only("look"))
         group_look(&c[i]);
      if (only("life"))
         group_life(&c[i]);
      if (only("cross"))
         group_cross(&c[i]);
   }
   if (only("threads"))
      group_threads();
   CHECK_VK(vkDeviceWaitIdle(dev));
   if (when)
      profile_present(false);
   /* What the layer's last line of counters has to say. The device's destruction writes it, after the layer has
    * forgotten every command buffer that is still there (the test leaves its pools to the device, as the other
    * tests of the layer do). */
   model.forgotten += model.n;
   model.n = 0;
   printf("EXPECT calls=%llu infos=%llu dropped=%llu kept=%llu taken=%llu forgotten=%llu not=", model.calls,
          model.infos, model.dropped, model.kept, model.marked, model.forgotten);
   for (int j = 0; j < J_N; j++)
      printf("%s%llu", j ? "," : "", model.rejected[j]);
   printf("\n");
   fflush(stdout);
   fini();
   return nfailed ? 1 : 0;
}

/* ---- the benchmark ---- */
static double
now_us(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (double)ts.tv_sec * 1e6 + (double)ts.tv_nsec / 1e3;
}

static int
cmp_double(const void *a, const void *b)
{
   const double x = *(const double *)a, y = *(const double *)b;
   return x < y ? -1 : x > y;
}

static int
run_bench(void)
{
   static struct ctx c;
   ctx_init(&c, gfx, 0);
   enum { RUNS = 41, N = 64 };
   double t[RUNS];
   /* (a) one submission of a command buffer and the barrier command buffer, waited for */
   const VkCommandBuffer one[2] = { c.w[0], c.bar };
   for (int r = 0; r < 200; r++)
      submit_wait(&c, 2, one);
   for (int r = 0; r < RUNS; r++) {
      const double t0 = now_us();
      for (int k = 0; k < N; k++)
         submit_wait(&c, 2, one);
      t[r] = (now_us() - t0) / N;
   }
   qsort(t, RUNS, sizeof(t[0]), cmp_double);
   printf("BENCH serial_us %.3f\n", t[RUNS / 2]);
   /* (b) 64 such submissions, then one wait: what a submission adds to a queue that is busy */
   VkCommandBufferSubmitInfo cbi[2] = { { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = c.w[1] },
                                        { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = c.bar } };
   /* (a command buffer that may be pending more than once: recorded for simultaneous use, with a copy in it) */
   record_copy(c.w[1], SIM, false, c.src.b, 0, c.buf.b, 4);
   const VkSubmitInfo2 si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 2,
                              .pCommandBufferInfos = cbi };
   for (int r = 0; r < RUNS; r++) {
      const double t0 = now_us();
      for (int k = 0; k < N; k++)
         CHECK_VK(vkQueueSubmit2(c.f->queue, 1, &si, k + 1 == N ? c.fence : VK_NULL_HANDLE));
      wait_fence(c.fence);
      t[r] = (now_us() - t0) / N;
   }
   qsort(t, RUNS, sizeof(t[0]), cmp_double);
   printf("BENCH burst_us %.3f\n", t[RUNS / 2]);
   /* (c) what a recorded command costs the application: a state command, 20000 to a command buffer */
   static const float bc[4] = { 0, 0, 0, 0 };
   for (int r = 0; r < RUNS; r++) {
      begin(c.w[2], 0);
      const double t0 = now_us();
      for (int k = 0; k < 20000; k++)
         vkCmdSetBlendConstants(c.w[2], bc);
      t[r] = (now_us() - t0) * 1000.0 / 20000.0;
      CHECK_VK(vkEndCommandBuffer(c.w[2]));
   }
   qsort(t, RUNS, sizeof(t[0]), cmp_double);
   printf("BENCH command_ns %.2f\n", t[RUNS / 2]);
   fflush(stdout);
   fini();
   return 0;
}

/* ---- the runs ---- */
/* runs "submittest <sub>" with XMX_LAYER_SUBMIT_BARRIER=<sw>, the layer's log into `log`, with the engine name
 * `engine` (NULL: as it is) and the groups `groups` (NULL: as they are); its output, each line printed with the
 * prefix; returns the exit code (-1: not run) */
static int
child(const char *sub, const char *sw, const char *log, const char *engine, const char *groups, const char *prefix,
      char **text)
{
   int fd[2];
   if (pipe(fd))
      return -1;
   fflush(stdout);
   const pid_t pid = fork();
   if (pid < 0)
      return -1;
   if (pid == 0) {
      setenv("XMX_LAYER_SUBMIT_BARRIER", sw, 1);
      setenv("XMX_LAYER_LOG", log, 1);
      if (engine)
         setenv("SUBMITTEST_ENGINE", engine, 1);
      if (groups)
         setenv("SUBMITTEST_ONLY", groups, 1);
      dup2(fd[1], 1);
      close(fd[0]);
      close(fd[1]);
      execl("/proc/self/exe", "submittest", sub, (char *)NULL);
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

/* the layer's log of a run: 0 no layer (no log), 1 the switch says keep, 2 the layer says it does nothing on this
 * device (why), 3 it leaves barrier command buffers out (the last line of counters, from its "submit: " on) */
static int
layer_state(const char *log, char *counters, size_t clen, char *why, size_t whylen)
{
   FILE *f = fopen(log, "r");
   if (!f)
      return 0;
   char line[2048];
   int st = 1;
   counters[0] = why[0] = 0;
   while (fgets(line, sizeof(line), f)) {
      const char *p;
      if ((p = strstr(line, " does nothing on this device: "))) {
         if (strstr(line, "submit: XMX_LAYER_SUBMIT_BARRIER=drop")) {
            snprintf(why, whylen, "%s", p + strlen(" does nothing on this device: "));
            why[strcspn(why, "\n")] = 0;
            st = 2;
         }
      } else if (strstr(line, "submit: XMX_LAYER_SUBMIT_BARRIER=drop") && strstr(line, "is left out of a queue")) {
         st = 3;
      } else if ((p = strstr(line, "submit: ")) && strstr(p, " queue submissions (")) {
         snprintf(counters, clen, "%s", p);
         counters[strcspn(counters, "\n")] = 0;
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
log_path(char *out, size_t n, const char *name)
{
   const char *o = getenv("SUBMITTEST_OUT");
   snprintf(out, n, "%s/submittest_layer_%s.log", o && *o ? o : ".", name);
   remove(out);
}

/* the layer's line of counters as the test's EXPECT line has them */
static bool
parse_counters(const char *line, unsigned long long v[6 + J_N])
{
   unsigned long long not = 0;
   if (sscanf(line,
              "submit: %llu queue submissions (%llu submit infos): %llu barrier command buffers left out, %llu kept; "
              "command buffers begun as the barrier's: %llu taken for it (%llu recorded again or freed since), %llu "
              "not (",
              &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &not) != 7)
      return false;
   const char *p = strstr(line, " not (");
   for (int j = 0; j < J_N; j++) {
      const char *q = p ? strstr(p, j_names[j]) : NULL;
      if (!q || sscanf(q + strlen(j_names[j]), " %llu", &v[6 + j]) != 1)
         return false;
   }
   return true;
}

static int
run_all(void)
{
   char log_keep[600], log_drop[600], log_other[600], *t_keep = NULL, *t_drop = NULL, *t_other = NULL;
   char why[300] = "", cnt[1000] = "", dummy[1000], dummy2[300];
   log_path(log_keep, sizeof(log_keep), "keep");
   log_path(log_drop, sizeof(log_drop), "drop");
   log_path(log_other, sizeof(log_other), "other");
   const int e_keep = child("cases", "keep", log_keep, NULL, NULL, "[keep]  ", &t_keep);
   const int e_drop = child("cases", "drop", log_drop, NULL, NULL, "[drop]  ", &t_drop);
   /* an application that is not vkd3d-proton: the layer has to stay out of it */
   const int e_other = child("cases", "drop", log_other, "submittest", "shape,place", "[other] ", &t_other);
   bool ok = e_keep == 0 && e_drop == 0 && e_other == 0;
   if (!ok)
      printf("submittest: a run failed (exit codes %d, %d and %d)\n", e_keep, e_drop, e_other);
   /* the two tables: the same cases with the same verdicts and details */
   char a[500], b[500];
   const char *pa = t_keep, *pb = t_drop;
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
      if (strcmp(a, b) && !diff++)
         printf("submittest: the two runs differ:\n   keep: %s\n   drop: %s\n", a, b);
   }
   if (pa || pb || !n) {
      printf("submittest: the two runs do not have the same cases\n");
      ok = false;
   }
   if (diff)
      ok = false;
   /* what the layer did */
   const int s_keep = layer_state(log_keep, dummy, sizeof(dummy), dummy2, sizeof(dummy2));
   const int s_drop = layer_state(log_drop, cnt, sizeof(cnt), why, sizeof(why));
   const int s_other = layer_state(log_other, dummy, sizeof(dummy), dummy2, sizeof(dummy2));
   const char *layer = s_drop == 0 ? "absent" : s_drop == 1 ? "keep" : s_drop == 2 ? "refused" : "drop";
   unsigned long long got[6 + J_N] = { 0 }, want[6 + J_N] = { 0 };
   if (next_line(t_drop, "EXPECT ", a, sizeof(a)))
      sscanf(a, "EXPECT calls=%llu infos=%llu dropped=%llu kept=%llu taken=%llu forgotten=%llu "
                "not=%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu",
             &want[0], &want[1], &want[2], &want[3], &want[4], &want[5], &want[6], &want[7], &want[8], &want[9],
             &want[10], &want[11], &want[12], &want[13]);
   if (s_drop == 0) {
      printf("submittest: no layer log: VK_LAYER_XESS_xmx is not loaded, every run tested the driver alone\n");
   } else if (s_drop != 3) {
      printf("submittest: the layer left nothing out%s%s\n", why[0] ? ": " : "", why);
      ok = false;
   } else if (!parse_counters(cnt, got)) {
      printf("submittest: no line of counters in the layer's log of the drop run\n");
      ok = false;
   } else {
      static const char *const names[6] = { "queue submissions", "submit infos", "left out", "kept", "taken",
                                            "recorded again or freed" };
      for (int i = 0; i < 6 + J_N; i++)
         if (got[i] != want[i]) {
            printf("submittest: the layer counts %llu %s, the rules allow %llu\n", got[i],
                   i < 6 ? names[i] : j_names[i - 6], want[i]);
            ok = false;
         }
   }
   if (s_keep == 3 || s_keep == 2) {
      printf("submittest: the layer did not keep to XMX_LAYER_SUBMIT_BARRIER=keep\n");
      ok = false;
   }
   if (s_drop != 0 && s_other != 2) {
      printf("submittest: under another engine name the layer did not say that it does nothing (state %d)\n", s_other);
      ok = false;
   }
   printf("RESULT submittest %s cases=%d differences=%d layer=%s submissions=%llu left_out=%llu allowed=%llu "
          "taken=%llu allowed=%llu\n",
          ok ? "PASS" : "FAIL", n, diff, layer, got[0], got[2], want[2], got[4], want[4]);
   free(t_keep);
   free(t_drop);
   free(t_other);
   return ok ? 0 : 1;
}

static int
bench_all(void)
{
   char log_keep[600], log_drop[600], *t[2] = { NULL, NULL }, why[300] = "", cnt[1000] = "";
   log_path(log_keep, sizeof(log_keep), "bench_keep");
   log_path(log_drop, sizeof(log_drop), "bench_drop");
   const int e_keep = child("benchrun", "keep", log_keep, NULL, NULL, "[keep]  ", &t[0]);
   const int e_drop = child("benchrun", "drop", log_drop, NULL, NULL, "[drop]  ", &t[1]);
   const int s_drop = layer_state(log_drop, cnt, sizeof(cnt), why, sizeof(why));
   char a[300], b[300];
   const char *pa = t[0], *pb = t[1];
   while ((pa = next_line(pa, "BENCH ", a, sizeof(a))) && (pb = next_line(pb, "BENCH ", b, sizeof(b)))) {
      char na[64], nb[64];
      double va = 0, vb = 0;
      if (sscanf(a, "BENCH %63s %lf", na, &va) != 2 || sscanf(b, "BENCH %63s %lf", nb, &vb) != 2 || strcmp(na, nb))
         continue;
      printf("RESULT submitbench %s keep=%.3f drop=%.3f saved=%.3f\n", na, va, vb, va - vb);
   }
   const bool ok = e_keep == 0 && e_drop == 0;
   printf("RESULT submitbench %s layer=%s%s%s\n", ok ? "DONE" : "FAIL",
          s_drop == 0 ? "absent" : s_drop == 1 ? "keep" : s_drop == 2 ? "refused" : "drop", why[0] ? " why=" : "", why);
   if (cnt[0])
      printf("   %s\n", cnt);
   free(t[0]);
   free(t[1]);
   return ok ? 0 : 1;
}

int
main(int argc, char **argv)
{
   const char *mode = argc > 1 ? argv[1] : "all";
   const char *e;
   record_only = (e = getenv("SUBMITTEST_RECORD_ONLY")) && !strcmp(e, "1");
   mark = (e = getenv("SUBMITTEST_MARK")) && !strcmp(e, "1");
   if ((e = getenv("SUBMITTEST_ROUNDS")) && atoi(e) > 0)
      rounds = atoi(e);
   if (record_only)
      wait_ns = 2000000;
   if (!strcmp(mode, "all"))
      return run_all();
   if (!strcmp(mode, "bench"))
      return bench_all();
   if (!strcmp(mode, "cases") || !strcmp(mode, "benchrun")) {
      init();
      return !strcmp(mode, "cases") ? run_cases() : run_bench();
   }
   printf("usage: submittest [cases | bench | benchrun]\n");
   return 2;
}
