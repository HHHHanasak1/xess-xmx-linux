/* drawprof.h - GPU time per pipeline of every draw and dispatch (XMX_LAYER_DRAWPROF=<csv path>), a developer tool, off
 * by default (docs/dev/debugging.md), and only in a layer built with the tools (tools.h).
 *
 * Recording runs while the control file <csv path>.on exists (checked at presents); about two seconds after it is
 * removed the totals of that recording go to <csv path>.r<n> (n = 1, 2, ... per recording): one line per pipeline,
 * the SPIR-V hashes of its stages, the number of timed calls and their GPU time. A time stamp pair at the bottom of
 * the pipe brackets each call in a primary command buffer of a queue family with graphics or compute, so the calls are
 * serialised: the times are each call alone, and the frame rate drops while recording. XMX_LAYER_DRAWPROF_SPV=<dir>
 * also writes the SPIR-V of every shader module as <dir>/<hash>.spv. XMX_LAYER_DRAWPROF_TRACE=<hash prefix> logs the
 * creation of the pipelines with a stage of such a hash, and some of their binds.
 *
 * XMX_LAYER_DRAWPROF_CMDS=1 (read once, off by default) also times the commands that are not draws or dispatches,
 * the same way: each type of command is a pseudo pipeline of its own, vs = fs = cs = 0 and
 * oth = XDP_CMD_OTH | type (c0de0000000000tt, tt from XDP_CMD_TYPES below; a command's KHR/EXT alias has its type).
 * Every timed primary command buffer is also timed as a whole, from a time stamp right after its begin (and the
 * reset of the layer's query pool) to one at its end: oth = XDP_CMD_OTH | queue family << 8 | XDP_C_CMDBUF
 * (c0de0000000000ff on family 0, c0de0000000001ff on family 1, c0de00000000ffff for the families from 16 on).
 * The sum of these per present is the GPU time spent in command buffers (a queue at a time: work of two queues
 * that overlaps counts twice); minus every timed call it leaves what no pair covers (the pipeline filling and
 * draining between the pairs, secondary command buffers recorded inside a render pass, ...). */
#pragma once
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "tools.h"

typedef void (*xdp_log_fn)(const char *fmt, ...);

struct xdp_pipe {
   void *dev;                   /* first: the layer purges per-device map entries by it */
   uint64_t vs, fs, oth, cs;    /* SPIR-V hashes (0: no such stage); oth = tessellation, geometry, mesh, task */
   atomic_uint_fast64_t n, ns;
   bool trace;                  /* XMX_LAYER_DRAWPROF_TRACE matched */
   struct xdp_pipe *next;       /* every pipeline seen, kept for the report */
};

/* calls seen while recording but not timed, by reason (XDP_U_*), for the report. DGC counts every
 * vkCmdExecuteGeneratedCommandsEXT (each is timed as one call of the bound pipeline), DGC_NOPIPE those without one
 * (also in NOPIPE). NOSTAMP and the CMD reasons only with XMX_LAYER_DRAWPROF_CMDS (NOSTAMP: in a render pass instance
 * where a time stamp may not go: multiview, secondary command buffer contents only, or between a suspension and the
 * resumption; CMD_FAMILY: in a command buffer of a queue family without graphics and compute). */
enum { XDP_U_NOPIPE, XDP_U_NOTBEGUN, XDP_U_DGC, XDP_U_DGC_NOPIPE, XDP_U_SECONDARY, XDP_U_NOSTAMP,
       XDP_U_CMD_NOTBEGUN, XDP_U_CMD_SECONDARY, XDP_U_CMD_FAMILY, XDP_U_N };

