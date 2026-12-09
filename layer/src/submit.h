/* submit.h - XMX_LAYER_SUBMIT_BARRIER: vkd3d-proton's full-barrier command buffer left out of queue submissions.
 *
 * On a driver it does not trust to make a submission's writes visible by itself (every driver but RADV, AMD's and
 * NVIDIA's: vkd3d_driver_implicitly_syncs_host_readback, libs/vkd3d/command.c), vkd3d-proton records one command
 * buffer per Vulkan queue, once, begun with VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT, that holds a single
 * vkCmdPipelineBarrier2 with one memory barrier (every command's memory writes -> every command's and the host's
 * reads), and appends it to every ExecuteCommandLists submission. ANV cannot chain a command buffer that is in
 * simultaneous use to the ones in front of it (anv_cmd_buffer_is_chainable, anv_private.h), so every such submission
 * goes to the kernel as two batches: the command lists, then the barrier alone (anv_queue_submit_cmd_buffers_locked,
 * anv_batch_chain.c). In Wuthering Waves at XeSS-FG 4x that is 10.8 of 27 batches per rendered frame.
 *
 * On the xe kernel driver that second batch does nothing the first one's end has not done. The kernel puts a
 * PIPE_CONTROL that flushes every write cache, with a command streamer stall, behind every batch of a render or
 * compute engine before it writes the batch's sequence number (which is what signals the fence and the semaphores),
 * and one that invalidates every read cache in front of the next batch (xe_ring_ops.c,
 * __emit_job_gen12_render_compute: emit_render_cache_flush, emit_pipe_invalidate). On Xe2 and Xe3 those two set
 * every bit of the two PIPE_CONTROLs ANV makes of the barrier (docs/dev/how-it-works.md, "vkd3d-proton's Barrier
 * Command Buffer", has the bits side by side).
 *
 * With XMX_LAYER_SUBMIT_BARRIER=drop the layer leaves such a command buffer out of a vkQueueSubmit / vkQueueSubmit2
 * call when no other command buffer follows it in that call. Everything else of the call goes down as it came: the
 * other command buffers, the waits, the signals, the fence, a submit info that is left without command buffers. What a
 * command buffer has to be for that, and where the mode applies, is decided so that leaving it out cannot be seen by
 * any application:
 *  - the command buffer: primary, begun with exactly SIMULTANEOUS_USE, then exactly one vkCmdPipelineBarrier2 (or
 *    vkCmdPipelineBarrier) with that one memory barrier and nothing else, then ended. While such a command buffer is
 *    being recorded every command buffer command the Vulkan headers know goes through the layer (the generated
 *    submit_cmds.inc), so "nothing else" is known, not guessed; a command the layer's build does not know turns the
 *    mode off for the device when the application asks for it. A command buffer the layer itself wrote time stamps into
 *    (the profiling tools) is not taken. Beginning it again, resetting or freeing it, resetting or destroying its pool
 *    forgets it;
 *  - its place: only the run of such command buffers at the very end of a call. In front of another command buffer
 *    the barrier is the application's way to separate the two, and ANV would chain them into one batch without it;
 *  - the queue: a family with graphics or compute (ANV's render and compute engines). On the copy engine the kernel's
 *    flush is not the one ANV makes of the barrier, so those stay;
 *  - the device: Mesa's Intel driver in a version whose submission path was read (xsub_mesa_known), on an Xe2 or Xe3
 *    GPU, on the xe kernel driver in a version whose batch epilogue and prologue were read (xsub_kernel_known), in an
 *    application whose Vulkan engine name is "vkd3d" (engine.h). Anything else: every command buffer is submitted
 *    as before.
 * XMX_LAYER_SUBMIT_BARRIER=keep is the way out: nothing of this is hooked and every call is passed on as it is.
 *
 * This file has the parts that need no driver, so that tests/test_submit.c can run them: the switch, where the mode
 * applies, the barrier's shape, which command buffers of a call are left out (xsub_trim, xsub_trim2) and the counters.
 * layer.c has the hooks and the command buffers' state. */
