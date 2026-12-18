/* test_fsr.c - src/fsr.c (XMX_LAYER_FSR) without a driver:
 *   switch    the variable's values, and what it means for which Vulkan engine while it is unset (XFSR_DEFAULT_VKD3D)
 *   driver    the drivers the unset switch acts on: driverInfo strings, and the package's drivers told by their
 *             folders in made-up packages (links included)
 *   rule      xfsr_rate_is_1x1 against every value the primitive's and the attachment's rate can have
 *   spv       xfsr_spv_flags on hand-made modules and, with a folder, on glslang's (tests/fsr_*.vert, .geom, .frag,
 *             ph.comp)
 *   classify  the state subsets and the dynamic rate of complete pipelines, libraries and links; xfsr_check's reasons
 *   save      the copy of a create info: equal to the application's where the driver reads it, independent of the
 *             application's memory, and no pointer followed that the application may leave dangling
 *   relink    the chain of a create info with other libraries: copies up to the libraries, the application's behind
 *   state     the command buffer state: scripted cases, and random command sequences run twice, as the application
 *             recorded them and as the layer passes them on, against a model of the driver; every draw has to get
 *             the same rate, and a fixed variant is never bound while a set command reaches the driver
 * test_fsr [folder with fsr_*.spv] */
#define _GNU_SOURCE
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../src/fsr.h"

static unsigned fails, checks;
#define CHECK(x)                                              \
   do {                                                       \
      checks++;                                               \
      if (!(x)) {                                             \
         fails++;                                             \
         printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);  \
      }                                                       \
   } while (0)

#undef MIN
#undef MAX
#define KEEP VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR
#define REPLACE VK_FRAGMENT_SHADING_RATE_COMBINER_OP_REPLACE_KHR
#define MIN VK_FRAGMENT_SHADING_RATE_COMBINER_OP_MIN_KHR
#define MAX VK_FRAGMENT_SHADING_RATE_COMBINER_OP_MAX_KHR
#define MUL VK_FRAGMENT_SHADING_RATE_COMBINER_OP_MUL_KHR

#define LIB_VI VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT
#define LIB_PRE VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT
#define LIB_FS VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT
#define LIB_FO VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT

/* ---- the rule: the specification's combination, per axis ---- */
static uint32_t
combine1(unsigned op, uint32_t a, uint32_t b, bool strict)
{
   switch (op) {
   case KEEP: return a;
   case REPLACE: return b;
   case MIN: return a < b ? a : b;
   case MAX: return a > b ? a : b;
   default: return strict ? a * b : a + b;   /* MUL; not strict: "combine rates with an addition" (1, 1 -> 2) */
   }
}

struct rate { uint32_t w, h; };

static struct rate
combine(struct rate pipe, unsigned op0, unsigned op1, struct rate prim, struct rate att, bool strict)
{
   const struct rate a = { combine1(op0, pipe.w, prim.w, strict), combine1(op0, pipe.h, prim.h, strict) };
   return (struct rate){ combine1(op1, a.w, att.w, strict), combine1(op1, a.h, att.h, strict) };
}

static void
test_rule(void)
{
   static const uint32_t sz[3] = { 1, 2, 4 };
   unsigned n = 0, yes = 0;
   for (unsigned wi = 0; wi < 3; wi++)
      for (unsigned hi = 0; hi < 3; hi++)
         for (unsigned op0 = KEEP; op0 <= MUL; op0++)
            for (unsigned op1 = KEEP; op1 <= MUL; op1++)
               for (unsigned f = 0; f < 8; f++) {
                  const bool prim = f & 1, att = f & 2, strict = f & 4;
                  bool all = true;   /* 1x1 whatever the rates that are present say */
                  for (unsigned p = 0; p < (prim ? 9u : 1u); p++)
                     for (unsigned a = 0; a < (att ? 9u : 1u); a++) {
                        const struct rate r = combine((struct rate){ sz[wi], sz[hi] }, op0, op1,
                                                      (struct rate){ sz[p % 3], sz[p / 3] },
                                                      (struct rate){ sz[a % 3], sz[a / 3] }, strict);
                        all = all && r.w == 1 && r.h == 1;
                     }
                  const bool got = xfsr_rate_is_1x1(sz[wi], sz[hi], op0, op1, prim, att, strict);
                  n++;
                  yes += got;
                  if (got != all) {
                     fails++;
                     printf("FAIL rule: %ux%u op %u %u prim %d att %d strict %d: says %d, the combination %d\n", sz[wi],
                            sz[hi], op0, op1, prim, att, strict, got, all);
                  }
               }
   checks += n;
   /* what vkd3d-proton sets by default, and a few that must not pass */
   CHECK(xfsr_rate_is_1x1(1, 1, KEEP, KEEP, true, true, false));
   CHECK(xfsr_rate_is_1x1(1, 1, MAX, MAX, false, false, false));
   CHECK(!xfsr_rate_is_1x1(1, 1, MAX, MAX, false, true, true));
   CHECK(!xfsr_rate_is_1x1(1, 1, MAX, KEEP, true, false, true));
   CHECK(!xfsr_rate_is_1x1(2, 2, KEEP, KEEP, false, false, true));
   CHECK(!xfsr_rate_is_1x1(1, 2, KEEP, KEEP, false, false, true));
   CHECK(!xfsr_rate_is_1x1(1, 1, MUL, KEEP, false, false, false));
   CHECK(xfsr_rate_is_1x1(1, 1, MUL, MUL, false, false, true));
   CHECK(xfsr_rate_is_1x1(4, 4, REPLACE, KEEP, false, true, false));   /* replaced by the absent primitive rate */
   CHECK(xfsr_rate_is_1x1(4, 4, KEEP, MIN, true, false, false));       /* min with the absent attachment rate */
   /* values no application may set: nothing is certain */
   CHECK(!xfsr_rate_is_1x1(0, 1, KEEP, KEEP, false, false, true));
   CHECK(!xfsr_rate_is_1x1(1, 3, KEEP, KEEP, false, false, true));
   CHECK(!xfsr_rate_is_1x1(8, 8, REPLACE, KEEP, false, false, true));
   CHECK(!xfsr_rate_is_1x1(1, 1, (VkFragmentShadingRateCombinerOpKHR)5, KEEP, false, false, true));
   CHECK(!xfsr_rate_is_1x1(1, 1, KEEP, (VkFragmentShadingRateCombinerOpKHR)0x7fffffff, false, false, true));
   printf("test_fsr rule: %u states checked against the combination, %u of them 1x1\n", n, yes);
}

/* ---- SPIR-V ---- */
#define OP(op, wc) (((uint32_t)(wc) << 16) | (op))
static void
test_spv(const char *dir)
{
   const uint32_t head[5] = { 0x07230203, 0x00010300, 0, 16, 0 };
   uint32_t m[64];
   size_t n;
#define BEGIN() (memcpy(m, head, sizeof(head)), n = 5)
#define W(x) (m[n++] = (x))
   /* a vertex shader that writes the primitive rate, with transform feedback */
   BEGIN();
   W(OP(15, 4)); W(0); W(4); W(0x6e69616d);            /* OpEntryPoint Vertex %4 "main" */
   W(OP(16, 3)); W(4); W(11);                          /* OpExecutionMode %4 Xfb */
   W(OP(71, 4)); W(9); W(11); W(4432);                 /* OpDecorate %9 BuiltIn PrimitiveShadingRateKHR */
   W(OP(54, 5)); W(2); W(4); W(0); W(3);               /* OpFunction */
   CHECK(xfsr_spv_flags(m, n) == (XFSR_SPV_OK | XFSR_SPV_GRAPHICS | XFSR_SPV_PRIM_RATE | XFSR_SPV_XFB));
   /* the built-in as a block member; a mesh shader */
   BEGIN();
   W(OP(15, 4)); W(5365); W(4); W(0x6e69616d);
   W(OP(72, 5)); W(9); W(1); W(11); W(4432);
   CHECK(xfsr_spv_flags(m, n) == (XFSR_SPV_OK | XFSR_SPV_GRAPHICS | XFSR_SPV_PRIM_RATE));
   /* a fragment shader that reads ShadingRateKHR (4444): not the primitive rate */
   BEGIN();
   W(OP(15, 4)); W(4); W(4); W(0x6e69616d);
   W(OP(71, 4)); W(9); W(11); W(4444);
   W(OP(16, 3)); W(4); W(7);                           /* OriginUpperLeft */
   CHECK(xfsr_spv_flags(m, n) == (XFSR_SPV_OK | XFSR_SPV_GRAPHICS));
   /* a compute shader; words that look like the decoration but come after the first function */
   BEGIN();
   W(OP(15, 4)); W(5); W(4); W(0x6e69616d);
   W(OP(54, 5)); W(2); W(4); W(0); W(3);
   W(OP(71, 4)); W(9); W(11); W(4432);
   CHECK(xfsr_spv_flags(m, n) == XFSR_SPV_OK);
   /* not SPIR-V, cut short, a zero word count, an instruction past the end */
   CHECK(xfsr_spv_flags(NULL, 0) == 0);
   CHECK(xfsr_spv_flags(m, 4) == 0);
   m[0] = 0x03022307;
   CHECK(xfsr_spv_flags(m, n) == 0);
   BEGIN();
   W(OP(15, 0));
   CHECK(xfsr_spv_flags(m, n) == 0);
   BEGIN();
   W(OP(71, 4)); W(9); W(11);
   CHECK(xfsr_spv_flags(m, n) == 0);
   BEGIN();
   CHECK(xfsr_spv_flags(m, n) == XFSR_SPV_OK);
#undef BEGIN
#undef W
   unsigned files = 0;
   if (dir) {
      static const struct { const char *name; unsigned flags; } f[] = {
         { "fsr_prim_vert", XFSR_SPV_OK | XFSR_SPV_GRAPHICS | XFSR_SPV_PRIM_RATE },
         { "fsr_plain_vert", XFSR_SPV_OK | XFSR_SPV_GRAPHICS },
         { "fsr_xfb_geom", XFSR_SPV_OK | XFSR_SPV_GRAPHICS | XFSR_SPV_XFB },
         { "fsr_rate_frag", XFSR_SPV_OK | XFSR_SPV_GRAPHICS },
         { "kernel_vec", XFSR_SPV_OK },
      };
      for (size_t i = 0; i < sizeof(f) / sizeof(f[0]); i++) {
         char p[600];
         snprintf(p, sizeof(p), "%s/%s.spv", dir, f[i].name);
         FILE *fp = fopen(p, "rb");
         if (!fp) {
            fails++;
            printf("FAIL spv: no %s\n", p);
            continue;
         }
         static uint32_t w[1 << 16];
         const size_t nw = fread(w, 4, sizeof(w) / 4, fp);
         fclose(fp);
         const unsigned got = xfsr_spv_flags(w, nw);
         checks++;
         files++;
         if (got != f[i].flags) {
            fails++;
            printf("FAIL spv: %s: flags %u, expected %u\n", f[i].name, got, f[i].flags);
         }
      }
   }
   printf("test_fsr spv: hand-made modules ok, %u of glslang's\n", files);
}

/* ---- create infos ----
 * A builder of a create info in a private arena (every structure and array its own allocation, so a tool that
 * watches the heap sees an access outside), and a serializer that follows every pointer that is not NULL. */
struct arena {
   void *p[256];
   size_t n[256];
   unsigned count;
};

static void *
anew(struct arena *a, const void *src, size_t n)
{
   void *p = malloc(n ? n : 1);
   if (src)
      memcpy(p, src, n);
   else
      memset(p, 0, n);
   a->p[a->count] = p;
   a->n[a->count++] = n;
   return p;
}

/* fill everything the application owned with a pattern, then free it */
static void
apoison(struct arena *a)
{
   for (unsigned i = 0; i < a->count; i++) {
      memset(a->p[i], 0xa5, a->n[i]);
      free(a->p[i]);
   }
   a->count = 0;
}

#define DANGLING ((void *)(uintptr_t)0x1001)   /* a pointer the specification lets the application leave unset */
#define H(type, v) ((type)(uintptr_t)(v))

