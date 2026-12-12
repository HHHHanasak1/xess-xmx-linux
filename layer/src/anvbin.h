/* anvbin.h - ANV's serialized compute shader, as the driver exports it for a template shader the layer creates
 * itself: parse it, write it back, and build a kernel's binary from it. The sizes and offsets come from the table of
 * the running Mesa version (layouts.h).
 *
 * Two wrappings of the same payload:
 *   shader object (vkGetShaderBinaryDataEXT): an 80-byte header (size at 40, BLAKE3 of the whole at 48) + payload
 *   pipeline binary (vkGetPipelineBinaryDataKHR): the payload alone (26.1.2, 26.3.0-rc3 and 27.0 main).
 * Alignment inside the payload is relative to `align_base` (offset of the payload's alignment origin in the data).
 * The order of the payload differs between the versions (layouts.h); `prog_data` holds brw_cs_prog_data (26.x) or
 * intel_shader_info (27.0). */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cmk.h"
#include "layouts.h"

struct anvbin {
   const struct anv_layout *L;
   size_t hdr_len;            /* 80 (shader object) or 0 */
   size_t pre_len;            /* bytes before the payload that are not a header */
   size_t align_base;
   uint8_t pre[16];
   uint8_t header[80];
   uint32_t stage, code_len;
   const uint8_t *code;
   uint8_t prog_data[1024];  /* 664 on the patched 26.3 driver, 928 on 27.0 (layouts.h) */
   uint32_t num_relocs;
   const uint8_t *relocs;
   uint32_t num_stats;
   const uint8_t *stats;
   uint32_t xfb_size;
   const uint8_t *xfb;
   uint32_t instance_multiplier, used_descriptors, fully_promoted;
   uint8_t push_set_buffer;
   uint8_t blake3s[96];
   uint16_t layout_type, binding_mask;
   uint8_t surface_count, sampler_count;
   uint16_t embedded_count;
   uint8_t surf[256 * SIZEOF_BINDING], samp[256 * SIZEOF_BINDING];
   const uint8_t *emb;
   uint8_t input_att[64], push_ranges[64];
   uint8_t inline_count, inline_dwords[16];
   uint8_t used_surface_sets, used_sampler_sets, pushed_sets;
   uint8_t dyn_desc[64];
   uint8_t inferred_behavior;
};

/* false (and err) if d[n] is not a complete payload of layout L */
bool anvbin_parse(const struct anv_layout *L, const uint8_t *d, size_t n, size_t hdr_len, size_t pre_len,
                  size_t align_base, struct anvbin *b, char *err, size_t errlen);

/* Which build of the driver wrote d[n], the layer's template shader as that driver exports it (hdr_len as for
 * anvbin_parse): Mesa as released, this project's patched driver, or a build with this project's performance series
 * (layouts.h). Every layout the version has is tried, and exactly one must take the whole of d. They differ in the
 * size of one block each (prog_data 504 bytes longer, the push ranges 16 bytes longer), so a binary of one does not
 * end where another's does; that only one parses is checked all the same. Returns the build, *out the layout to go
 * on with and *b the parsed template (b->L is L for Mesa as released, else out: point it at the copy that is kept);
 * ANVBIN_BUILD_NONE and err if none parses (the released layout's error) or more than one does. */
enum anvbin_build {
   ANVBIN_BUILD_NONE = 0,
   ANVBIN_BUILD_MESA,      /* L as it is */
   ANVBIN_BUILD_PATCHED,   /* anv_layout_patched: the driver puts XeSS' D3D12 kernels in itself */
   ANVBIN_BUILD_PERF,      /* anv_layout_perf */
};
enum anvbin_build anvbin_detect(const struct anv_layout *L, const uint8_t *d, size_t n, size_t hdr_len,
                                struct anv_layout *out, struct anvbin *b, char *err, size_t errlen);
const char *anvbin_build_name(enum anvbin_build build);

/* Whether a build is this project's patched driver, the one that puts XeSS' D3D12 kernels in itself. The layer keeps
 * that build's layout in a slot of its own and asks for it as d->L == &d->Lp (layer.c): it leaves D3D12 kernels and
 * vkd3d-proton's descriptor heap mode to that driver, and the modes that are on without their switch stand back from
 * it (engine.h: xmx_default_acts). A build with the performance series is not that driver: the layer has the kernels
 * there as on Mesa as released, and the defaults act. */
static inline bool
anvbin_build_is_patched_driver(enum anvbin_build build)
{
   return build == ANVBIN_BUILD_PATCHED;
}

/* malloc'd serialization; with hdr_len 80 the header's size and BLAKE3 are recomputed */
uint8_t *anvbin_write(const struct anvbin *b, size_t *n);

/* What the kernel's binary needs from the layer. */
struct anvbin_kernel {
   const struct xmx_cml *k;   /* the kernel (header, group_count offset) */
   const uint8_t *code;       /* prologue + code (prologue.h) */
   uint32_t code_len;
   uint32_t set;              /* the layer's descriptor set: surface k is its binding k, the sampler binding `sampler` */
   uint32_t sampler_binding;
   bool uses_sampler;
   uint32_t surface_stride;   /* !0: write the entries the template lacks (descriptor k at k * stride), see .c */
};

/* Template t (a shader that uses the layer's set, and the sampler binding) -> the kernel's binary in *out (pointing
 * into t and kc). false and err if the template lacks an entry the kernel needs. */
bool anvbin_kernel(const struct anvbin *t, const struct anvbin_kernel *kc, struct anvbin *out, char *err,
                   size_t errlen);

/* Heap mode (vkd3d-proton's VK_EXT_descriptor_heap): t is the heap template (template_heap.comp, created with
 * VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT). anvbin_heap_template checks that its bind map is what the heap
 * prologue needs (heap binding mode, the push data address inline, the client push data as push range 0) and gives
 * the inline id of the heap's surface offset; info describes the template either way. anvbin_kernel_heap writes the
 * kernel's binary: no binding or sampler table, inline dwords num_workgroups x3, so_dword, push address lo/hi. */
bool anvbin_heap_template(const struct anvbin *t, uint8_t *so_dword, char *info, size_t infolen);
bool anvbin_kernel_heap(const struct anvbin *t, const struct anvbin_kernel *kc, uint8_t so_dword, struct anvbin *out,
                        char *err, size_t errlen);