#pragma once
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <vulkan/vulkan.h>

/* ---- the switch ---- */
enum xsub_mode { XSUB_KEEP, XSUB_DROP };
/* What an unset XMX_LAYER_SUBMIT_BARRIER means. XSUB_DROP: the barrier command buffer is left out on the devices
 * xsub_refusal lets through, and the variable is only needed to turn that off (keep). XSUB_KEEP: nothing changes
 * unless a game's launch options say drop. This line is the only place that decides it. (An unset switch never
 * acts next to this project's patched driver, where the mode was not tested: engine.h, sub_setup in layer.c.) */
#define XSUB_DEFAULT XSUB_DROP
/* XMX_LAYER_SUBMIT_BARRIER (read once): drop or keep; unset: XSUB_DEFAULT (xsub_env_unset); any other value counts
 * as keep (xsub_env_bad: that value, else NULL) */
enum xsub_mode xsub_mode(void);
bool xsub_env_unset(void);
const char *xsub_env_bad(void);
/* XMX_LAYER_SUBMIT_BARRIER_ANY_DRIVER=1 (read once): for the layer's own test on a software driver
 * (tests/submittest.c) and on a driver without a GPU behind it only. It skips the checks of the driver, the GPU and
 * the kernel: nothing of the argument above holds then. */
bool xsub_any_driver(void);

/* ---- where the mode applies ---- */
/* The Mesa versions whose submission path was read for this: a release by its number ("Mesa 26.3.1", whatever git
 * hash a build adds), a development version only with the hash of the commit that was read. */
bool xsub_mesa_known(const char *driver_info);
/* The kernel versions (uname's release, "7.3.5-valve1-...") whose xe_ring_ops.c was read for this. */
bool xsub_kernel_known(const char *release);
/* The kernel driver of the DRM device node major:minor, as sysfs names it ("xe", "i915"); "" if that cannot be read.
 * sysfs: "/sys" (a test passes a folder of its own). */
void xsub_kernel_driver(const char *sysfs, uint32_t major, uint32_t minor, char *out, size_t n);

struct xsub_where {
   const char *engine;        /* VkApplicationInfo::pEngineName, NULL if the application gave none */
   bool anv;                  /* VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA */
   const char *driver_info;   /* VkPhysicalDeviceDriverProperties::driverInfo */
   bool xe2_xe3;              /* a GPU of layer/gpu-ids.txt */
   const char *kernel_driver; /* xsub_kernel_driver */
   const char *kernel_release;
   uint32_t families;         /* bit f: queue family f has graphics or compute */
};
/* NULL if the barrier command buffer may be left out on this device, else why not (a static string). any_driver:
 * xsub_any_driver(), which leaves only the application and the queue families to check. */
const char *xsub_refusal(const struct xsub_where *w, bool any_driver);

/* ---- the barrier ----
 * True for exactly what vkd3d-proton records (vkd3d_queue_create, libs/vkd3d/command.c): no dependency flags, no
 * buffer or image barrier, one memory barrier from VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT / VK_ACCESS_2_MEMORY_WRITE_BIT
 * to ALL_COMMANDS | HOST / MEMORY_READ | HOST_READ, nothing chained to either structure. xsub_full_barrier: the same
 * through vkCmdPipelineBarrier (nb, ni: its buffer and image barrier counts). */
bool xsub_full_barrier2(const VkDependencyInfo *di);
bool xsub_full_barrier(VkPipelineStageFlags src, VkPipelineStageFlags dst, VkDependencyFlags flags, uint32_t nm,
                       const VkMemoryBarrier *m, uint32_t nb, uint32_t ni);