struct opts {
   uint32_t lib;          /* 0: complete or a link, else the library's subsets */
   bool library;          /* VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR */
   bool link;             /* links libraries, no state of its own */
   bool flags2;           /* the flags in VkPipelineCreateFlags2CreateInfo */
   bool mesh, tess;
   bool discard;          /* rasterizerDiscardEnable */
   bool dyn_rate, dyn_vp, dyn_blend, dyn_vi;
   bool dyn_vp_plain;     /* VIEWPORT and SCISSOR without the counts: the arrays are ignored, the counts are not */
   bool rate_info;        /* a static rate structure chained: rate_w x rate_w, KEEP KEEP */
   uint32_t rate_w;
   bool sample_shading;
   bool feedback;
   bool dangling;         /* every pointer that may be left unset is DANGLING */
   bool inline_spv;       /* the fragment shader as a chained VkShaderModuleCreateInfo */
   VkStructureType extra_top, extra_stage, extra_rs, extra_ms;   /* an unknown structure in that chain */
   bool identifier;       /* a module identifier instead of the fragment shader's module */
   uint32_t samples;
   VkRenderPass render_pass;
};

static const uint32_t inline_code[] = { 0x07230203, 0x00010300, 0, 16, 0, OP(15, 4), 4, 4, 0x6e69616d };

