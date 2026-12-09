/* fill.h - XMX_LAYER_FILL=cs: large vkCmdFillBuffer calls as a compute dispatch.
 *
 * ANV fills a buffer with one BLORP rectangle on the 3D pipeline, over a linear surface that is as wide as the range
 * allows (Mesa 26.3: anv_cmd_buffer_fill_area in anv_blorp.c, isl_surf_from_mem). On an Arc B390 that writes about
 * 50 to 70 GB/s; a compute shader storing the same bytes through the data port is several times faster while they
 * fit the GPU's cache. vkd3d-proton turns D3D12's ClearUnorderedAccessView of a buffer into vkCmdFillBuffer
 * (d3d12_command_list_clear_uav_builtin), and XeSS frame generation clears two buffers of 8.2 and 4.6 MB that way
 * before every generated frame.
 *
 * With XMX_LAYER_FILL=cs the layer records, in place of such a fill, a dispatch of a pipeline of its own that stores
 * the value through the buffer's device address (fill.comp), between two barriers of its own, and then binds the
 * compute pipeline and pushes the compute push constants the application had: the application's state is as before.
 * A fill stays the driver's when the layer cannot be sure of the same result (xfill_reason). XMX_LAYER_FILL=off, or
 * any other value: nothing of this is hooked and every call is passed on as before. Unset: cs for vkd3d-proton, off
 * for every other application (XFILL_DEFAULT_VKD3D below, engine.h).
 *
 * This file has the parts that need no driver, so that tests/test_fill.c can run them: the switch, what a fill becomes
 * (xfill_plan) and the counters. layer.c has the hooks, the pipeline and the calls into the driver;
 * docs/dev/how-it-works.md, "Buffer Fills as Compute Dispatches", has the rules and the reasons. */
#pragma once
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <vulkan/vulkan.h>

/* ---- the switch ---- */
/* What an unset XMX_LAYER_FILL means for vkd3d-proton (an application whose Vulkan engine name is "vkd3d", engine.h):
 * true = cs, false = off. This line is the only place that decides it. For every other application unset means off,
 * whatever this line says: the mode was measured and device-tested under vkd3d-proton only (Wuthering Waves, XeSS SR
 * + FG 4x, Arc B390, 2026-12-08: a fill of 8.2 MB in 12.9 us in place of 120.4 us, about 0.6 ms of GPU time per
 * rendered frame at 4x). XMX_LAYER_FILL=cs opts another engine in (the mode's own conditions, fill_setup in layer.c,
 * still decide per device), and XMX_LAYER_FILL=off turns the mode off for vkd3d-proton too. Unset also means off
 * next to this project's patched driver, where the mode was not tested (engine.h). */
#define XFILL_DEFAULT_VKD3D true
/* XMX_LAYER_FILL (read once): xfill_cs: it says cs; xfill_env_unset: unset or empty; xfill_env_bad: a value that is
 * neither "cs" nor "off" (it counts as off), else NULL */
bool xfill_cs(void);
bool xfill_env_unset(void);
const char *xfill_env_bad(void);
/* The mode for an application with this Vulkan engine name (NULL or "": none given): what the variable says, and
 * while it is unset XFILL_DEFAULT_VKD3D for vkd3d-proton and off for everything else. */
bool xfill_wanted(const char *engine);
/* XMX_LAYER_FILL_MIN=<bytes>: the smallest fill that is replaced (default XFILL_MIN_DEFAULT; read once) */
#define XFILL_MIN_DEFAULT 65536u
uint64_t xfill_min(void);
/* XMX_LAYER_FILL_ANY_DRIVER=1 (read once): for the layer's own test on a software driver (tests/filltest.c) only.
 * The barriers and the state that is put back are those ANV needs; nothing was checked for another driver. */
bool xfill_any_driver(void);

/* ---- the shader's shape (fill.comp) ---- */
#define XFILL_LOCAL 64u         /* invocations of a group */
#define XFILL_CHUNK_WORDS 16u   /* 32-bit words an invocation stores */
#define XFILL_GROUP_WORDS (XFILL_LOCAL * XFILL_CHUNK_WORDS)

/* its push constants: the only ones of the layer's pipeline layout (compute stage, bytes 0 to 15) */
struct xfill_push {
   uint64_t addr;    /* the device address of the first word */
   uint32_t words;
   uint32_t value;
};
#define XFILL_PUSH_BYTES 16u

/* why a fill stays the driver's */
enum xfill_reason {
   XFILL_OK,
   XFILL_R_SMALL,         /* fewer bytes than XMX_LAYER_FILL_MIN */
   XFILL_R_BUFFER,        /* the buffer was not created with the device address usage, or is sparse */
   XFILL_R_RANGE,         /* an offset or size that is not a multiple of 4, or a range outside the buffer (not valid:
                           * passed on as it is) */
   XFILL_R_LARGE,         /* more groups than one dispatch may have, or 4 GiB and more (the shader's offsets) */
   XFILL_R_ADDRESS,       /* the driver gave no address, or one that is not a multiple of 4 */
   XFILL_R_SECONDARY,     /* in a secondary command buffer */
   XFILL_R_FAMILY,        /* a command buffer of a queue family without graphics and compute, or of an unknown one */
   XFILL_R_CONDITIONAL,   /* conditional rendering is active: it would discard a dispatch, but not a fill */
   XFILL_R_STATISTICS,    /* a pipeline statistics query that counts compute shader invocations is active */
   XFILL_R_N
};
const char *xfill_reason_name(enum xfill_reason r);

/* what a fill becomes */
struct xfill_plan {
   VkDeviceSize bytes;   /* the bytes it writes (VK_WHOLE_SIZE resolved) */
   uint32_t words;
   uint32_t groups;      /* vkCmdDispatch(groups, 1, 1) */
};
/* A fill of `size` bytes (or VK_WHOLE_SIZE) at `off` of a buffer of buf_size bytes: XFILL_OK and *out, or the reason
 * (SMALL, RANGE or LARGE) it is left for. max_groups: the device's maxComputeWorkGroupCount[0]. */
enum xfill_reason xfill_plan(VkDeviceSize buf_size, VkDeviceSize off, VkDeviceSize size, uint64_t min_bytes,
                             uint32_t max_groups, struct xfill_plan *out);

/* ---- counters, for the log ---- */
struct xfill_stats {
   atomic_uint_fast64_t seen, seen_bytes;           /* vkCmdFillBuffer calls on a device where the switch is on (the
                                                     * bytes of those whose size the layer knows) */
   atomic_uint_fast64_t replaced, replaced_bytes;   /* ... recorded as a dispatch */
   atomic_uint_fast64_t left[XFILL_R_N];            /* ... left to the driver, by reason */
};
extern struct xfill_stats xfill_stats;
/* the counters as one line; returns a number that changes when a counter does */
uint64_t xfill_stats_line(char *buf, size_t n);