/* ---- XMX_LAYER_DRAWPROF_CMDS ---- */
#define XDP_CMD_OTH 0xc0de000000000000ull
/* X(enum name, type = low byte of oth, the command(s); KHR/EXT aliases of a command share its type) */
#define XDP_CMD_TYPES(X) \
   X(PIPELINE_BARRIER, 0x01, "PipelineBarrier") \
   X(PIPELINE_BARRIER2, 0x02, "PipelineBarrier2") \
   X(BEGIN_RENDERING, 0x03, "BeginRendering") \
   X(END_RENDERING, 0x04, "EndRendering") \
   X(END_RENDERING2, 0x05, "EndRendering2KHR") \
   X(BEGIN_RENDER_PASS, 0x06, "BeginRenderPass") \
   X(BEGIN_RENDER_PASS2, 0x07, "BeginRenderPass2") \
   X(NEXT_SUBPASS, 0x08, "NextSubpass") \
   X(NEXT_SUBPASS2, 0x09, "NextSubpass2") \
   X(END_RENDER_PASS, 0x0a, "EndRenderPass") \
   X(END_RENDER_PASS2, 0x0b, "EndRenderPass2") \
   X(CLEAR_ATTACHMENTS, 0x0c, "ClearAttachments") \
   X(CLEAR_COLOR_IMAGE, 0x0d, "ClearColorImage") \
   X(CLEAR_DEPTH_STENCIL_IMAGE, 0x0e, "ClearDepthStencilImage") \
   X(COPY_BUFFER, 0x0f, "CopyBuffer") \
   X(COPY_BUFFER2, 0x10, "CopyBuffer2") \
   X(COPY_IMAGE, 0x11, "CopyImage") \
   X(COPY_IMAGE2, 0x12, "CopyImage2") \
   X(COPY_BUFFER_TO_IMAGE, 0x13, "CopyBufferToImage") \
   X(COPY_BUFFER_TO_IMAGE2, 0x14, "CopyBufferToImage2") \
   X(COPY_IMAGE_TO_BUFFER, 0x15, "CopyImageToBuffer") \
   X(COPY_IMAGE_TO_BUFFER2, 0x16, "CopyImageToBuffer2") \
   X(BLIT_IMAGE, 0x17, "BlitImage") \
   X(BLIT_IMAGE2, 0x18, "BlitImage2") \
   X(RESOLVE_IMAGE, 0x19, "ResolveImage") \
   X(RESOLVE_IMAGE2, 0x1a, "ResolveImage2") \
   X(FILL_BUFFER, 0x1b, "FillBuffer") \
   X(UPDATE_BUFFER, 0x1c, "UpdateBuffer") \
   X(COPY_QUERY_POOL_RESULTS, 0x1d, "CopyQueryPoolResults") \
   X(RESET_QUERY_POOL, 0x1e, "ResetQueryPool") \
   X(BEGIN_QUERY, 0x1f, "BeginQuery") \
   X(END_QUERY, 0x20, "EndQuery") \
   X(WRITE_TIMESTAMP, 0x21, "WriteTimestamp") \
   X(WRITE_TIMESTAMP2, 0x22, "WriteTimestamp2") \
   X(SET_EVENT, 0x23, "SetEvent") \
   X(SET_EVENT2, 0x24, "SetEvent2") \
   X(RESET_EVENT, 0x25, "ResetEvent") \
   X(RESET_EVENT2, 0x26, "ResetEvent2") \
   X(WAIT_EVENTS, 0x27, "WaitEvents") \
   X(WAIT_EVENTS2, 0x28, "WaitEvents2") \
   X(EXECUTE_COMMANDS, 0x29, "ExecuteCommands") \
   X(BEGIN_CONDITIONAL_RENDERING, 0x2a, "BeginConditionalRenderingEXT") \
   X(END_CONDITIONAL_RENDERING, 0x2b, "EndConditionalRenderingEXT") \
   X(BUILD_ACCELERATION_STRUCTURES, 0x2c, "BuildAccelerationStructuresKHR") \
   X(COPY_ACCELERATION_STRUCTURE, 0x2d, "CopyAccelerationStructureKHR") \
   X(WRITE_ACCELERATION_STRUCTURES_PROPERTIES, 0x2e, "WriteAccelerationStructuresPropertiesKHR") \
   X(TRACE_RAYS, 0x2f, "TraceRaysKHR") \
   X(TRACE_RAYS_INDIRECT, 0x30, "TraceRaysIndirectKHR") \
   X(TRACE_RAYS_INDIRECT2, 0x31, "TraceRaysIndirect2KHR") \
   X(PREPROCESS_GENERATED_COMMANDS, 0x32, "PreprocessGeneratedCommandsEXT")