static VkGraphicsPipelineCreateInfo *
build(struct arena *a, const struct opts *o)
{
   VkGraphicsPipelineCreateInfo *ci = anew(a, NULL, sizeof(*ci));
   ci->sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
   VkPipelineCreateFlags2 flags = VK_PIPELINE_CREATE_2_DERIVATIVE_BIT | VK_PIPELINE_CREATE_2_ALLOW_DERIVATIVES_BIT |
                                  VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT |
                                  VK_PIPELINE_CREATE_2_RENDERING_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR;
   if (o->library)
      flags |= VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR | VK_PIPELINE_CREATE_2_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT;
   const void *chain = NULL;
#define CHAIN(var)                                \
   do {                                           \
      (var)->pNext = chain;                       \
      chain = (var);                              \
   } while (0)
   if (o->extra_top) {
      VkBaseInStructure *x = anew(a, NULL, 64);
      x->sType = o->extra_top;
      CHAIN(x);
   }
   if (o->feedback) {
      VkPipelineCreationFeedbackCreateInfo *fb = anew(a, NULL, sizeof(*fb));
      fb->sType = VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO;
      fb->pPipelineCreationFeedback = anew(a, NULL, sizeof(VkPipelineCreationFeedback));
      CHAIN(fb);
   }
   if (o->rate_info) {
      VkPipelineFragmentShadingRateStateCreateInfoKHR *r = anew(a, NULL, sizeof(*r));
      r->sType = VK_STRUCTURE_TYPE_PIPELINE_FRAGMENT_SHADING_RATE_STATE_CREATE_INFO_KHR;
      r->fragmentSize = (VkExtent2D){ o->rate_w, o->rate_w };
      CHAIN(r);
   }
   const uint32_t lib = o->lib;
   const bool complete = !lib && !o->link;
   const bool fo = complete ? !o->discard : (lib & LIB_FO) != 0;
   const bool shaders = complete || (lib & (LIB_PRE | LIB_FS));
   {
      VkPipelineRenderingCreateInfo *r = anew(a, NULL, sizeof(*r));
      r->sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
      r->viewMask = 3;
      r->colorAttachmentCount = 3;
      static const VkFormat fmt[3] = { VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_UNDEFINED, VK_FORMAT_R8G8B8A8_UNORM };
      r->pColorAttachmentFormats = fo || !o->dangling ? anew(a, fmt, sizeof(fmt)) : DANGLING;
      r->depthAttachmentFormat = VK_FORMAT_D32_SFLOAT_S8_UINT;
      r->stencilAttachmentFormat = VK_FORMAT_D32_SFLOAT_S8_UINT;
      CHAIN(r);
   }
   if (lib) {
      VkGraphicsPipelineLibraryCreateInfoEXT *g = anew(a, NULL, sizeof(*g));
      g->sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT;
      g->flags = lib;
      CHAIN(g);
   }
   if (o->link) {
      VkPipelineLibraryCreateInfoKHR *l = anew(a, NULL, sizeof(*l));
      l->sType = VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR;
      l->libraryCount = 3;
      const VkPipeline libs[3] = { H(VkPipeline, 0x7001), H(VkPipeline, 0x7002), H(VkPipeline, 0x7003) };
      l->pLibraries = anew(a, libs, sizeof(libs));
      CHAIN(l);
   }
   {
      VkPipelineRobustnessCreateInfo *r = anew(a, NULL, sizeof(*r));
      r->sType = VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO;
      r->storageBuffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_2;
      r->images = VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_ROBUST_IMAGE_ACCESS_2;
      CHAIN(r);
   }
   if (o->flags2) {
      VkPipelineCreateFlags2CreateInfo *f = anew(a, NULL, sizeof(*f));
      f->sType = VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO;
      f->flags = flags;
      CHAIN(f);
      ci->flags = 0x7fffffff;   /* ignored then */
   } else {
      ci->flags = (VkPipelineCreateFlags)flags;
   }
   ci->pNext = chain;
#undef CHAIN

   if (shaders) {
      VkPipelineShaderStageCreateInfo st[4];
      memset(st, 0, sizeof(st));
      uint32_t n = 0;
      const bool pre = complete || (lib & LIB_PRE), fs = complete ? !o->discard : (lib & LIB_FS) != 0;
      if (pre) {
         st[n].stage = o->mesh ? VK_SHADER_STAGE_MESH_BIT_EXT : VK_SHADER_STAGE_VERTEX_BIT;
         st[n++].module = H(VkShaderModule, 0x100);
         if (o->tess) {
            st[n].stage = VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;
            st[n++].module = H(VkShaderModule, 0x200);
            st[n].stage = VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
            st[n++].module = H(VkShaderModule, 0x300);
         }
      }
      if (fs) {
         st[n].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
         st[n++].module = o->inline_spv || o->identifier ? VK_NULL_HANDLE : H(VkShaderModule, 0x400);
      }
      for (uint32_t i = 0; i < n; i++) {
         st[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
         st[i].flags = VK_PIPELINE_SHADER_STAGE_CREATE_ALLOW_VARYING_SUBGROUP_SIZE_BIT;
         st[i].pName = anew(a, i ? "main" : "entry_point_0", i ? 5 : 14);
         VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *rs = anew(a, NULL, sizeof(*rs));
         rs->sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO;
         rs->requiredSubgroupSize = 16 << i;
         st[i].pNext = rs;
         if (i == 0) {
            VkSpecializationInfo *sp = anew(a, NULL, sizeof(*sp));
            const VkSpecializationMapEntry me[2] = { { 7, 0, 4 }, { 9, 4, 4 } };
            const uint32_t data[2] = { 0x11223344, 0x55667788 };
            sp->mapEntryCount = 2;
            sp->pMapEntries = anew(a, me, sizeof(me));
            sp->dataSize = sizeof(data);
            sp->pData = anew(a, data, sizeof(data));
            st[i].pSpecializationInfo = sp;
         }
         if (st[i].stage == VK_SHADER_STAGE_FRAGMENT_BIT && o->inline_spv) {
            VkShaderModuleCreateInfo *mi = anew(a, NULL, sizeof(*mi));
            mi->sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
            mi->codeSize = sizeof(inline_code);
            mi->pCode = anew(a, inline_code, sizeof(inline_code));
            mi->pNext = st[i].pNext;
            st[i].pNext = mi;
         }
         if (st[i].stage == VK_SHADER_STAGE_FRAGMENT_BIT && o->identifier) {
            VkPipelineShaderStageModuleIdentifierCreateInfoEXT *id = anew(a, NULL, sizeof(*id));
            id->sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT;
            id->identifierSize = 16;
            id->pIdentifier = anew(a, NULL, 16);
            id->pNext = st[i].pNext;
            st[i].pNext = id;
         }
         if (i == 0 && o->extra_stage) {
            VkBaseInStructure *x = anew(a, NULL, 64);
            x->sType = o->extra_stage;
            x->pNext = st[i].pNext;
            st[i].pNext = x;
         }
      }
      ci->stageCount = n;
      ci->pStages = anew(a, st, n * sizeof(st[0]));
   } else if (o->dangling) {
      ci->stageCount = 3;   /* ignored without shader state (newer specifications want 0 there) */
      ci->pStages = DANGLING;
   }

   const bool vi = (complete || (lib & LIB_VI)) && !o->mesh;   /* ignored with a mesh shader */
   if (vi && !o->dyn_vi) {
      VkPipelineVertexInputStateCreateInfo *v = anew(a, NULL, sizeof(*v));
      v->sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
      const VkVertexInputBindingDescription b[2] = { { 0, 16, VK_VERTEX_INPUT_RATE_VERTEX },
                                                     { 3, 24, VK_VERTEX_INPUT_RATE_INSTANCE } };
      const VkVertexInputAttributeDescription at[3] = { { 0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0 },
                                                        { 1, 0, VK_FORMAT_R8G8B8A8_UNORM, 12 },
                                                        { 5, 3, VK_FORMAT_R32G32B32A32_SFLOAT, 0 } };
      v->vertexBindingDescriptionCount = 2;
      v->pVertexBindingDescriptions = anew(a, b, sizeof(b));
      v->vertexAttributeDescriptionCount = 3;
      v->pVertexAttributeDescriptions = anew(a, at, sizeof(at));
      VkPipelineVertexInputDivisorStateCreateInfo *d = anew(a, NULL, sizeof(*d));
      d->sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO;
      const VkVertexInputBindingDivisorDescription dd[1] = { { 3, 4 } };
      d->vertexBindingDivisorCount = 1;
      d->pVertexBindingDivisors = anew(a, dd, sizeof(dd));
      v->pNext = d;
      ci->pVertexInputState = v;
   } else if (o->dangling) {
      ci->pVertexInputState = DANGLING;   /* a mesh shader, dynamic vertex input, or no vertex input state */
   }
   if (vi || (lib & LIB_VI) || !o->dangling) {
      VkPipelineInputAssemblyStateCreateInfo *ia = anew(a, NULL, sizeof(*ia));
      ia->sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
      ia->topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
      ia->primitiveRestartEnable = VK_TRUE;
      ci->pInputAssemblyState = ia;
   }
   const bool pre = complete || (lib & LIB_PRE);
   if (pre || !o->dangling) {
      VkPipelineTessellationStateCreateInfo *ts = anew(a, NULL, sizeof(*ts));
      ts->sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO;
      ts->patchControlPoints = 3;
      VkPipelineTessellationDomainOriginStateCreateInfo *dom = anew(a, NULL, sizeof(*dom));
      dom->sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_DOMAIN_ORIGIN_STATE_CREATE_INFO;
      dom->domainOrigin = VK_TESSELLATION_DOMAIN_ORIGIN_LOWER_LEFT;
      ts->pNext = dom;
      ci->pTessellationState = ts;

      VkPipelineViewportStateCreateInfo *vp = anew(a, NULL, sizeof(*vp));
      vp->sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
      if (o->dyn_vp || o->dyn_vp_plain) {
         vp->viewportCount = o->dyn_vp ? 0 : 2;
         vp->scissorCount = o->dyn_vp ? 0 : 2;
         vp->pViewports = o->dangling ? DANGLING : NULL;
         vp->pScissors = o->dangling ? DANGLING : NULL;
      } else {
         const VkViewport v[2] = { { 0, 0, 640, 480, 0, 1 }, { 1, 2, 3, 4, 0.25f, 0.75f } };
         const VkRect2D sc[2] = { { { 0, 0 }, { 640, 480 } }, { { 1, 2 }, { 3, 4 } } };
         vp->viewportCount = 2;
         vp->pViewports = anew(a, v, sizeof(v));
         vp->scissorCount = 2;
         vp->pScissors = anew(a, sc, sizeof(sc));
      }
      VkPipelineViewportDepthClipControlCreateInfoEXT *dc = anew(a, NULL, sizeof(*dc));
      dc->sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT;
      dc->negativeOneToOne = VK_TRUE;
      vp->pNext = dc;
      ci->pViewportState = vp;

      VkPipelineRasterizationStateCreateInfo *rs = anew(a, NULL, sizeof(*rs));
      rs->sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
      rs->rasterizerDiscardEnable = o->discard;
      rs->polygonMode = VK_POLYGON_MODE_LINE;
      rs->cullMode = VK_CULL_MODE_BACK_BIT;
      rs->depthBiasEnable = VK_TRUE;
      rs->depthBiasConstantFactor = 1.5f;
      rs->lineWidth = 1.0f;
      const void *rc = NULL;
      VkPipelineRasterizationDepthClipStateCreateInfoEXT *c1 = anew(a, NULL, sizeof(*c1));
      c1->sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT;
      c1->depthClipEnable = VK_TRUE;
      c1->pNext = rc;
      rc = c1;
      VkPipelineRasterizationStateStreamCreateInfoEXT *c2 = anew(a, NULL, sizeof(*c2));
      c2->sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_STREAM_CREATE_INFO_EXT;
      c2->rasterizationStream = 1;
      c2->pNext = rc;
      rc = c2;
      VkPipelineRasterizationLineStateCreateInfo *c3 = anew(a, NULL, sizeof(*c3));
      c3->sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO;
      c3->lineRasterizationMode = VK_LINE_RASTERIZATION_MODE_RECTANGULAR_SMOOTH;
      c3->pNext = rc;
      rc = c3;
      VkPipelineRasterizationConservativeStateCreateInfoEXT *c4 = anew(a, NULL, sizeof(*c4));
      c4->sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_CONSERVATIVE_STATE_CREATE_INFO_EXT;
      c4->conservativeRasterizationMode = VK_CONSERVATIVE_RASTERIZATION_MODE_OVERESTIMATE_EXT;
      c4->pNext = rc;
      rc = c4;
      VkDepthBiasRepresentationInfoEXT *c5 = anew(a, NULL, sizeof(*c5));
      c5->sType = VK_STRUCTURE_TYPE_DEPTH_BIAS_REPRESENTATION_INFO_EXT;
      c5->depthBiasRepresentation = VK_DEPTH_BIAS_REPRESENTATION_FLOAT_EXT;
      c5->pNext = rc;
      rc = c5;
      VkPipelineRasterizationProvokingVertexStateCreateInfoEXT *c6 = anew(a, NULL, sizeof(*c6));
      c6->sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT;
      c6->provokingVertexMode = VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT;
      c6->pNext = rc;
      rc = c6;
      if (o->extra_rs) {
         VkBaseInStructure *x = anew(a, NULL, 64);
         x->sType = o->extra_rs;
         x->pNext = rc;
         rc = x;
      }
      rs->pNext = rc;
      ci->pRasterizationState = rs;
   } else {
      ci->pTessellationState = DANGLING;
      ci->pViewportState = DANGLING;
      ci->pRasterizationState = DANGLING;
   }
   const bool fsst = complete ? !o->discard : (lib & LIB_FS) != 0;
   if (pre || fsst || fo || !o->dangling) {
      VkPipelineMultisampleStateCreateInfo *ms = anew(a, NULL, sizeof(*ms));
      ms->sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
      ms->rasterizationSamples = o->samples ? o->samples : VK_SAMPLE_COUNT_4_BIT;
      ms->sampleShadingEnable = o->sample_shading;
      ms->minSampleShading = 0.5f;
      const VkSampleMask mask[2] = { 0x0000000f, 0xfedcba98 };
      ms->pSampleMask = anew(a, mask, ms->rasterizationSamples == VK_SAMPLE_COUNT_64_BIT ? 8 : 4);
      if (o->extra_ms) {
         VkBaseInStructure *x = anew(a, NULL, 64);
         x->sType = o->extra_ms;
         ms->pNext = x;
      }
      ci->pMultisampleState = ms;
   } else {
      ci->pMultisampleState = DANGLING;
   }
   if (fsst || !o->dangling) {
      VkPipelineDepthStencilStateCreateInfo *ds = anew(a, NULL, sizeof(*ds));
      ds->sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
      ds->depthTestEnable = VK_TRUE;
      ds->depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
      ds->front.compareMask = 0xff;
      ds->maxDepthBounds = 1.0f;
      ci->pDepthStencilState = ds;
   } else {
      ci->pDepthStencilState = DANGLING;
   }
   if (fo || !o->dangling) {
      VkPipelineColorBlendStateCreateInfo *cb = anew(a, NULL, sizeof(*cb));
      cb->sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
      cb->logicOp = VK_LOGIC_OP_COPY;
      cb->attachmentCount = 3;
      cb->blendConstants[2] = 0.5f;
      if (o->dyn_blend && o->dangling) {
         cb->pAttachments = DANGLING;
      } else {
         VkPipelineColorBlendAttachmentState at[3];
         memset(at, 0, sizeof(at));
         at[0].colorWriteMask = 0xf;
         at[2].blendEnable = VK_TRUE;
         at[2].srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
         cb->pAttachments = anew(a, at, sizeof(at));
      }
      ci->pColorBlendState = cb;
   } else {
      ci->pColorBlendState = DANGLING;
   }
   {
      VkDynamicState st[16];
      uint32_t n = 0;
      if (o->dyn_vp) {
         st[n++] = VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT;
         st[n++] = VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT;
      }
      if (o->dyn_vp_plain) {
         st[n++] = VK_DYNAMIC_STATE_VIEWPORT;
         st[n++] = VK_DYNAMIC_STATE_SCISSOR;
      }
      st[n++] = VK_DYNAMIC_STATE_BLEND_CONSTANTS;
      if (o->dyn_rate)
         st[n++] = VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR;
      st[n++] = VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY;
      if (o->dyn_blend) {
         st[n++] = VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT;
         st[n++] = VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT;
         st[n++] = VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT;
      }
      if (o->dyn_vi)
         st[n++] = VK_DYNAMIC_STATE_VERTEX_INPUT_EXT;
      VkPipelineDynamicStateCreateInfo *dy = anew(a, NULL, sizeof(*dy));
      dy->sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
      dy->dynamicStateCount = n;
      dy->pDynamicStates = anew(a, st, n * sizeof(st[0]));
      ci->pDynamicState = dy;
   }
   ci->layout = H(VkPipelineLayout, 0x5001);
   ci->renderPass = o->render_pass;
   if (o->link && o->dangling)
      ci->renderPass = H(VkRenderPass, 0x1001);   /* ignored in a pipeline without state of its own */
   ci->subpass = ci->renderPass ? 2 : 0;
   ci->basePipelineHandle = H(VkPipeline, 0x6001);
   ci->basePipelineIndex = 5;
   return ci;
}

/* ---- the serializer: every field but the pointers, then what the pointers that are not NULL point to ---- */
struct buf {
   uint8_t *p;
   size_t n, cap;
};

static void
put(struct buf *b, const void *d, size_t n)
{
   if (b->n + n > b->cap) {
      b->cap = (b->n + n) * 2 + 256;
      b->p = realloc(b->p, b->cap);
   }
   memcpy(b->p + b->n, d, n);
   b->n += n;
}
#define PUT(b, x) put(b, &(x), sizeof(x))
#define TAG(b, s) put(b, s, sizeof(s))

static void
ser_chain(struct buf *b, const void *chain)
{
   for (const VkBaseInStructure *s = chain; s; s = s->pNext) {
      PUT(b, s->sType);
      switch ((int)s->sType) {
      case VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO: {
         const VkPipelineRenderingCreateInfo *r = (const void *)s;
         PUT(b, r->viewMask); PUT(b, r->colorAttachmentCount);
         if (r->pColorAttachmentFormats)
            put(b, r->pColorAttachmentFormats, r->colorAttachmentCount * sizeof(VkFormat));
         PUT(b, r->depthAttachmentFormat); PUT(b, r->stencilAttachmentFormat);
         break;
      }
      case VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO:
         PUT(b, ((const VkPipelineCreateFlags2CreateInfo *)s)->flags);
         break;
      case VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT:
         PUT(b, ((const VkGraphicsPipelineLibraryCreateInfoEXT *)s)->flags);
         break;
      case VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR: {
         const VkPipelineLibraryCreateInfoKHR *l = (const void *)s;
         PUT(b, l->libraryCount);
         put(b, l->pLibraries, l->libraryCount * sizeof(VkPipeline));
         break;
      }
      case VK_STRUCTURE_TYPE_PIPELINE_FRAGMENT_SHADING_RATE_STATE_CREATE_INFO_KHR: {
         const VkPipelineFragmentShadingRateStateCreateInfoKHR *r = (const void *)s;
         PUT(b, r->fragmentSize); PUT(b, r->combinerOps);
         break;
      }
      case VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO: {
         const VkPipelineRobustnessCreateInfo *r = (const void *)s;
         PUT(b, r->storageBuffers); PUT(b, r->uniformBuffers); PUT(b, r->vertexInputs); PUT(b, r->images);
         break;
      }
      case VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO:
         PUT(b, ((const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *)s)->requiredSubgroupSize);
         break;
      case VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO: {
         const VkPipelineVertexInputDivisorStateCreateInfo *d = (const void *)s;
         PUT(b, d->vertexBindingDivisorCount);
         put(b, d->pVertexBindingDivisors, d->vertexBindingDivisorCount * sizeof(*d->pVertexBindingDivisors));
         break;
      }
      case VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_DOMAIN_ORIGIN_STATE_CREATE_INFO:
         PUT(b, ((const VkPipelineTessellationDomainOriginStateCreateInfo *)s)->domainOrigin);
         break;
      case VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT:
         PUT(b, ((const VkPipelineViewportDepthClipControlCreateInfoEXT *)s)->negativeOneToOne);
         break;
      case VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT:
         PUT(b, ((const VkPipelineRasterizationDepthClipStateCreateInfoEXT *)s)->depthClipEnable);
         break;
      case VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_STREAM_CREATE_INFO_EXT:
         PUT(b, ((const VkPipelineRasterizationStateStreamCreateInfoEXT *)s)->rasterizationStream);
         break;
      case VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO: {
         const VkPipelineRasterizationLineStateCreateInfo *l = (const void *)s;
         PUT(b, l->lineRasterizationMode); PUT(b, l->stippledLineEnable); PUT(b, l->lineStippleFactor);
         PUT(b, l->lineStipplePattern);
         break;
      }
      case VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_CONSERVATIVE_STATE_CREATE_INFO_EXT: {
         const VkPipelineRasterizationConservativeStateCreateInfoEXT *c = (const void *)s;
         PUT(b, c->conservativeRasterizationMode); PUT(b, c->extraPrimitiveOverestimationSize);
         break;
      }
      case VK_STRUCTURE_TYPE_DEPTH_BIAS_REPRESENTATION_INFO_EXT: {
         const VkDepthBiasRepresentationInfoEXT *d = (const void *)s;
         PUT(b, d->depthBiasRepresentation); PUT(b, d->depthBiasExact);
         break;
      }
      case VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT:
         PUT(b, ((const VkPipelineRasterizationProvokingVertexStateCreateInfoEXT *)s)->provokingVertexMode);
         break;
      default:
         fails++;
         printf("FAIL save: the serializer met structure %d\n", (int)s->sType);
         return;
      }
   }
   TAG(b, "end");
}

static void
ser(struct buf *b, const VkGraphicsPipelineCreateInfo *ci)
{
   b->n = 0;
   ser_chain(b, ci->pNext);
   PUT(b, ci->flags); PUT(b, ci->stageCount);
   for (uint32_t i = 0; ci->pStages && i < ci->stageCount; i++) {
      const VkPipelineShaderStageCreateInfo *s = &ci->pStages[i];
      ser_chain(b, s->pNext);
      PUT(b, s->flags); PUT(b, s->stage); PUT(b, s->module);
      put(b, s->pName, strlen(s->pName) + 1);
      if (s->pSpecializationInfo) {
         const VkSpecializationInfo *sp = s->pSpecializationInfo;
         PUT(b, sp->mapEntryCount);
         put(b, sp->pMapEntries, sp->mapEntryCount * sizeof(*sp->pMapEntries));
         PUT(b, sp->dataSize);
         put(b, sp->pData, sp->dataSize);
      }
   }
   if (ci->pVertexInputState) {
      const VkPipelineVertexInputStateCreateInfo *v = ci->pVertexInputState;
      TAG(b, "vi");
      ser_chain(b, v->pNext);
      PUT(b, v->flags); PUT(b, v->vertexBindingDescriptionCount);
      put(b, v->pVertexBindingDescriptions, v->vertexBindingDescriptionCount * sizeof(*v->pVertexBindingDescriptions));
      PUT(b, v->vertexAttributeDescriptionCount);
      put(b, v->pVertexAttributeDescriptions,
          v->vertexAttributeDescriptionCount * sizeof(*v->pVertexAttributeDescriptions));
   }
   if (ci->pInputAssemblyState) {
      TAG(b, "ia");
      PUT(b, ci->pInputAssemblyState->flags); PUT(b, ci->pInputAssemblyState->topology);
      PUT(b, ci->pInputAssemblyState->primitiveRestartEnable);
   }
   if (ci->pTessellationState) {
      TAG(b, "ts");
      ser_chain(b, ci->pTessellationState->pNext);
      PUT(b, ci->pTessellationState->flags); PUT(b, ci->pTessellationState->patchControlPoints);
   }
   if (ci->pViewportState) {
      const VkPipelineViewportStateCreateInfo *v = ci->pViewportState;
      TAG(b, "vp");
      ser_chain(b, v->pNext);
      PUT(b, v->flags); PUT(b, v->viewportCount); PUT(b, v->scissorCount);
      if (v->pViewports)
         put(b, v->pViewports, v->viewportCount * sizeof(VkViewport));
      if (v->pScissors)
         put(b, v->pScissors, v->scissorCount * sizeof(VkRect2D));
   }
   if (ci->pRasterizationState) {
      const VkPipelineRasterizationStateCreateInfo *r = ci->pRasterizationState;
      TAG(b, "rs");
      ser_chain(b, r->pNext);
      put(b, &r->flags, sizeof(*r) - offsetof(VkPipelineRasterizationStateCreateInfo, flags));
   }
   if (ci->pMultisampleState) {
      const VkPipelineMultisampleStateCreateInfo *m = ci->pMultisampleState;
      TAG(b, "ms");
      ser_chain(b, m->pNext);
      PUT(b, m->flags); PUT(b, m->rasterizationSamples); PUT(b, m->sampleShadingEnable); PUT(b, m->minSampleShading);
      if (m->pSampleMask)
         put(b, m->pSampleMask, m->rasterizationSamples == VK_SAMPLE_COUNT_64_BIT ? 8 : 4);
      PUT(b, m->alphaToCoverageEnable); PUT(b, m->alphaToOneEnable);
   }
   if (ci->pDepthStencilState) {
      const VkPipelineDepthStencilStateCreateInfo *d = ci->pDepthStencilState;
      TAG(b, "ds");
      put(b, &d->flags, sizeof(*d) - offsetof(VkPipelineDepthStencilStateCreateInfo, flags));
   }
   if (ci->pColorBlendState) {
      const VkPipelineColorBlendStateCreateInfo *c = ci->pColorBlendState;
      TAG(b, "cb");
      PUT(b, c->flags); PUT(b, c->logicOpEnable); PUT(b, c->logicOp); PUT(b, c->attachmentCount);
      if (c->pAttachments)
         put(b, c->pAttachments, c->attachmentCount * sizeof(*c->pAttachments));
      PUT(b, c->blendConstants);
   }
   if (ci->pDynamicState) {
      TAG(b, "dy");
      PUT(b, ci->pDynamicState->flags); PUT(b, ci->pDynamicState->dynamicStateCount);
      put(b, ci->pDynamicState->pDynamicStates, ci->pDynamicState->dynamicStateCount * sizeof(VkDynamicState));
   }
   PUT(b, ci->layout); PUT(b, ci->renderPass); PUT(b, ci->subpass); PUT(b, ci->basePipelineHandle);
   PUT(b, ci->basePipelineIndex);
}

/* the shader code a stage has, for the copy: a module handle stands for a module (its low bits are what
 * xfsr_spv_flags said, 0x800: one the layer does not have), a chained VkShaderModuleCreateInfo is scanned */
static int code_refs, code_gets;
static void *
code_get(void *user, const VkPipelineShaderStageCreateInfo *st, unsigned *flags)
{
   (void)user;
   code_gets++;
   if (st->module != VK_NULL_HANDLE) {
      const uintptr_t h = (uintptr_t)st->module;
      if (h & 0x800)
         return NULL;
      *flags = (h & 0xf) ? (unsigned)(h & 0xf) : XFSR_SPV_OK | XFSR_SPV_GRAPHICS;
      code_refs++;
      return (void *)h;
   }
   for (const VkBaseInStructure *s = st->pNext; s; s = s->pNext)
      if (s->sType == VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO) {
         const VkShaderModuleCreateInfo *m = (const void *)s;
         *flags = xfsr_spv_flags(m->pCode, m->codeSize / 4);
         code_refs++;
         return (void *)(uintptr_t)0xc0de;
      }
   return NULL;
}

static void
code_put(void *user, void *code)
{
   (void)user;
   (void)code;
   code_refs--;
}

static const struct xfsr_code_ops code_ops = { code_get, code_put, NULL };

/* the twin of a create info as the copy has to be: what the copy leaves out is taken out */
static void
expect(VkGraphicsPipelineCreateInfo *ci, const struct opts *o, const struct xfsr_info *in)
{
   /* the creation feedback is unlinked (always the first or second of the chain here) */
   for (VkBaseOutStructure *s = (VkBaseOutStructure *)ci, *prev = NULL; s; prev = s, s = s->pNext)
      if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO && prev)
         prev->pNext = s->pNext;
   for (VkBaseOutStructure *s = (VkBaseOutStructure *)ci->pNext; s; s = s->pNext) {
      if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO)
         ((VkPipelineCreateFlags2CreateInfo *)s)->flags &= ~(VkPipelineCreateFlags2)VK_PIPELINE_CREATE_2_DERIVATIVE_BIT;
      if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO && !(in->lib & LIB_FO)) {
         ((VkPipelineRenderingCreateInfo *)s)->colorAttachmentCount = 0;
         ((VkPipelineRenderingCreateInfo *)s)->pColorAttachmentFormats = NULL;
      }
   }
   ci->flags &= ~(VkPipelineCreateFlags)VK_PIPELINE_CREATE_DERIVATIVE_BIT;
   ci->basePipelineHandle = VK_NULL_HANDLE;
   ci->basePipelineIndex = -1;
   if (!(in->lib & (LIB_PRE | LIB_FS))) {
      ci->stageCount = 0;
      ci->pStages = NULL;
   }
   for (uint32_t i = 0; ci->pStages && i < ci->stageCount; i++) {
      VkPipelineShaderStageCreateInfo *s = (VkPipelineShaderStageCreateInfo *)&ci->pStages[i];
      s->module = VK_NULL_HANDLE;
      while (s->pNext && ((const VkBaseInStructure *)s->pNext)->sType == VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO)
         s->pNext = ((const VkBaseInStructure *)s->pNext)->pNext;
   }
   if (!(in->lib & LIB_VI) || o->mesh || o->dyn_vi)
      ci->pVertexInputState = NULL;
   if (!(in->lib & LIB_VI))
      ci->pInputAssemblyState = NULL;
   if (!(in->lib & LIB_PRE) || !o->tess)
      ci->pTessellationState = NULL;
   if (!(in->lib & LIB_PRE)) {
      ci->pViewportState = NULL;
      ci->pRasterizationState = NULL;
   } else if (o->dyn_vp || o->dyn_vp_plain) {
      ((VkPipelineViewportStateCreateInfo *)ci->pViewportState)->pViewports = NULL;
      ((VkPipelineViewportStateCreateInfo *)ci->pViewportState)->pScissors = NULL;
   }
   if (!(in->lib & (LIB_PRE | LIB_FS | LIB_FO)))
      ci->pMultisampleState = NULL;
   if (!(in->lib & LIB_FS))
      ci->pDepthStencilState = NULL;
   if (!(in->lib & LIB_FO))
      ci->pColorBlendState = NULL;
   else if (o->dyn_blend)
      ((VkPipelineColorBlendStateCreateInfo *)ci->pColorBlendState)->pAttachments = NULL;
   if (!(in->lib & (LIB_PRE | LIB_FS | LIB_FO))) {
      ci->renderPass = VK_NULL_HANDLE;
      ci->subpass = 0;
   }
}

