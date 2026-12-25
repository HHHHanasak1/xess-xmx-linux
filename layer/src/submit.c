/* submit.c - see submit.h: the parts of XMX_LAYER_SUBMIT_BARRIER that need no driver. */
#define _GNU_SOURCE
#include "submit.h"

#include "engine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>
#include <unistd.h>

/* ---- XMX_LAYER_SUBMIT_BARRIER, XMX_LAYER_SUBMIT_BARRIER_ANY_DRIVER ---- */
static once_flag env_once = ONCE_FLAG_INIT;
static enum xsub_mode env_mode = XSUB_DEFAULT;
static bool env_unset = true, env_any;
static const char *env_bad;

static void
env_init(void)
{
   const char *e = getenv("XMX_LAYER_SUBMIT_BARRIER");
   if (e && *e) {
      env_unset = false;
      if (!strcmp(e, "drop")) {
         env_mode = XSUB_DROP;
      } else {
         /* a value that is not understood must not leave anything out */
         env_mode = XSUB_KEEP;
         if (strcmp(e, "keep"))
            env_bad = e;
      }
   }
   e = getenv("XMX_LAYER_SUBMIT_BARRIER_ANY_DRIVER");
   env_any = e && !strcmp(e, "1");
}

enum xsub_mode
xsub_mode(void)
{
   call_once(&env_once, env_init);
   return env_mode;
}

bool
xsub_env_unset(void)
{
   call_once(&env_once, env_init);
   return env_unset;
}

const char *
xsub_env_bad(void)
{
   call_once(&env_once, env_init);
   return env_bad;
}

bool
xsub_any_driver(void)
{
   call_once(&env_once, env_init);
   return env_any;
}

/* ---- where the mode applies ----
 * Mesa: what was read is how a call becomes kernel batches - one vk_queue_submit per submit info, merged only inside
 * one call (vk_common_QueueSubmit2, vk_queue_submits_merge, src/vulkan/runtime/vk_queue.c), one execution per chain
 * of command buffers, a chain ended at a command buffer in simultaneous use (anv_queue_submit_cmd_buffers_locked,
 * anv_batch_chain.c; xe_queue_exec_locked, xe/anv_batch_chain.c) - and what the barrier becomes
 * (anv_pipe_flush_bits_for_access_flags, anv_pipe_invalidate_bits_for_access_flags, genX_cmd_buffer.c). Read in
 * 26.3.1 and in main at 3c83f865bfe; 26.3.0 and 26.3.2 differ from 26.3.1 in none of it. 26.3.3 expands the access
 * flags of a barrier by its stages first (vk_expand_src_access_flags2, vk_expand_dst_access_flags2), which adds nothing
 * but a command streamer stall to this one (the kernel's, below, has it). A release is named by its number: the
 * package's own builds of a release tarball carry a git hash of their own. A development version changes from day to
 * day and is taken only at the commit that was read. To add a version: read those functions in it. */
static const struct {
   const char *text;
   bool exact;   /* the whole driverInfo string; else that text, then the end or a blank */
} mesa_known[] = {
   { "Mesa 26.3.0", false },
   { "Mesa 26.3.1", false },
   { "Mesa 26.3.2", false },
   { "Mesa 26.3.3", false },
   { "Mesa 27.0.0-devel (git-3c83f865bf)", true },
};

bool
xsub_mesa_known(const char *driver_info)
{
   if (!driver_info)
      return false;
   for (size_t i = 0; i < sizeof(mesa_known) / sizeof(mesa_known[0]); i++) {
      const size_t n = strlen(mesa_known[i].text);
      if (strncmp(driver_info, mesa_known[i].text, n))
         continue;
      if (driver_info[n] == 0 || (!mesa_known[i].exact && driver_info[n] == ' '))
         return true;
   }
   return false;
}

/* The kernel: what was read is that every batch of a render or compute engine ends with a PIPE_CONTROL that flushes
 * the render target, depth and data caches, the HDC pipeline and, on Xe2 and later, the untyped data port, with a
 * command streamer stall, in front of the write of the sequence number, and begins with one that invalidates the
 * state, constant, vertex, texture and instruction caches (drivers/gpu/drm/xe/xe_ring_ops.c,
 * __emit_job_gen12_render_compute, emit_render_cache_flush, emit_pipe_invalidate). Read in v7.3 and v7.3.5. The
 * untyped data port flush came with 7.3 (7.2 and older flush the HDC pipeline only), so older kernels are not taken.
 * To add a version: read those three functions in it. */
static const struct {
   unsigned major, minor;
} kernel_known[] = {
   { 7, 3 },
};

