/* layouts.h - ANV's serialized compute shader, one table per Mesa minor version. The values of 26.1 and 26.3 are
 * measured, not taken from Mesa's sources: 26.1 in E3 of the decoupling work, 26.3 with tests/layout_probe.py on
 * pipeline binaries of the variant shaders (tests/variants) exported by an unpatched 26.3.0-rc3 (`probe export`).
 * 27.0 is read from Mesa main's anv_shader_serialize and intel_shader_info (3c83f865bfe, 2026-12-06), every offset
 * checked against the variants' exports of a build of that commit. A version not in the list is not served (the
 * shim's self-test stays unanswered, XeSS uses its generic paths).
 * This project's patched drivers (patches/) serialize the same layout with prog_data longer by the C-for-Metal
 * fields of brw_cs_prog_data (pd_size_patched; every offset in the table is in front of them): measured the same way
 * on patched 26.1.2 (656) and 26.3.0 (664).
 * A driver built with this project's performance series (patches/mesa-26.3-perf/; the package's lib/mesa-perf-*)
 * has another struct anv_push_range, 12 bytes in place of 8, so the bind map's four push ranges are 48 bytes
 * (anv_layout_perf; read from the series' patch "anv: make the start of a push range 16 bits" and checked against
 * the template that such a build exports, tests/fixtures). Nothing else of the serialized shader differs.
 * The template tells which of the three a driver is (anvbin_detect; layer.c, template_get): the driver's version
 * string is the same for the patched driver and need not say anything for a build somebody made of the series.
 *
 * Order of the payload (anvbin.c):
 *   26.1, 26.3: stage, code size, code, brw_cs_prog_data (pd_size; its num_relocs counts the relocations), relocations
 *   27.0:       stage, intel_shader_info (pd_size), code size, code, relocation count, relocations
 *   then both:  statistics count + entries, xfb, push descriptor info, bind map */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

struct anv_layout {
   const char *version;         /* driverInfo prefix, e.g. "Mesa 26.1." */
   uint32_t pd_size, pd_size_patched, stats_size, reloc_size, emb_size, input_att_size, push_ranges_size, dyn_desc_size, max_inline;
   /* One struct anv_push_range of the bind map's four (push_ranges_size = 4 * pr_size): where its set, its start and
    * its length are, start and length in units of 32 bytes, start pr_start_size bytes wide. Mesa: u32 index, u8 set,
    * u8 dynamic offset index, u8 start, u8 length */
   uint8_t pr_size, pr_set, pr_start, pr_start_size, pr_length;
   bool perf_build;             /* this version has a build with the performance series (anv_layout_perf) */
   /* Mesa !45002 (27.0) replaced brw_*_prog_data by intel_shader_bin::info, which the driver writes in front of the
    * code; the code size and the relocation count are fields of the payload of their own then (program_size and
    * num_relocs -1) */
   bool info_first;
   uint32_t max_stats;          /* the most statistics entries the driver reads back (27.0: 3), 0: no limit known */
   /* brw_stage_prog_data / the common part of intel_shader_info */
   uint32_t stage, total_scratch, total_shared, grf_used, source_hash, source_hash_size;
   int program_size, num_relocs;   /* -1: not in prog_data (27.0) */
   /* brw_cs_prog_data / intel_shader_info::wg and ::cs */
   uint32_t local_size, prog_offset, prog_mask, prog_spilled, uses_barrier, generate_local_id, walk_order, uses_sampler;
   bool masks_u8;               /* prog_mask and prog_spilled are uint8_t (27.0), not unsigned */
   int uses_inline_push_addr;   /* -1: none (26.3: inline data follows the bind map's inline dword count) */
   int uses_systolic;           /* -1: not located (left as the template has it) */
   bool zero_prog_data;         /* start from a zeroed prog_data (26.1, as tested) or from the template's (26.3) */
   int null_set;                /* set id of the null surface for unused binding-table slots; -1: not measured, the
                                 * slots get the kernel's first surface instead (never accessed) */
   uint16_t layout_type_direct;
   uint8_t inl_num_wg[3];       /* inline dword ids of num_workgroups x/y/z */
   /* vkd3d-proton's VK_EXT_descriptor_heap mode (docs/dev/descriptor-heap-design.md); dyn_state_base 0: not served on
    * this version. layout_type_heap: the binding mode in the bind map of a shader compiled for a heap pipeline. Mesa
    * 26.3 takes a shader's binding mode from its descriptor set layouts (anv_shader_compile.c,
    * set_layouts_get_layout_type), and a heap pipeline has none: ANV_SHADER_BINDING_MODE_UNKNOWN (0), measured on
    * 26.3.1 (the command buffer's mode comes from vkCmdBindResourceHeapEXT instead). The two addresses are ANV's
    * virtual address layout (anv_va.c, Gfx12.5+ with direct descriptors), not measured: the dynamic state pool
    * (DynamicStateBaseAddress, what a sampler header pointer is relative to) and the dynamic visible pool (where
    * descriptor heap buffers live, 2 GiB; vkd3d-proton's heaps were seen there) */
   uint16_t layout_type_heap;
   uint64_t dyn_state_base, dyn_visible_base;
};