/* save one create info: the copy has to equal what is expected of it after the application's memory is gone */
static struct xfsr_saved *
save_case(const char *name, const struct opts *o, enum xfsr_reason want)
{
   struct arena a = { .count = 0 }, e = { .count = 0 };
   VkGraphicsPipelineCreateInfo *ci = build(&a, o);
   struct xfsr_info in;
   xfsr_classify(ci, &in);
   const int refs0 = code_refs;
   enum xfsr_reason why = XFSR_R_N;
   struct xfsr_saved *s = xfsr_save(ci, &in, &code_ops, &why);
   apoison(&a);
   checks++;
   if (why != want || (s != NULL) != (want == XFSR_OK)) {
      fails++;
      printf("FAIL save %s: reason \"%s\", expected \"%s\"\n", name, xfsr_reason_name(why), xfsr_reason_name(want));
   }
   if (!s) {
      checks++;
      if (code_refs != refs0) {
         fails++;
         printf("FAIL save %s: %d shader codes not given back after the failure\n", name, code_refs - refs0);
      }
      return NULL;
   }
   /* the twin, built without any dangling pointer so that it can be edited and read */
   struct opts oe = *o;
   oe.dangling = false;
   VkGraphicsPipelineCreateInfo *ce = build(&e, &oe);
   if (o->link && o->dangling)
      ce->renderPass = H(VkRenderPass, 0x1001);
   expect(ce, o, &in);
   struct buf b1 = { 0 }, b2 = { 0 };
   ser(&b1, &s->ci);
   ser(&b2, ce);
   checks++;
   if (b1.n != b2.n || memcmp(b1.p, b2.p, b1.n)) {
      fails++;
      size_t d = 0;
      while (d < b1.n && d < b2.n && b1.p[d] == b2.p[d])
         d++;
      printf("FAIL save %s: the copy differs from the create info (%zu and %zu bytes, first at %zu)\n", name, b1.n,
             b2.n, d);
   }
   free(b1.p);
   free(b2.p);
   apoison(&e);
   return s;
}