bool
xsub_kernel_known(const char *release)
{
   unsigned major = 0, minor = 0;
   if (!release || sscanf(release, "%u.%u", &major, &minor) != 2)
      return false;
   for (size_t i = 0; i < sizeof(kernel_known) / sizeof(kernel_known[0]); i++)
      if (kernel_known[i].major == major && kernel_known[i].minor == minor)
         return true;
   return false;
}

void
xsub_kernel_driver(const char *sysfs, uint32_t major, uint32_t minor, char *out, size_t n)
{
   char path[300], link[600];
   if (!n)
      return;
   out[0] = 0;
   snprintf(path, sizeof(path), "%s/dev/char/%u:%u/device/driver", sysfs && *sysfs ? sysfs : "/sys", major, minor);
   const ssize_t k = readlink(path, link, sizeof(link) - 1);
   if (k <= 0)
      return;
   link[k] = 0;
   const char *base = strrchr(link, '/');
   snprintf(out, n, "%s", base ? base + 1 : link);
}

const char *
xsub_refusal(const struct xsub_where *w, bool any_driver)
{
   /* The application. The rule holds for any application (submit.h), but only vkd3d-proton is known to record such
    * a command buffer, and with the mode on every command buffer command of the application goes through the layer:
    * other applications are left exactly as they are. */
   if (!xmx_engine_is_vkd3d(w->engine))
      return "the application's Vulkan engine is not vkd3d";
   if (!any_driver) {
      if (!w->anv)
         return "not Mesa's Intel driver";
      if (!xsub_mesa_known(w->driver_info))
         return "a Mesa version whose submission path was not read for this";
      if (!w->xe2_xe3)
         return "not an Xe2 or Xe3 GPU";
      if (!w->kernel_driver || !*w->kernel_driver)
         return "the kernel driver of the device could not be read";
      if (strcmp(w->kernel_driver, "xe"))
         return "not the xe kernel driver";
      if (!xsub_kernel_known(w->kernel_release))
         return "a kernel version whose xe driver was not read for this";
   }
   if (!w->families)
      return "no queue family with graphics or compute";
   return NULL;
}

/* ---- the barrier ---- */
bool
xsub_full_barrier2(const VkDependencyInfo *di)
{
   if (!di || di->pNext || di->dependencyFlags || di->memoryBarrierCount != 1 || di->bufferMemoryBarrierCount ||
       di->imageMemoryBarrierCount || !di->pMemoryBarriers)
      return false;
   const VkMemoryBarrier2 *m = di->pMemoryBarriers;
   return m->sType == VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 && !m->pNext &&
          m->srcStageMask == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT && m->srcAccessMask == VK_ACCESS_2_MEMORY_WRITE_BIT &&
          m->dstStageMask == (VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT) &&
          m->dstAccessMask == (VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_HOST_READ_BIT);
}

/* Mesa turns vkCmdPipelineBarrier into the same vkCmdPipelineBarrier2 (vk_common_CmdPipelineBarrier,
 * src/vulkan/runtime/vk_synchronization.c): the two stage masks become those of each memory barrier. */
bool
xsub_full_barrier(VkPipelineStageFlags src, VkPipelineStageFlags dst, VkDependencyFlags flags, uint32_t nm,
                  const VkMemoryBarrier *m, uint32_t nb, uint32_t ni)
{
   return !flags && nm == 1 && !nb && !ni && m && m->sType == VK_STRUCTURE_TYPE_MEMORY_BARRIER && !m->pNext &&
          src == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT &&
          dst == (VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT) &&
          m->srcAccessMask == VK_ACCESS_MEMORY_WRITE_BIT &&
          m->dstAccessMask == (VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_HOST_READ_BIT);
}

/* ---- a call ---- */
uint32_t
xsub_trim2(uint32_t n, const VkSubmitInfo2 *si, VkSubmitInfo2 *out, xsub_marked_fn marked, void *user, uint32_t *kept)
{
   uint32_t count[XSUB_MAX_INFOS], first = n, dropped = 0;
   if (n > XSUB_MAX_INFOS) {
      /* more submit infos than the copy has room for: nothing is left out */
      for (uint32_t i = n; i-- > 0;) {
         const uint32_t m = si[i].commandBufferInfoCount;
         if (m) {
            *kept += marked(user, si[i].pCommandBufferInfos[m - 1].commandBuffer);
            break;
         }
      }
      return 0;
   }
   for (uint32_t i = n; i-- > 0;) {
      const uint32_t m = si[i].commandBufferInfoCount;
      uint32_t k = m;
      bool stop = false;
      while (k > 0 && marked(user, si[i].pCommandBufferInfos[k - 1].commandBuffer)) {
         if ((si[i].flags & VK_SUBMIT_PROTECTED_BIT) || si[i].pNext || si[i].pCommandBufferInfos[k - 1].pNext) {
            (*kept)++;
            stop = true;
            break;
         }
         k--;
      }
      count[i] = k;
      if (k < m) {
         first = i;
         dropped += m - k;
      }
      if (stop || k > 0)
         break;   /* a command buffer stays in this submit info: the run ends here */
   }
   if (!dropped)
      return 0;
   memcpy(out, si, n * sizeof(*out));
   for (uint32_t i = first; i < n; i++)
      out[i].commandBufferInfoCount = count[i];
   return dropped;
}