enum {
#define X(e, v, s) XDP_C_##e = v,
   XDP_CMD_TYPES(X)
#undef X
   XDP_C_N,                     /* types 1 .. XDP_C_N - 1 */
   XDP_C_CMDBUF = 0xff,         /* a whole primary command buffer; bits 8-15 of oth: its queue family */
};
/* XMX_LAYER_DRAWPROF_CMDS_TRACE=1 (read once, with XMX_LAYER_DRAWPROF_CMDS): while recording, the layer log gets the
 * parameters of the fills, updates, copies and blits, at most XDP_TRACE_MAX lines per type and recording (layer.c) */
#define XDP_TRACE_MAX 300

#if XMX_LAYER_TOOLS
bool xdp_enabled(void);
/* recording now (a command buffer begun while this is true is timed) */
bool xdp_active(void);
/* the number of the current or last recording (1, 2, ...) */
unsigned xdp_recording(void);
uint64_t xdp_hash(const uint32_t *code, size_t bytes);   /* also writes the module with XMX_LAYER_DRAWPROF_SPV */
/* XMX_LAYER_DRAWPROF_TRACE=<hash prefix> (read once): the SPIR-V hash h (not 0) starts with it */
bool xdp_traced(uint64_t h);
struct xdp_pipe *xdp_pipe_new(void *dev, uint64_t vs, uint64_t fs, uint64_t oth, uint64_t cs);
void xdp_add(struct xdp_pipe *p, uint64_t ns);
void xdp_lost(unsigned n);
void xdp_untimed(unsigned reason);
/* polls the control file and writes the report */
void xdp_present(xdp_log_fn log);
/* XMX_LAYER_DRAWPROF_CMDS set (implies xdp_enabled()) */
bool xdp_cmds(void);
/* a command buffer harvested without its end time stamp (its pair is also counted by xdp_lost) */
void xdp_cmdbuf_open(void);
/* the pseudo pipeline of a command type, of the command buffers of a queue family; NULL if off */
struct xdp_pipe *xdp_cmd_pipe(unsigned type);
struct xdp_pipe *xdp_cmdbuf_pipe(unsigned family);
/* logs the table of the types (once per process) */
void xdp_cmd_table(xdp_log_fn log);
const char *xdp_cmd_name(unsigned type);
bool xdp_cmds_trace(void);
/* true: log a line for a call of this type now (recording, and the type's lines of this recording under the limit) */
bool xdp_trace_take(unsigned type);
#else
/* a layer built without the tools: never on */
static inline bool xdp_enabled(void) { return false; }
static inline bool xdp_active(void) { return false; }
static inline unsigned xdp_recording(void) { return 0; }
static inline uint64_t xdp_hash(const uint32_t *code, size_t bytes) { return 0; }
static inline bool xdp_traced(uint64_t h) { return false; }
static inline struct xdp_pipe *xdp_pipe_new(void *dev, uint64_t vs, uint64_t fs, uint64_t oth, uint64_t cs)
{
   return NULL;
}
static inline void xdp_add(struct xdp_pipe *p, uint64_t ns) {}
static inline void xdp_lost(unsigned n) {}
static inline void xdp_untimed(unsigned reason) {}
static inline void xdp_present(xdp_log_fn log) {}
static inline bool xdp_cmds(void) { return false; }
static inline void xdp_cmdbuf_open(void) {}
static inline struct xdp_pipe *xdp_cmd_pipe(unsigned type) { return NULL; }
static inline struct xdp_pipe *xdp_cmdbuf_pipe(unsigned family) { return NULL; }
static inline void xdp_cmd_table(xdp_log_fn log) {}
static inline const char *xdp_cmd_name(unsigned type) { return "?"; }
static inline bool xdp_cmds_trace(void) { return false; }
static inline bool xdp_trace_take(unsigned type) { return false; }
#endif