static void
test_classify_and_save(void)
{
   struct arena a = { .count = 0 };
   struct xfsr_info in;
   /* a complete pipeline as vkd3d-proton creates it */
   struct opts o = { .dyn_rate = true, .dyn_vp = true, .flags2 = true };
   VkGraphicsPipelineCreateInfo *ci = build(&a, &o);
   xfsr_classify(ci, &in);
   CHECK(in.lib == (LIB_VI | LIB_PRE | LIB_FS | LIB_FO));
   CHECK(in.rate && in.dyn_rate && !in.libs && !in.binary && !in.rate_info && !in.feedback);
   CHECK(in.flags & VK_PIPELINE_CREATE_2_RENDERING_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR);
   CHECK(in.stages == (VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT));
   CHECK((in.dyn & (XFSR_DYN_RATE | XFSR_DYN_VIEWPORT | XFSR_DYN_SCISSOR)) ==
         (XFSR_DYN_RATE | XFSR_DYN_VIEWPORT | XFSR_DYN_SCISSOR));
   CHECK(xfsr_check(ci, &in) == XFSR_OK);
   /* its fixed variant's dynamic states: the same without the rate, in the same order */
   VkPipelineDynamicStateCreateInfo dy;
   VkDynamicState *mem = NULL;
   CHECK(xfsr_dyn_fixed(ci->pDynamicState, &dy, &mem));
   CHECK(dy.dynamicStateCount == ci->pDynamicState->dynamicStateCount - 1 && dy.sType == ci->pDynamicState->sType);
   for (uint32_t i = 0, k = 0; i < ci->pDynamicState->dynamicStateCount; i++)
      if (ci->pDynamicState->pDynamicStates[i] != VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR)
         CHECK(dy.pDynamicStates[k++] == ci->pDynamicState->pDynamicStates[i]);
   for (uint32_t i = 0; i < dy.dynamicStateCount; i++)
      CHECK(dy.pDynamicStates[i] != VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR);
   free(mem);
   const VkDynamicState only[2] = { VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR,
                                    VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR };
   const VkPipelineDynamicStateCreateInfo two = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2,
                                                  only };
   CHECK(xfsr_dyn_fixed(&two, &dy, &mem) && dy.dynamicStateCount == 0);
   free(mem);
   apoison(&a);

   /* without the dynamic state; with the old flags field; statically discarded rasterization; a mesh shader */
   o = (struct opts){ .dyn_vp = true };
   ci = build(&a, &o);
   xfsr_classify(ci, &in);
   CHECK(in.rate && !in.dyn_rate && in.lib == (LIB_VI | LIB_PRE | LIB_FS | LIB_FO));
   CHECK(in.flags & VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT);
   apoison(&a);
   o = (struct opts){ .dyn_rate = true, .discard = true };
   ci = build(&a, &o);
   xfsr_classify(ci, &in);
   CHECK(in.lib == (LIB_VI | LIB_PRE) && in.rate && in.dyn_rate);
   apoison(&a);
   o = (struct opts){ .dyn_rate = true, .mesh = true };
   ci = build(&a, &o);
   xfsr_classify(ci, &in);
   CHECK(in.lib == (LIB_PRE | LIB_FS | LIB_FO) && (in.stages & VK_SHADER_STAGE_MESH_BIT_EXT));
   apoison(&a);
   /* libraries: the subsets are the structure's; a library of vertex input or fragment output state has no rate */
   o = (struct opts){ .lib = LIB_PRE | LIB_FS, .library = true, .dyn_rate = true, .flags2 = true };
   ci = build(&a, &o);
   xfsr_classify(ci, &in);
   CHECK(in.lib == (LIB_PRE | LIB_FS) && in.rate && in.dyn_rate && (in.flags & VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR));
   apoison(&a);
   o = (struct opts){ .lib = LIB_FO, .library = true, .dyn_rate = true, .dangling = true };
   ci = build(&a, &o);
   xfsr_classify(ci, &in);
   CHECK(in.lib == LIB_FO && !in.rate && !in.dyn_rate && in.stages == 0);
   apoison(&a);
   o = (struct opts){ .lib = LIB_VI, .library = true, .dyn_rate = true, .dangling = true };
   ci = build(&a, &o);
   xfsr_classify(ci, &in);
   CHECK(in.lib == LIB_VI && !in.rate && !in.dyn_rate);
   apoison(&a);
   /* a link: no state of its own, whatever its dynamic state list says */
   o = (struct opts){ .link = true, .dyn_rate = true, .dangling = true, .flags2 = true };
   ci = build(&a, &o);
   xfsr_classify(ci, &in);
   CHECK(in.lib == 0 && !in.rate && !in.dyn_rate && in.libs && in.libs->libraryCount == 3 && in.stages == 0);
   CHECK(xfsr_check(ci, &in) == XFSR_OK);   /* its render pass handle is not looked at */
   apoison(&a);

   /* the reasons that need no copy */
   o = (struct opts){ .dyn_rate = true, .render_pass = H(VkRenderPass, 0x9001) };
   ci = build(&a, &o);
   xfsr_classify(ci, &in);
   CHECK(xfsr_check(ci, &in) == XFSR_R_RENDER_PASS);
   apoison(&a);
   o = (struct opts){ .dyn_rate = true, .rate_info = true, .rate_w = 2 };
   ci = build(&a, &o);
   xfsr_classify(ci, &in);
   CHECK(in.rate_info && xfsr_check(ci, &in) == XFSR_R_STATIC_RATE);
   apoison(&a);
   o = (struct opts){ .dyn_rate = true, .rate_info = true, .rate_w = 1 };
   ci = build(&a, &o);
   xfsr_classify(ci, &in);
   CHECK(xfsr_check(ci, &in) == XFSR_OK);
   apoison(&a);
   o = (struct opts){ .dyn_rate = true, .sample_shading = true };
   ci = build(&a, &o);
   xfsr_classify(ci, &in);
   CHECK(xfsr_check(ci, &in) == XFSR_R_SAMPLE_SHADING);
   apoison(&a);
   o = (struct opts){ .dyn_rate = true, .flags2 = true };
   ci = build(&a, &o);
   for (VkBaseOutStructure *s = (VkBaseOutStructure *)ci->pNext; s; s = s->pNext)
      if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO)
         ((VkPipelineCreateFlags2CreateInfo *)s)->flags |= VK_PIPELINE_CREATE_2_INDIRECT_BINDABLE_BIT_EXT;
   xfsr_classify(ci, &in);
   CHECK(xfsr_check(ci, &in) == XFSR_R_INDIRECT);
   for (VkBaseOutStructure *s = (VkBaseOutStructure *)ci->pNext; s; s = s->pNext)
      if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO)
         ((VkPipelineCreateFlags2CreateInfo *)s)->flags = VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT;
   xfsr_classify(ci, &in);
   CHECK(xfsr_check(ci, &in) == XFSR_R_HEAP);   /* whatever its stages and its layout are */
   for (VkBaseOutStructure *s = (VkBaseOutStructure *)ci->pNext; s; s = s->pNext)
      if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO)
         ((VkPipelineCreateFlags2CreateInfo *)s)->flags = VK_PIPELINE_CREATE_2_CAPTURE_DATA_BIT_KHR;
   xfsr_classify(ci, &in);
   CHECK(xfsr_check(ci, &in) == XFSR_R_BINARY);
   VkPipelineBinaryInfoKHR bin = { VK_STRUCTURE_TYPE_PIPELINE_BINARY_INFO_KHR, ci->pNext, 2, NULL };
   ci->pNext = &bin;
   ci->flags = 0;
   xfsr_classify(ci, &in);
   CHECK(in.binary && xfsr_check(ci, &in) == XFSR_R_BINARY);
   apoison(&a);

   /* the copy */
   static const struct {
      const char *name;
      struct opts o;
      enum xfsr_reason want;
   } cases[] = {
      { "complete, as vkd3d-proton", { .dyn_rate = true, .dyn_vp = true, .flags2 = true, .feedback = true }, XFSR_OK },
      { "complete, old flags, static viewports", { .dyn_rate = true }, XFSR_OK },
      { "complete, tessellation", { .dyn_rate = true, .tess = true, .dyn_vp = true }, XFSR_OK },
      { "complete, 64 samples", { .dyn_rate = true, .samples = VK_SAMPLE_COUNT_64_BIT }, XFSR_OK },
      { "complete, static 1x1 rate chained", { .dyn_rate = true, .rate_info = true, .rate_w = 1 }, XFSR_OK },
      { "complete, inline SPIR-V", { .dyn_rate = true, .inline_spv = true, .flags2 = true }, XFSR_OK },
      { "complete, pointers left unset",
        { .dyn_rate = true, .dyn_vp = true, .dyn_blend = true, .dangling = true, .flags2 = true }, XFSR_OK },
      { "mesh shader, vertex input left unset", { .dyn_rate = true, .mesh = true, .dangling = true }, XFSR_OK },
      { "dynamic viewports without the counts, arrays left unset",
        { .dyn_rate = true, .dyn_vp_plain = true, .dangling = true }, XFSR_OK },
      { "library with vertex input state and a mesh shader, vertex input left unset",
        { .lib = LIB_VI | LIB_PRE | LIB_FS, .library = true, .dyn_rate = true, .mesh = true, .dangling = true },
        XFSR_OK },
      { "dynamic vertex input, left unset", { .dyn_rate = true, .dyn_vi = true, .dangling = true }, XFSR_OK },
      { "rasterization discarded, the rest left unset", { .dyn_rate = true, .discard = true, .dangling = true },
        XFSR_OK },
      { "library of the shaders, the rest left unset",
        { .lib = LIB_PRE | LIB_FS, .library = true, .dyn_rate = true, .dyn_vp = true, .dangling = true,
          .flags2 = true },
        XFSR_OK },
      { "library without fragment output",
        { .lib = LIB_VI | LIB_PRE | LIB_FS, .library = true, .dyn_rate = true, .dyn_vp = true, .flags2 = true },
        XFSR_OK },
      { "library of the pre-rasterization state",
        { .lib = LIB_PRE, .library = true, .dyn_rate = true, .dangling = true }, XFSR_OK },
      { "library of the fragment shader", { .lib = LIB_FS, .library = true, .dyn_rate = true, .dangling = true },
        XFSR_OK },
      { "link, everything else left unset", { .link = true, .dangling = true, .flags2 = true, .feedback = true },
        XFSR_OK },
      { "unknown structure in the pipeline's chain",
        { .dyn_rate = true, .extra_top = VK_STRUCTURE_TYPE_PIPELINE_DISCARD_RECTANGLE_STATE_CREATE_INFO_EXT },
        XFSR_R_STRUCT },
      { "unknown structure in a stage's chain",
        { .dyn_rate = true, .extra_stage = VK_STRUCTURE_TYPE_SHADER_MODULE_VALIDATION_CACHE_CREATE_INFO_EXT },
        XFSR_R_STRUCT },
      { "descriptor heap mapping in a stage",
        { .dyn_rate = true, .extra_stage = VK_STRUCTURE_TYPE_SHADER_DESCRIPTOR_SET_AND_BINDING_MAPPING_INFO_EXT },
        XFSR_R_HEAP },
      { "unknown structure in the rasterization chain",
        { .dyn_rate = true, .extra_rs = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_RASTERIZATION_ORDER_AMD },
        XFSR_R_STRUCT },
      { "structure in the multisample chain",
        { .dyn_rate = true, .extra_ms = VK_STRUCTURE_TYPE_PIPELINE_SAMPLE_LOCATIONS_STATE_CREATE_INFO_EXT },
        XFSR_R_STRUCT },
      { "module identifier", { .dyn_rate = true, .identifier = true }, XFSR_R_NO_CODE },
   };
   unsigned ok = 0;
   size_t bytes = 0;
   for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const int refs0 = code_refs;
      struct xfsr_saved *s = save_case(cases[i].name, &cases[i].o, cases[i].want);
      if (s) {
         ok++;
         bytes = s->bytes > bytes ? s->bytes : bytes;
         CHECK(s->ncode == s->ci.stageCount && code_refs == refs0 + (int)s->ncode);
         CHECK(!s->prim);
         CHECK((s->nlibs == 3) == cases[i].o.link && (!s->nlibs || s->libs[2] == H(VkPipeline, 0x7003)));
         CHECK((s->flags2 != NULL) == cases[i].o.flags2);
         /* for use after the application's call: compiled whatever it takes */
         xfsr_saved_lazy(s);
         const VkPipelineCreateFlags2 f = s->flags2 ? s->flags2->flags : s->ci.flags;
         CHECK(!(f & VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT));
         CHECK(!(f & VK_PIPELINE_CREATE_2_DERIVATIVE_BIT));
         CHECK(f & VK_PIPELINE_CREATE_2_RENDERING_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR);
         xfsr_saved_free(s);
      }
      CHECK(code_refs == refs0);
   }
   /* the stages' shader code: a vertex shader that may write the primitive rate; the same decoration in a fragment
    * shader's module; transform feedback; a module the layer does not have; one it could not read */
   static const struct {
      uintptr_t vs, fs;
      enum xfsr_reason want;
      bool prim;
   } mods[] = {
      { 0x100 | XFSR_SPV_OK | XFSR_SPV_GRAPHICS | XFSR_SPV_PRIM_RATE, 0x400, XFSR_OK, true },
      { 0x100, 0x400 | XFSR_SPV_OK | XFSR_SPV_GRAPHICS | XFSR_SPV_PRIM_RATE, XFSR_OK, false },
      { 0x100 | XFSR_SPV_OK | XFSR_SPV_GRAPHICS | XFSR_SPV_XFB, 0x400, XFSR_R_XFB, false },
      { 0x100, 0xc00, XFSR_R_NO_CODE, false },
      { 0x100 | XFSR_SPV_GRAPHICS, 0x400, XFSR_R_NO_CODE, false },
   };
   for (size_t i = 0; i < sizeof(mods) / sizeof(mods[0]); i++) {
      o = (struct opts){ .dyn_rate = true };
      ci = build(&a, &o);
      ((VkPipelineShaderStageCreateInfo *)&ci->pStages[0])->module = H(VkShaderModule, mods[i].vs);
      ((VkPipelineShaderStageCreateInfo *)&ci->pStages[1])->module = H(VkShaderModule, mods[i].fs);
      xfsr_classify(ci, &in);
      const int refs0 = code_refs;
      enum xfsr_reason why = XFSR_R_N;
      struct xfsr_saved *s = xfsr_save(ci, &in, &code_ops, &why);
      CHECK(why == mods[i].want && (s != NULL) == (mods[i].want == XFSR_OK));
      if (s) {
         CHECK(s->prim == mods[i].prim && s->code[0] == (void *)mods[i].vs && s->code[1] == (void *)mods[i].fs);
         xfsr_saved_free(s);
      }
      CHECK(code_refs == refs0);
      apoison(&a);
   }
   printf("test_fsr save: %u create infos copied and compared (the largest copy %zu bytes), %zu left as made for "
          "the expected reason\n", ok, bytes, sizeof(cases) / sizeof(cases[0]) - ok + 3);
}