/* VkTimelineSemaphoreSubmitInfo is the one structure a vkQueueSubmit of vkd3d-proton's kind chains, and it names
 * semaphore values only. VkDeviceGroupSubmitInfo, for one, has an entry per command buffer. */
static bool
chain_known(const void *next)
{
   for (const VkBaseInStructure *s = next; s; s = s->pNext)
      if (s->sType != VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO)
         return false;
   return true;
}

uint32_t
xsub_trim(uint32_t n, const VkSubmitInfo *si, VkSubmitInfo *out, xsub_marked_fn marked, void *user, uint32_t *kept)
{
   uint32_t count[XSUB_MAX_INFOS], first = n, dropped = 0;
   if (n > XSUB_MAX_INFOS) {
      for (uint32_t i = n; i-- > 0;) {
         const uint32_t m = si[i].commandBufferCount;
         if (m) {
            *kept += marked(user, si[i].pCommandBuffers[m - 1]);
            break;
         }
      }
      return 0;
   }
   for (uint32_t i = n; i-- > 0;) {
      const uint32_t m = si[i].commandBufferCount;
      uint32_t k = m;
      bool stop = false;
      while (k > 0 && marked(user, si[i].pCommandBuffers[k - 1])) {
         if (!chain_known(si[i].pNext)) {
            (*kept)++;
            stop = true;
            break;
         }
         k--;
      }
      count[i] = k;
      if (k < m) {
         first = i;
         dropped += m - k;
      }
      if (stop || k > 0)
         break;
   }
   if (!dropped)
      return 0;
   memcpy(out, si, n * sizeof(*out));
   for (uint32_t i = first; i < n; i++)
      out[i].commandBufferCount = count[i];
   return dropped;
}

/* ---- counters ---- */
struct xsub_stats xsub_stats;

const char *
xsub_reject_name(enum xsub_reject r)
{
   static const char *const names[XSUB_J_N] = {
      [XSUB_J_OTHER] = "another command",
      [XSUB_J_BARRIER] = "another barrier",
      [XSUB_J_EMPTY] = "no barrier",
      [XSUB_J_LAYER] = "the layer's time stamps",
      [XSUB_J_FAMILY] = "queue family",
      [XSUB_J_UNKNOWN] = "unknown command",
      [XSUB_J_OPEN] = "not ended",
      [XSUB_J_FULL] = "table full",
   };
   return (unsigned)r < XSUB_J_N ? names[r] : "?";
}

uint64_t
xsub_stats_line(char *buf, size_t n)
{
   const uint64_t calls = atomic_load(&xsub_stats.calls), dropped = atomic_load(&xsub_stats.dropped),
                  kept = atomic_load(&xsub_stats.kept), marked = atomic_load(&xsub_stats.marked),
                  forgotten = atomic_load(&xsub_stats.forgotten);
   uint64_t sum = ((calls * 1000003u + dropped) * 31 + kept) * 31 + marked * 7 + forgotten, not = 0;
   char why[300] = "";
   for (unsigned r = 0; r < XSUB_J_N; r++) {
      const uint64_t k = atomic_load(&xsub_stats.rejected[r]);
      not += k;
      sum = sum * 31 + k;
      snprintf(why + strlen(why), sizeof(why) - strlen(why), "%s%s %llu", r ? ", " : "", xsub_reject_name(r),
               (unsigned long long)k);
   }
   snprintf(buf, n,
            "submit: %llu queue submissions (%llu submit infos): %llu barrier command buffers left out, %llu kept; "
            "command buffers begun as the barrier's: %llu taken for it (%llu recorded again or freed since), %llu "
            "not (%s)",
            (unsigned long long)calls, (unsigned long long)atomic_load(&xsub_stats.infos),
            (unsigned long long)dropped, (unsigned long long)kept, (unsigned long long)marked,
            (unsigned long long)forgotten, (unsigned long long)not, why);
   return sum;
}