static const struct anv_layout anv_layouts[] = {
   {
      .version = "Mesa 26.1.",
      .pd_size = 152, .pd_size_patched = 656, .stats_size = 72, .reloc_size = 16, .emb_size = 40, .input_att_size = 36,
      .push_ranges_size = 32, .dyn_desc_size = 32, .max_inline = 8,
      .pr_size = 8, .pr_set = 4, .pr_start = 6, .pr_start_size = 1, .pr_length = 7,
      .stage = 0, .total_scratch = 20, .total_shared = 24, .program_size = 28, .num_relocs = 40, .grf_used = 68,
      .source_hash = 72, .source_hash_size = 4,
      .local_size = 80, .prog_offset = 92, .prog_mask = 104, .prog_spilled = 108, .uses_barrier = 112,
      .generate_local_id = 117, .walk_order = 120, .uses_sampler = 124,
      .uses_inline_push_addr = 114, .uses_systolic = 116, .zero_prog_data = true,
      .layout_type_direct = 2, .inl_num_wg = { 149, 150, 151 }, .null_set = 252,
   },
   {
      /* 26.3.0-rc3: prog_data 8 bytes longer (64-bit source hash), the compute fields 8 bytes further on,
       * uses_inline_push_addr gone, "direct" layout type 1, num_workgroups inline ids 66..68 */
      .version = "Mesa 26.3.",
      .pd_size = 160, .pd_size_patched = 664, .stats_size = 80, .reloc_size = 16, .emb_size = 40, .input_att_size = 36,
      .push_ranges_size = 32, .dyn_desc_size = 32, .max_inline = 8,
      .pr_size = 8, .pr_set = 4, .pr_start = 6, .pr_start_size = 1, .pr_length = 7, .perf_build = true,
      .stage = 0, .total_scratch = 20, .total_shared = 24, .program_size = 28, .num_relocs = 40, .grf_used = 68,
      .source_hash = 72, .source_hash_size = 8,
      .local_size = 88, .prog_offset = 100, .prog_mask = 112, .prog_spilled = 116, .uses_barrier = 120,
      .generate_local_id = 125, .walk_order = 128, .uses_sampler = 132,
      .uses_inline_push_addr = -1, .uses_systolic = -1, .zero_prog_data = false,
      .layout_type_direct = 1, .inl_num_wg = { 66, 67, 68 }, .null_set = -1,
      .layout_type_heap = 0, .dyn_state_base = 0x2c0000000ull, .dyn_visible_base = 0x300000000ull,
   },
   {
      /* 27.0.0-devel since Mesa !45002 (2026-11-21): the 928-byte intel_shader_info in front of the code (source_hash
       * 0, stage 8, total_scratch 16, total_shared 20, grf_used 24, wg at 72, cs at 352), prog_mask and prog_spilled
       * single bytes, uses_systolic next to uses_barrier; at most 3 statistics entries, embedded sampler entries of
       * 56 bytes, up to 16 inline dwords. The bind map, the binding modes, the binding table entry and the
       * num_workgroups dwords (anv_push_constants) are those of 26.3. A main build from before !45002 serializes as
       * 26.3 does and is not served. Written as the 26.3 kernels are (the template's info with the kernel's fields
       * over it); tested on an Arc B390 with a build of 3c83f865bfe: self-test, XeSS SR + FG 4x in a game. */
      .version = "Mesa 27.0.",
      .pd_size = 928, .stats_size = 80, .reloc_size = 16, .emb_size = 56, .input_att_size = 36,
      .push_ranges_size = 32, .dyn_desc_size = 32, .max_inline = 16,
      .pr_size = 8, .pr_set = 4, .pr_start = 6, .pr_start_size = 1, .pr_length = 7,
      .info_first = true, .max_stats = 3,
      .stage = 8, .total_scratch = 16, .total_shared = 20, .program_size = -1, .num_relocs = -1, .grf_used = 24,
      .source_hash = 0, .source_hash_size = 8,
      .local_size = 72, .prog_offset = 84, .prog_mask = 96, .prog_spilled = 97, .uses_barrier = 98,
      .generate_local_id = 384, .walk_order = 352, .uses_sampler = 382, .masks_u8 = true,
      .uses_inline_push_addr = -1, .uses_systolic = 99, .zero_prog_data = false,
      .layout_type_direct = 1, .inl_num_wg = { 66, 67, 68 }, .null_set = -1,
      .layout_type_heap = 0, .dyn_state_base = 0x2c0000000ull, .dyn_visible_base = 0x300000000ull,
   },
};

static inline const struct anv_layout *
anv_layout_for(const char *driver_info)
{
   for (unsigned i = 0; i < sizeof(anv_layouts) / sizeof(anv_layouts[0]); i++)
      if (!strncmp(driver_info, anv_layouts[i].version, strlen(anv_layouts[i].version)))
         return &anv_layouts[i];
   return NULL;
}

/* The layout of this project's patched driver of a version (patches/, patches/mesa-26.3/): prog_data longer by the
 * C-for-Metal fields. false if the version has none. */
static inline bool
anv_layout_patched(const struct anv_layout *L, struct anv_layout *out)
{
   if (!L->pd_size_patched)
      return false;
   *out = *L;
   out->pd_size = L->pd_size_patched;
   return true;
}

/* The layout of a build of a version with this project's performance series (patches/mesa-26.3-perf/): struct
 * anv_push_range is u32 index, u16 start, u8 set, u8 dynamic offset index, u8 length and three bytes of padding.
 * false if the version has no such build. */
static inline bool
anv_layout_perf(const struct anv_layout *L, struct anv_layout *out)
{
   if (!L->perf_build)
      return false;
   *out = *L;
   out->pr_size = 12;
   out->pr_start = 4;
   out->pr_start_size = 2;
   out->pr_set = 6;
   out->pr_length = 8;
   out->push_ranges_size = 4 * out->pr_size;
   return true;
}

/* binding table entry (the same in 26.1, 26.3 and 27.0) */
#define SIZEOF_BINDING 16
#define BINDING_OFF_index 0
#define BINDING_OFF_binding 4
#define BINDING_OFF_set_offset 8
#define BINDING_OFF_set 12
#define BINDING_OFF_plane 13
#define SET_NULL 252
#define STAGE_COMPUTE 5