/* ---- a create info that is to link other libraries (xfsr_relink) ---- */
static void
test_relink(void)
{
   struct arena a = { .count = 0 };
   /* flags, robustness, the libraries, then the rendering info and the creation feedback */
   struct opts o = { .link = true, .dangling = true, .flags2 = true, .feedback = true };
   VkGraphicsPipelineCreateInfo *ci = build(&a, &o);
   const VkBaseInStructure *app[16];
   unsigned n = 0, at = ~0u;
   for (const VkBaseInStructure *s = ci->pNext; s && n < 16; s = s->pNext) {
      if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR)
         at = n;
      app[n++] = s;
   }
   CHECK(at == 2 && n == 5);
   const VkPipelineLibraryCreateInfoKHR *al = (const void *)app[at < n ? at : 0];
   VkPipeline *libs = NULL;
   bool nomem = true;
   void *blk = xfsr_relink(ci->pNext, &libs, &nomem);
   CHECK(blk && libs && !nomem);
   if (blk && libs) {
      /* the same structures in the same order: copies up to the libraries, behind them the application's own */
      const VkBaseInStructure *s = blk;
      for (unsigned i = 0; i < n && s; i++, s = s->pNext) {
         CHECK(s->sType == app[i]->sType);
         CHECK((s != app[i]) == (i <= at));
      }
      CHECK(!s);
      const VkPipelineCreateFlags2CreateInfo *f = blk;
      const VkPipelineRobustnessCreateInfo *r = f->pNext;
      const VkPipelineLibraryCreateInfoKHR *l = r->pNext;
      CHECK(f->flags == ((const VkPipelineCreateFlags2CreateInfo *)app[0])->flags);
      CHECK(r->storageBuffers == VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_2 &&
            r->images == VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_ROBUST_IMAGE_ACCESS_2);
      /* the libraries: the application's handles in an array of the copy's own */
      CHECK(l->libraryCount == 3 && l->pLibraries == libs && libs != al->pLibraries);
      CHECK(libs[0] == H(VkPipeline, 0x7001) && libs[1] == H(VkPipeline, 0x7002) && libs[2] == H(VkPipeline, 0x7003));
      libs[1] = H(VkPipeline, 0x9002);
      CHECK(al->pLibraries[1] == H(VkPipeline, 0x7002) && l->pLibraries[1] == H(VkPipeline, 0x9002));
      /* the copy does not need the application's structures before the libraries */
      memset((void *)app[0], 0xa5, sizeof(VkPipelineCreateFlags2CreateInfo));
      memset((void *)app[1], 0xa5, sizeof(VkPipelineRobustnessCreateInfo));
      CHECK(f->sType == VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO && f->pNext == r && r->pNext == l &&
            l->pNext == app[3]);
      free(blk);
   }
   apoison(&a);

   /* the libraries first in the chain: only that structure is copied */
   o = (struct opts){ .link = true, .dangling = true };
   ci = build(&a, &o);
   const VkBaseInStructure *rob = ci->pNext;
   CHECK(rob->sType == VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO &&
         rob->pNext->sType == VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR);
   blk = xfsr_relink(rob->pNext, &libs, &nomem);
   CHECK(blk && !nomem && libs && libs[2] == H(VkPipeline, 0x7003));
   if (blk)
      CHECK(((const VkBaseInStructure *)blk)->pNext == rob->pNext->pNext);
   free(blk);
   /* a structure before the libraries whose size is not known: not possible, and not for lack of memory */
   VkBaseInStructure unknown = { VK_STRUCTURE_TYPE_APPLICATION_INFO, ci->pNext };
   nomem = true;
   libs = (VkPipeline *)DANGLING;
   CHECK(!xfsr_relink(&unknown, &libs, &nomem) && !nomem && !libs);
   /* ... behind them it does not matter */
   VkBaseInStructure *last = (VkBaseInStructure *)ci->pNext;
   while (last->pNext)
      last = (VkBaseInStructure *)last->pNext;
   unknown.pNext = NULL;
   last->pNext = &unknown;
   blk = xfsr_relink(ci->pNext, &libs, &nomem);
   CHECK(blk && !nomem);
   free(blk);
   last->pNext = NULL;
   apoison(&a);
   /* nothing to link: no such structure, or one without libraries */
   o = (struct opts){ .dyn_rate = true, .flags2 = true };
   ci = build(&a, &o);
   CHECK(!xfsr_relink(ci->pNext, &libs, &nomem) && !nomem);
   CHECK(!xfsr_relink(NULL, &libs, &nomem) && !nomem);
   const VkPipelineLibraryCreateInfoKHR none = { VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR, NULL, 0, NULL };
   CHECK(!xfsr_relink(&none, &libs, &nomem) && !nomem);
   apoison(&a);
}

/* ---- the command buffer state ----
 * The application records binds, set commands, render pass instances and draws. Run 1 is what it asked for: its
 * pipelines as it made them. Run 2 is what the driver gets through the layer. The driver model does what the
 * specification says of static and dynamic state (and Mesa does): a bind of a pipeline with a static rate overwrites
 * the rate state, a set command overwrites it too, a pipeline with the dynamic rate leaves it alone. */
struct pipe {
   unsigned kind;              /* XFSR_PIPE_* as the layer has it; STATIC: sw x sh, sop */
   bool prim;
   bool broken;                /* its dynamic variant cannot be created */
   uint32_t sw, sh;
   unsigned sop[2];
};

struct drv {
   int pipe;                   /* index, -1 none */
   bool fixed;                 /* the fixed variant of a XFSR_PIPE_VAR pipeline */
   struct rate size;           /* the rate state */
   unsigned ops[2];
   bool defined;               /* set since the last bind of a static rate */
   unsigned sets_since_bind;
};

static uint64_t rng_state = 0x9e3779b97f4a7c15ull;
static uint32_t
rnd(uint32_t n)
{
   rng_state ^= rng_state << 13;
   rng_state ^= rng_state >> 7;
   rng_state ^= rng_state << 17;
   return (uint32_t)((rng_state >> 24) % n);
}

static void
drv_bind(struct drv *d, const struct pipe *pipes, int p, bool fixed)
{
   d->pipe = p;
   d->fixed = fixed;
   d->sets_since_bind = 0;
   if (fixed || pipes[p].kind == XFSR_PIPE_STATIC) {
      d->size = fixed ? (struct rate){ 1, 1 } : (struct rate){ pipes[p].sw, pipes[p].sh };
      d->ops[0] = fixed ? KEEP : pipes[p].sop[0];
      d->ops[1] = fixed ? KEEP : pipes[p].sop[1];
      d->defined = false;
   }
}

static void
drv_set(struct drv *d, struct rate size, const unsigned ops[2])
{
   d->size = size;
   d->ops[0] = ops[0];
   d->ops[1] = ops[1];
   d->defined = true;
   d->sets_since_bind++;
}

struct counts {
   uint64_t draws, valid, fixed_draws, dyn_draws, binds, sets, layer_binds, layer_sets, broken_draws;
};

static void
apply(struct xfsr_cmd *c, struct drv *d, const struct pipe *pipes, int bound, struct xfsr_act a, struct counts *n)
{
   if (a.bind == 2 && pipes[bound].broken) {
      xfsr_stay_fixed(c);
      a.bind = d->fixed && d->pipe == bound ? 0 : 1;
      a.set = false;
   }
   if (a.bind) {
      drv_bind(d, pipes, bound, a.bind == 1);
      n->layer_binds++;
   }
   if (a.set) {
      const unsigned ops[2] = { c->ops[0], c->ops[1] };
      drv_set(d, (struct rate){ c->size.width, c->size.height }, ops);
      n->layer_sets++;
   }
}