/* ---- a command buffer ----
 * What the layer knows of one (struct xcmd, layer.c). BEGUN: a primary command buffer begun with exactly
 * SIMULTANEOUS_USE, nothing recorded yet; BARRIER: the full barrier and nothing else recorded; MARKED: ended in that
 * state, which makes it a barrier command buffer until it is begun again, reset or freed. Any other command, a second
 * barrier or a barrier of another shape takes a BEGUN or BARRIER one back to NONE. */
enum { XSUB_C_NONE, XSUB_C_BEGUN, XSUB_C_BARRIER, XSUB_C_MARKED };
/* the barrier command buffers a device can have at a time (vkd3d-proton has one per Vulkan queue); one more is
 * submitted as it is */
#define XSUB_SLOTS 64u

/* ---- a call ----
 * Which command buffers of one vkQueueSubmit2 (xsub_trim2) or vkQueueSubmit (xsub_trim) call are left out: the
 * longest run of barrier command buffers (marked says which they are) at the end of the call, counted over its
 * submit infos from the last one backwards; a submit info without command buffers neither ends the run nor changes.
 * The run ends, and that command buffer stays (*kept counts it), at one whose submit info is protected or has a pNext
 * chain the layer cannot vouch for (anything for VkSubmitInfo2, anything but VkTimelineSemaphoreSubmitInfo for
 * VkSubmitInfo), or whose own VkCommandBufferSubmitInfo has one.
 * Returns the number left out. If it is not 0, out[0..n) is the call's array with the command buffer counts of the
 * affected submit infos lowered (their arrays are the application's: only ends are cut off); else out is not written.
 * A call with more than XSUB_MAX_INFOS submit infos is passed on as it is (out has room for that many); *kept counts
 * its last command buffer if that is a barrier command buffer. */
#define XSUB_MAX_INFOS 8u
typedef bool (*xsub_marked_fn)(void *user, VkCommandBuffer cb);
uint32_t xsub_trim2(uint32_t n, const VkSubmitInfo2 *si, VkSubmitInfo2 *out, xsub_marked_fn marked, void *user,
                    uint32_t *kept);
uint32_t xsub_trim(uint32_t n, const VkSubmitInfo *si, VkSubmitInfo *out, xsub_marked_fn marked, void *user,
                   uint32_t *kept);

/* ---- counters, for the log ---- */
/* why a command buffer begun as the barrier's is (primary, exactly SIMULTANEOUS_USE) is not taken for it */
enum xsub_reject {
   XSUB_J_OTHER,     /* another command was recorded into it */
   XSUB_J_BARRIER,   /* a barrier that is not the full one, or a second barrier */
   XSUB_J_EMPTY,     /* ended without a barrier */
   XSUB_J_LAYER,     /* the layer's own time stamps or query reset are in it (the profiling tools) */
   XSUB_J_FAMILY,    /* a queue family without graphics and compute, or one the layer does not know */
   XSUB_J_UNKNOWN,   /* the application has a command buffer command the layer's build does not know */
   XSUB_J_OPEN,      /* begun again, reset or freed before it was ended, or vkEndCommandBuffer failed */
   XSUB_J_FULL,      /* more barrier command buffers than the layer keeps (XSUB_SLOTS) */
   XSUB_J_N
};
const char *xsub_reject_name(enum xsub_reject r);

struct xsub_stats {
   atomic_uint_fast64_t calls, infos;   /* vkQueueSubmit* calls on a device where the mode applies, their submit infos */
   atomic_uint_fast64_t dropped;        /* barrier command buffers left out */
   atomic_uint_fast64_t kept;           /* ... at the end of a call that stayed (xsub_trim's kept, calls with more than
                                         * XSUB_MAX_INFOS submit infos) */
   atomic_uint_fast64_t marked;         /* command buffers taken for the barrier's */
   atomic_uint_fast64_t forgotten;      /* ... begun again, reset or freed since */
   atomic_uint_fast64_t rejected[XSUB_J_N];
};
extern struct xsub_stats xsub_stats;
/* the counters as one line; returns a number that changes when a counter does */
uint64_t xsub_stats_line(char *buf, size_t n);