static bool
run_sequence(unsigned steps, struct counts *n)
{
   static const uint32_t sz[3] = { 1, 2, 4 };
   struct pipe pipes[8];
   for (unsigned i = 0; i < 8; i++) {
      const unsigned k = rnd(10);
      pipes[i] = (struct pipe){ .kind = k < 6 ? XFSR_PIPE_VAR : k < 8 ? XFSR_PIPE_STATIC : XFSR_PIPE_PASS,
                                .prim = rnd(4) == 0, .broken = rnd(12) == 0,
                                .sw = sz[rnd(3)], .sh = sz[rnd(3)], .sop = { rnd(5), rnd(5) } };
      if (rnd(3))   /* most static pipelines are plain */
         pipes[i].sw = pipes[i].sh = 1, pipes[i].sop[0] = pipes[i].sop[1] = KEEP;
   }
   const bool strict = rnd(2);
   const bool secondary_cb = rnd(8) == 0;   /* a secondary command buffer inside an unknown render pass instance */
   /* the application's view */
   int bound = -1;
   struct rate size = { 0, 0 };
   unsigned ops[2] = { 0, 0 };
   bool valid = false, in_rp = secondary_cb, att = secondary_cb && rnd(2), sec = false;
   unsigned sets_since_static_bind = 0;
   /* the layer and the driver */
   struct xfsr_cmd c;
   xfsr_cmd_reset(&c, secondary_cb);   /* the layer cannot see that render pass instance: it may have an attachment */
   struct drv d = { .pipe = -1 };
   for (unsigned s = 0; s < steps; s++) {
      const unsigned ev = rnd(100);
      if (ev < 30) {   /* bind */
         bound = (int)rnd(8);
         const struct pipe *p = &pipes[bound];
         if (p->kind == XFSR_PIPE_STATIC)
            valid = false;
         sets_since_static_bind = 0;
         n->binds++;
         struct xfsr_act a = xfsr_on_bind(&c, p->kind, p->prim, strict);
         if (p->kind != XFSR_PIPE_VAR) {
            drv_bind(&d, pipes, bound, false);
            a.bind = 0;
            apply(&c, &d, pipes, bound, a, n);
         } else {
            apply(&c, &d, pipes, bound, a, n);
         }
      } else if (ev < 55) {   /* set; mostly what a game sets */
         const unsigned k = rnd(10);
         size = k < 5 ? (struct rate){ 1, 1 } : (struct rate){ sz[rnd(3)], sz[rnd(3)] };
         ops[0] = k < 4 ? KEEP : rnd(5);
         ops[1] = k < 4 ? KEEP : rnd(5);
         valid = true;
         sets_since_static_bind++;
         n->sets++;
         const VkFragmentShadingRateCombinerOpKHR vops[2] = { ops[0], ops[1] };
         apply(&c, &d, pipes, bound, xfsr_on_set(&c, (VkExtent2D){ size.w, size.h }, vops, strict), n);
      } else if (ev < 65 && !secondary_cb) {   /* begin or end a render pass instance */
         if (!in_rp) {
            in_rp = true;
            att = rnd(3) == 0;
            sec = rnd(10) == 0;
            apply(&c, &d, pipes, bound, xfsr_on_rendering(&c, att, sec, strict), n);
         } else {
            in_rp = false;
            att = false;
            sec = false;
            xfsr_on_end_rendering(&c);
         }
      } else if (ev < 68) {   /* secondary command buffers were executed: nothing is defined after */
         bound = -1;
         valid = false;
         xfsr_on_execute(&c);
         d.pipe = -1;
         d.defined = false;
      } else if (in_rp && !sec && bound >= 0) {   /* draw */
         const struct pipe *p = &pipes[bound];
         n->draws++;
         /* is it a draw the specification allows? a static rate: no set command since its bind; a dynamic rate:
          * set, and not made undefined since */
         const bool ok = p->kind == XFSR_PIPE_STATIC ? sets_since_static_bind == 0 : valid;
         if (!ok)
            continue;
         n->valid++;
         /* the rates the primitive and the attachment have in this draw, if they have one */
         const struct rate pr = p->prim ? (struct rate){ sz[rnd(3)], sz[rnd(3)] } : (struct rate){ 1, 1 };
         const struct rate ar = att ? (struct rate){ sz[rnd(3)], sz[rnd(3)] } : (struct rate){ 1, 1 };
         const struct rate want = p->kind == XFSR_PIPE_STATIC
                                     ? combine((struct rate){ p->sw, p->sh }, p->sop[0], p->sop[1], pr, ar, strict)
                                     : combine(size, ops[0], ops[1], pr, ar, strict);
         if (d.pipe != bound) {
            printf("FAIL state: step %u: the driver has pipeline %d bound, the application %d\n", s, d.pipe, bound);
            return false;
         }
         const bool stat = d.fixed || p->kind == XFSR_PIPE_STATIC;
         if (stat && d.sets_since_bind) {
            printf("FAIL state: step %u: %u set commands reached the driver after a static rate was bound\n", s,
                   d.sets_since_bind);
            return false;
         }
         if (!stat && !d.defined) {
            printf("FAIL state: step %u: a draw with the dynamic rate and no rate state in the driver\n", s);
            return false;
         }
         const struct rate got = combine(d.size, d.ops[0], d.ops[1], pr, ar, strict);
         if (d.fixed) {
            n->fixed_draws++;
            /* the fixed variant only while the rule says 1x1 - unless the dynamic one cannot be had */
            const bool safe = xfsr_rate_is_1x1(size.w, size.h, ops[0], ops[1], p->prim, att, strict);
            if (!safe && !p->broken) {
               printf("FAIL state: step %u: the fixed variant is bound in a state that is not 1x1\n", s);
               return false;
            }
            if (!safe) {
               n->broken_draws++;
               if (got.w != 1 || got.h != 1) {
                  printf("FAIL state: step %u: the fixed variant does not shade at 1x1\n", s);
                  return false;
               }
               continue;
            }
         } else if (p->kind == XFSR_PIPE_VAR) {
            n->dyn_draws++;
            if (xfsr_rate_is_1x1(size.w, size.h, ops[0], ops[1], p->prim, att, strict) && !secondary_cb) {
               printf("FAIL state: step %u: the dynamic variant is bound although the rate is 1x1\n", s);
               return false;
            }
         }
         if (got.w != want.w || got.h != want.h) {
            printf("FAIL state: step %u: the draw is shaded at %ux%u, the application asked for %ux%u\n", s, got.w,
                   got.h, want.w, want.h);
            return false;
         }
      }
   }
   return true;
}

static void
test_state(void)
{
   const bool S = true;   /* a strict multiply */
   const VkExtent2D one = { 1, 1 }, two = { 2, 2 };
   const VkFragmentShadingRateCombinerOpKHR kk[2] = { KEEP, KEEP }, mm[2] = { MAX, MAX }, rk[2] = { REPLACE, KEEP };
   struct xfsr_cmd c;
   struct xfsr_act a;
#define ACT(x, b, s)             \
   do {                          \
      a = (x);                   \
      CHECK(a.bind == (b));      \
      CHECK(a.set == (s));       \
   } while (0)
   /* vkd3d-proton's order: bind, set 1x1 KEEP KEEP, begin; more pipelines; nothing but fixed variants, and the
    * driver never sees a set command */
   xfsr_cmd_reset(&c, false);
   ACT(xfsr_on_bind(&c, XFSR_PIPE_VAR, false, S), 1, false);
   ACT(xfsr_on_set(&c, one, kk, S), 0, false);
   ACT(xfsr_on_rendering(&c, false, false, S), 0, false);
   ACT(xfsr_on_bind(&c, XFSR_PIPE_VAR, false, S), 1, false);
   xfsr_on_end_rendering(&c);
   /* a pipeline with a static rate (depth only), then the next with the dynamic rate: fixed at once, and the set
    * command the application has to send again changes nothing */
   ACT(xfsr_on_bind(&c, XFSR_PIPE_STATIC, false, S), 0, false);
   CHECK(!c.valid);
   ACT(xfsr_on_bind(&c, XFSR_PIPE_VAR, false, S), 1, false);
   ACT(xfsr_on_set(&c, one, kk, S), 0, false);
   /* the game turns on 2x2: the dynamic variant, then the state; the next pipeline needs no set command; back at
    * 1x1 the fixed variant returns and the set command stays with the layer */
   ACT(xfsr_on_set(&c, two, kk, S), 2, true);
   ACT(xfsr_on_bind(&c, XFSR_PIPE_VAR, false, S), 2, false);
   ACT(xfsr_on_set(&c, two, mm, S), 0, true);
   ACT(xfsr_on_set(&c, one, kk, S), 1, false);
   ACT(xfsr_on_set(&c, one, kk, S), 0, false);
   /* a pipeline that was left as made needs the state the driver lost when the fixed variant was bound */
   ACT(xfsr_on_bind(&c, XFSR_PIPE_PASS, false, S), 0, true);
   ACT(xfsr_on_bind(&c, XFSR_PIPE_PASS, false, S), 0, false);
   ACT(xfsr_on_set(&c, two, kk, S), 0, true);
   /* ... and a dynamic variant bound after it finds the state in place */
   ACT(xfsr_on_bind(&c, XFSR_PIPE_VAR, false, S), 2, false);
   /* 1x1 with MAX MAX: fixed until an attachment or a primitive rate can raise it */
   xfsr_cmd_reset(&c, false);
   ACT(xfsr_on_set(&c, one, mm, S), 0, true);            /* nothing bound: the application's call, as it is */
   ACT(xfsr_on_bind(&c, XFSR_PIPE_VAR, false, S), 1, false);
   ACT(xfsr_on_rendering(&c, false, false, S), 0, false);
   xfsr_on_end_rendering(&c);
   ACT(xfsr_on_rendering(&c, true, false, S), 2, true);  /* an attachment: the driver lost the state at the bind */
   ACT(xfsr_on_bind(&c, XFSR_PIPE_VAR, false, S), 2, false);
   xfsr_on_end_rendering(&c);
   /* outside a render pass instance no attachment counts: the same pipeline bound again is the fixed variant, so
    * that no dynamic variant is compiled for a render pass instance that may not need it */
   ACT(xfsr_on_bind(&c, XFSR_PIPE_VAR, false, S), 1, false);
   ACT(xfsr_on_rendering(&c, false, false, S), 0, false);
   xfsr_on_end_rendering(&c);
   ACT(xfsr_on_rendering(&c, true, false, S), 2, true);
   xfsr_on_end_rendering(&c);
   ACT(xfsr_on_rendering(&c, false, false, S), 1, false);
   ACT(xfsr_on_bind(&c, XFSR_PIPE_VAR, true, S), 2, true);    /* this one writes a primitive rate */
   ACT(xfsr_on_bind(&c, XFSR_PIPE_VAR, false, S), 1, false);
   /* a primitive rate that replaces the pipeline's */
   ACT(xfsr_on_set(&c, one, rk, S), 0, false);
   ACT(xfsr_on_bind(&c, XFSR_PIPE_VAR, true, S), 2, true);
   /* contents in secondary command buffers: nothing may be recorded here, the choice waits */
   xfsr_cmd_reset(&c, false);
   ACT(xfsr_on_set(&c, one, mm, S), 0, true);
   ACT(xfsr_on_bind(&c, XFSR_PIPE_VAR, false, S), 1, false);
   ACT(xfsr_on_rendering(&c, true, true, S), 0, false);
   xfsr_on_execute(&c);
   CHECK(c.kind == XFSR_PIPE_STATIC && !c.valid && !c.dyn && !c.drv);
   xfsr_on_end_rendering(&c);
   ACT(xfsr_on_rendering(&c, true, false, S), 0, false);   /* nothing bound any more */
   /* a secondary command buffer that continues a render pass instance: an attachment is possible */
   xfsr_cmd_reset(&c, true);
   ACT(xfsr_on_bind(&c, XFSR_PIPE_VAR, false, S), 1, false);
   ACT(xfsr_on_set(&c, one, kk, S), 0, false);
   ACT(xfsr_on_set(&c, one, mm, S), 2, true);
   /* the dynamic variant cannot be created: the fixed one stays, the state stays with the layer */
   xfsr_cmd_reset(&c, false);
   ACT(xfsr_on_bind(&c, XFSR_PIPE_VAR, false, S), 1, false);
   ACT(xfsr_on_set(&c, two, kk, S), 2, true);
   xfsr_stay_fixed(&c);
   CHECK(!c.dyn && !c.drv && c.valid);
   ACT(xfsr_on_bind(&c, XFSR_PIPE_PASS, false, S), 0, true);
   /* without a strict multiply MUL of 1 and 1 is 2 */
   const VkFragmentShadingRateCombinerOpKHR mul[2] = { MUL, KEEP };
   xfsr_cmd_reset(&c, false);
   ACT(xfsr_on_bind(&c, XFSR_PIPE_VAR, false, false), 1, false);
   ACT(xfsr_on_set(&c, one, mul, false), 2, true);
   xfsr_cmd_reset(&c, false);
   ACT(xfsr_on_bind(&c, XFSR_PIPE_VAR, false, true), 1, false);
   ACT(xfsr_on_set(&c, one, mul, true), 0, false);
#undef ACT

   struct counts n = { 0 };
   unsigned seqs = 0;
   for (; seqs < 60000; seqs++)
      if (!run_sequence(60, &n)) {
         fails++;
         break;
      }
   checks += (unsigned)n.valid;
   CHECK(n.fixed_draws > 10000 && n.dyn_draws > 10000 && n.broken_draws > 100);
   printf("test_fsr state: %u random command sequences: %" PRIu64 " draws, %" PRIu64 " of them allowed and checked "
          "(%" PRIu64 " with a fixed variant, %" PRIu64 " with a dynamic one, %" PRIu64 " without the dynamic one it "
          "needed); %" PRIu64 " binds and %" PRIu64 " set commands became %" PRIu64 " and %" PRIu64 " of the layer's\n",
          seqs, n.draws, n.valid, n.fixed_draws, n.dyn_draws, n.broken_draws, n.binds, n.sets, n.layer_binds,
          n.layer_sets);
}

static void
test_stats(void)
{
   char line[1200];
   const uint64_t s0 = xfsr_stats_line(line, sizeof(line));
   atomic_fetch_add(&xfsr_stats.seen, 3);
   atomic_fetch_add(&xfsr_stats.fixed[XFSR_FIXED_COMPLETE], 2);
   atomic_fetch_add(&xfsr_stats.left[XFSR_R_SAMPLE_SHADING], 1);
   atomic_fetch_add(&xfsr_stats.cmd[XFSR_C_TO_DYN], 1);
   const uint64_t s1 = xfsr_stats_line(line, sizeof(line));
   CHECK(s1 != s0);
   CHECK(strstr(line, "3 pipelines created with the dynamic shading rate: 2 fixed (2 complete, 0 libraries, 0 "
                      "linked), 1 left as made (sample shading 1); dynamic variants:"));
   CHECK(strstr(line, "switches: 1 to dynamic, 0 back"));
   CHECK(strlen(line) < 700);
   /* what is kept: the bytes now and at most */
   xfsr_keep(&xfsr_stats.code, 3 << 20);
   xfsr_keep(&xfsr_stats.code, 1 << 20);
   xfsr_unkeep(&xfsr_stats.code, 3 << 20);
   xfsr_stats_line(line, sizeof(line));
   CHECK(strstr(line, "kept: 1 shaders (1.0 MiB, at most 4.0), 0 create infos (0.0 MiB, at most 0.0)"));
   atomic_fetch_add(&xfsr_stats.stuck, 2);
   xfsr_stats_line(line, sizeof(line));
   CHECK(strstr(line, "(sample shading 1), 2 of them linked from fixed variants (1x1 at any rate); dynamic"));
   for (unsigned r = 0; r < XFSR_R_N; r++)
      CHECK(strcmp(xfsr_reason_name(r), "?") != 0);
}

/* ---- the switch ---- */
/* what a child with this XMX_LAYER_FSR (NULL: unset) says: "<fixed 0|1> <unset 0|1> <bad value|-> on:" and then
 * xfsr_wanted for the engines "vkd3d", "DXVK", "vkd3d-proton", "VKD3D", "" and none */
static void
check_env(const char *self, const char *sw, const char *want)
{
   int fd[2];
   char got[200] = "";
   if (pipe(fd))
      return;
   const pid_t pid = fork();
   if (pid == 0) {
      if (sw)
         setenv("XMX_LAYER_FSR", sw, 1);
      else
         unsetenv("XMX_LAYER_FSR");
      dup2(fd[1], 1);
      execl(self, self, "env", (char *)NULL);
      _exit(127);
   }
   close(fd[1]);
   const ssize_t n = read(fd[0], got, sizeof(got) - 1);
   got[n > 0 ? n : 0] = 0;
   got[strcspn(got, "\n")] = 0;
   close(fd[0]);
   waitpid(pid, NULL, 0);
   checks++;
   if (strcmp(got, want)) {
      fails++;
      printf("FAIL XMX_LAYER_FSR=%s: \"%s\", expected \"%s\"\n", sw ? sw : "(unset)", got, want);
   }
}

static void
test_switch(const char *self)
{
   /* unset: the default, which is for vkd3d-proton alone (its engine name exactly); every other engine: app */
   char want[64];
   snprintf(want, sizeof(want), "0 1 - on: %d 0 0 0 0 0", XFSR_DEFAULT_VKD3D ? 1 : 0);
   check_env(self, NULL, want);
   check_env(self, "", want);                  /* empty counts as unset */
   /* set: it decides for every engine */
   check_env(self, "fixed", "1 0 - on: 1 1 1 1 1 1");
   check_env(self, "app", "0 0 - on: 0 0 0 0 0 0");
   /* anything else must not change any pipeline, for vkd3d-proton either */
   check_env(self, "FIXED", "0 0 FIXED on: 0 0 0 0 0 0");
   check_env(self, "1", "0 0 1 on: 0 0 0 0 0 0");
   check_env(self, "on", "0 0 on on: 0 0 0 0 0 0");
   check_env(self, "off", "0 0 off on: 0 0 0 0 0 0");
   check_env(self, "fixed ", "0 0 fixed  on: 0 0 0 0 0 0");
   check_env(self, "cs", "0 0 cs on: 0 0 0 0 0 0");
}

/* ---- the driver: where the unset switch means fixed ---- */
static void
test_driver(void)
{
   static const struct {
      const char *info;
      bool any, pkg;   /* xfsr_driver_known for a driver of any place / for one of the package's drivers */
   } t[] = {
      /* the drivers an Arc B390 was measured with: SteamOS's Mesa, where brw compiles every shader */
      { "Mesa 26.1.2 (git-18b3910ac0)", true, true },
      /* Mesa 26.3.2 as released, which hangs the GPU at the fixed rate */
      { "Mesa 26.3.2", false, true },
      /* the package's stock, stock with 0011, perf and patched builds: a distribution's build from git looks the
       * same, and the perf build's name does not make a driver the package's either */
      { "Mesa 26.3.2 (git-2f413fd541)", false, true },
      { "Mesa 26.3.2 (git-14817c6cb1)", false, true },
      { "Mesa 26.3.2 (git-d67a8facbc) xess-xmx-perf", false, true },
      { "Mesa 26.3.2 (git-eaf29a4847)", false, true },
      /* the package's from 26.3.2 on only: a 26.3.1 build of an older release may lack 0010 */
      { "Mesa 26.3.1 (git-0123456789)", false, false },
      { "Mesa 26.3.0-rc3 (git-0123456789)", false, false },
      { "Mesa 26.3.3", false, true },   /* no release with Mesa's own fix is in the table yet */
      { "Mesa 27.0.0-devel (git-3c83f865bf)", false, true },
      { "Mesa 26.10.0", false, true },
      { "Mesa 26.1.0-rc1", true, true },
      { "Mesa 26.2.8", false, false },
      { "Mesa 26.1", false, false },
      { "Mesa  26.1.2", false, false },
      { "mesa 26.1.2", false, false },
      { "26.1.2", false, false },
      { "", false, false },
   };
   for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
      checks += 2;
      if (xfsr_driver_known(t[i].info, false) != t[i].any || xfsr_driver_known(t[i].info, true) != t[i].pkg) {
         fails++;
         printf("FAIL xfsr_driver_known(\"%s\"): %d %d, expected %d %d\n", t[i].info,
                xfsr_driver_known(t[i].info, false), xfsr_driver_known(t[i].info, true), t[i].any, t[i].pkg);
      }
   }
   CHECK(!xfsr_driver_known(NULL, false) && !xfsr_driver_known(NULL, true));
}

/* under the folder r: a folder (a name ending in '/'), an empty file, or a symbolic link to "to" */
static void
mkent(const char *r, const char *name, const char *to)
{
   char p[600];
   snprintf(p, sizeof(p), "%s/%s", r, name);
   if (to) {
      CHECK(symlink(to, p) == 0);
   } else if (name[strlen(name) - 1] == '/') {
      CHECK(mkdir(p, 0755) == 0);
   } else {
      FILE *f = fopen(p, "w");
      CHECK(f != NULL);
      if (f)
         fclose(f);
   }
}

static bool
pkg_driver(const char *r, const char *driver, const char *layer)
{
   char d[600], l[600];
   snprintf(d, sizeof(d), "%s/%s", r, driver);
   snprintf(l, sizeof(l), "%s/%s", r, layer);
   return xfsr_package_driver(d, l);
}

/* xfsr_package_driver on made-up packages in a temporary folder */
static void
test_package(void)
{
   char r[] = "/tmp/test_fsr.XXXXXX", p[600];
   if (!mkdtemp(r)) {
      CHECK(!"mkdtemp");
      return;
   }
   static const char *const tree[] = {
      "pkg/", "pkg/layer/", "pkg/layer/libVkLayer_xess_xmx.so", "pkg/lib/", "pkg/lib/libvulkan_intel.so",
      "pkg/lib/mesa-stock-26.3.2/", "pkg/lib/mesa-stock-26.3.2/libvulkan_intel.so", "pkg/lib/bundled/",
      "pkg/lib/bundled/libvulkan_intel.so", "other/", "other/layer/", "other/layer/libVkLayer_xess_xmx.so",
      "other/lib/", "other/lib/mesa-stock-26.3.2/", "other/lib/mesa-stock-26.3.2/libvulkan_intel.so",
      "copy/", "copy/layer/", "copy/layer/libVkLayer_xess_xmx.so", "host/", "elsewhere/",
      "elsewhere/libvulkan_intel.so", "libVkLayer_xess_xmx.so",
   };
   for (size_t i = 0; i < sizeof(tree) / sizeof(tree[0]); i++)
      mkent(r, tree[i], NULL);
   mkent(r, "alias", "pkg");                /* the package through a link to its folder */
   mkent(r, "copy/lib", "../pkg/lib");      /* a layer built elsewhere, next to a link to the package's lib/ */
   snprintf(p, sizeof(p), "%s/pkg/lib/mesa-stock-26.3.2/libvulkan_intel.so", r);
   mkent(r, "host/libvulkan_intel.so", p);  /* a container's link to the host's file */
   snprintf(p, sizeof(p), "%s/elsewhere", r);
   mkent(r, "pkg/lib/mesa-linked", p);      /* a driver folder of the package that is a link to another place */
   const char *L = "pkg/layer/libVkLayer_xess_xmx.so";
   CHECK(pkg_driver(r, "pkg/lib/mesa-stock-26.3.2/libvulkan_intel.so", L));
   CHECK(pkg_driver(r, "alias/lib/mesa-stock-26.3.2/libvulkan_intel.so", L));
   CHECK(pkg_driver(r, "pkg/lib/mesa-stock-26.3.2/libvulkan_intel.so", "alias/layer/libVkLayer_xess_xmx.so"));
   CHECK(pkg_driver(r, "pkg/lib/mesa-stock-26.3.2/libvulkan_intel.so", "copy/layer/libVkLayer_xess_xmx.so"));
   CHECK(pkg_driver(r, "host/libvulkan_intel.so", L));
   CHECK(pkg_driver(r, "pkg/lib/mesa-linked/libvulkan_intel.so", L));
   CHECK(pkg_driver(r, "pkg/lib/mesa-26.3.2/libvulkan_intel.so", L));   /* removed after it was loaded */
   /* not the package's: its ICD itself, a file outside a mesa-* folder, another package's driver or layer, a file
    * elsewhere, a layer outside a package or not there */
   CHECK(!pkg_driver(r, "pkg/lib/libvulkan_intel.so", L));
   CHECK(!pkg_driver(r, "pkg/lib/bundled/libvulkan_intel.so", L));
   CHECK(!pkg_driver(r, "other/lib/mesa-stock-26.3.2/libvulkan_intel.so", L));
   CHECK(!pkg_driver(r, "pkg/lib/mesa-stock-26.3.2/libvulkan_intel.so", "other/layer/libVkLayer_xess_xmx.so"));
   CHECK(!pkg_driver(r, "elsewhere/libvulkan_intel.so", L));
   CHECK(!pkg_driver(r, "pkg/lib/mesa-stock-26.3.2/libvulkan_intel.so", "libVkLayer_xess_xmx.so"));
   CHECK(!pkg_driver(r, "pkg/lib/mesa-stock-26.3.2/libvulkan_intel.so", "pkg/layer/missing.so"));
   CHECK(!xfsr_package_driver(NULL, "x") && !xfsr_package_driver("x", NULL));
   CHECK(!xfsr_package_driver("libvulkan_intel.so", "libVkLayer_xess_xmx.so"));
   snprintf(p, sizeof(p), "rm -rf '%s'", r);
   CHECK(system(p) == 0);
}

int
main(int argc, char **argv)
{
   if (argc > 1 && !strcmp(argv[1], "env")) {
      printf("%d %d %s on: %d %d %d %d %d %d\n", xfsr_fixed(), xfsr_env_unset(),
             xfsr_env_bad() ? xfsr_env_bad() : "-", xfsr_wanted("vkd3d"), xfsr_wanted("DXVK"),
             xfsr_wanted("vkd3d-proton"), xfsr_wanted("VKD3D"), xfsr_wanted(""), xfsr_wanted(NULL));
      return 0;
   }
   test_switch(argv[0]);
   test_driver();
   test_package();
   /* the variable is read once: "fixed" */
   setenv("XMX_LAYER_FSR", "fixed", 1);
   CHECK(xfsr_fixed() && !xfsr_env_bad() && !xfsr_env_unset() && xfsr_wanted("fsrtest") && xfsr_wanted(NULL));
   test_rule();
   test_spv(argc > 1 ? argv[1] : NULL);
   test_classify_and_save();
   test_relink();
   test_state();
   test_stats();
   printf("test_fsr: unset XMX_LAYER_FSR means %s for engine vkd3d (XFSR_DEFAULT_VKD3D), app for every other\n",
          XFSR_DEFAULT_VKD3D ? "fixed" : "app");
   printf("test_fsr: %u checks, %u failed\n", checks, fails);
   return fails ? 1 : 0;
}
