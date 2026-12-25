/* fsr.c - see fsr.h: the parts of XMX_LAYER_FSR that need no driver. */
#define _GNU_SOURCE
#include "fsr.h"

#include "engine.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <threads.h>

#define LIB_VI VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT
#define LIB_PRE VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT
#define LIB_FS VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT
#define LIB_FO VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT

/* ---- XMX_LAYER_FSR ---- */
static once_flag env_once = ONCE_FLAG_INIT;
static bool env_fixed, env_unset = true;
static const char *env_bad;

static void
env_init(void)
{
   const char *e = getenv("XMX_LAYER_FSR");
   if (!e || !*e)
      return;
   env_unset = false;
   if (!strcmp(e, "fixed"))
      env_fixed = true;
   else if (strcmp(e, "app"))
      env_bad = e;   /* a value that is not understood must not change any pipeline */
}

bool
xfsr_fixed(void)
{
   call_once(&env_once, env_init);
   return env_fixed;
}

bool
xfsr_env_unset(void)
{
   call_once(&env_once, env_init);
   return env_unset;
}

bool
xfsr_wanted(const char *engine)
{
   call_once(&env_once, env_init);
   return env_unset ? XFSR_DEFAULT_VKD3D && xmx_engine_is_vkd3d(engine) : env_fixed;
}

const char *
xfsr_env_bad(void)
{
   call_once(&env_once, env_init);
   return env_bad;
}

/* ---- the driver (fsr.h) ----
 * Mesa versions whose every build the unset switch acts on: the text after "Mesa " in driverInfo, then its end or a
 * blank (a text that ends in '.' takes every version it begins). In 26.1 Jay's code is there, but nothing turns it on
 * (process_intel_debug_variable does not read INTEL_JAY), and brw sends every render target write with SENDC; SteamOS's
 * 26.1.2 ran the measurements with the mode. Jay compiles by default from 26.3.0 on (Xe2, Xe3). To add a release with
 * Mesa's own fix (dc4d2685f2a, the half of 0010 in jay_emit_eot, with which a 26.3.2 build ran the Wukong benchmark
 * through): check that the release has the commit, then add its version (26.3.3 does not have it). */
static const char *const known_any[] = {
   "26.1.",
};
/* the package's own drivers from this version on: every build of the package's recipes from Mesa 26.3.2 on carries
 * patches/mesa-26.3/0010 (.github/workflows/build.yml), not every 26.3.1 build did */
static const unsigned known_package[3] = { 26, 3, 2 };

bool
xfsr_driver_known(const char *driver_info, bool package)
{
   if (!driver_info || strncmp(driver_info, "Mesa ", 5))
      return false;
   const char *v = driver_info + 5;
   for (size_t i = 0; i < sizeof(known_any) / sizeof(known_any[0]); i++) {
      const size_t n = strlen(known_any[i]);
      if (!strncmp(v, known_any[i], n) && (known_any[i][n - 1] == '.' || !v[n] || v[n] == ' '))
         return true;
   }
   unsigned x[3];
   if (!package || sscanf(v, "%u.%u.%u", &x[0], &x[1], &x[2]) != 3)
      return false;
   for (int i = 0; i < 3; i++)
      if (x[i] != known_package[i])
         return x[i] > known_package[i];
   return true;
}

/* <dir>/<name>/<file> -> <dir> in p, and <name> in *name; false if p does not have that shape */
static bool
up2(char *p, const char **name)
{
   char *s = strrchr(p, '/');
   if (!s || s == p)
      return false;
   *s = 0;
   s = strrchr(p, '/');
   if (!s)
      return false;
   *name = s + 1;
   *s = 0;
   return true;
}

static bool
same_folder(const char *a, const char *b)
{
   struct stat x, y;
   return !stat(a, &x) && !stat(b, &y) && S_ISDIR(x.st_mode) && x.st_dev == y.st_dev && x.st_ino == y.st_ino;
}

bool
xfsr_package_driver(const char *driver, const char *layer)
{
   char lib[PATH_MAX + 8], p[PATH_MAX];
   const char *name;
   /* <package>/layer/<file> -> <package>/lib (up2 took at least as many characters as "/lib" has) */
   if (!driver || !layer || !realpath(layer, lib) || !up2(lib, &name))
      return false;
   strcat(lib, "/lib");
   /* <package>/lib/mesa-<build>/<file>: the driver's file with its links resolved (a container's link to the host's
    * file), or the path it was loaded by (a folder mesa-<build> that is a link to another place) */
   for (int i = 0; i < 2; i++) {
      if (i ? snprintf(p, sizeof(p), "%s", driver) >= (int)sizeof(p) : !realpath(driver, p))
         continue;
      if (up2(p, &name) && !strncmp(name, "mesa-", 5) && same_folder(p, lib))
         return true;
   }
   return false;
}

/* ---- the rule ----
 * Vulkan 1.4, "Fragment Shading Rates". Three rates are combined: the pipeline's (here: the dynamic state w x h), the
 * primitive's and the attachment's. "Two combine operations are performed, first with Axy equal to the pipeline
 * fragment shading rate" and Bxy the primitive's (combinerOps[0]), "a second combination is then performed, with Axy
 * equal to the result of the first combination" and Bxy the attachment's (combinerOps[1]); per axis KEEP gives A,
 * REPLACE B, MIN min(A, B), MAX max(A, B), MUL A * B.
 *  - The primitive rate is 1x1 unless the last pre-rasterization stage writes it: "If the last active
 *    pre-rasterization shader stage shader entry point's interface does not include a variable decorated with
 *    PrimitiveShadingRateKHR, then it is as if the shader specified a fragment shading rate value of 0, indicating a
 *    horizontal and vertical rate of 1 pixel" (built-in variables).
 *  - The attachment rate is 1x1 without an attachment: "If no fragment shading rate attachment is specified, this
 *    size is calculated as size_w = size_h = 1".
 *  - MUL of 1 and 1 is 1 only on a device with fragmentShadingRateStrictMultiplyCombiner: without it "using
 *    VK_FRAGMENT_SHADING_RATE_COMBINER_OP_MUL_KHR with values of 1 for both A and B in the same dimension results in
 *    the value 2 being produced for that dimension".
 * A rate that is present (prim, att) can have any value, so it must not reach the result. The result 1x1 needs no
 * clamping to a supported rate (1x1 always is one), and the conditions that force 1x1 whatever the state (sample
 * shading and others) can only make more states 1x1 than this function says: it never says 1x1 wrongly.
 * tests/test_fsr.c checks it against every value of the two rates that may be present. */
bool
xfsr_rate_is_1x1(uint32_t w, uint32_t h, VkFragmentShadingRateCombinerOpKHR op0, VkFragmentShadingRateCombinerOpKHR op1,
                 bool prim, bool att, bool strict)
{
   if ((w != 1 && w != 2 && w != 4) || (h != 1 && h != 2 && h != 4))
      return false;   /* not a rate the application may set: nothing is certain */
   const bool one = w == 1 && h == 1;
   bool a;   /* the first combination is 1x1 */
   switch (op0) {
   case VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR: a = one; break;
   case VK_FRAGMENT_SHADING_RATE_COMBINER_OP_REPLACE_KHR: a = !prim; break;
   case VK_FRAGMENT_SHADING_RATE_COMBINER_OP_MIN_KHR: a = one || !prim; break;
   case VK_FRAGMENT_SHADING_RATE_COMBINER_OP_MAX_KHR: a = one && !prim; break;
   case VK_FRAGMENT_SHADING_RATE_COMBINER_OP_MUL_KHR: a = one && !prim && strict; break;
   default: return false;
   }
   switch (op1) {
   case VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR: return a;
   case VK_FRAGMENT_SHADING_RATE_COMBINER_OP_REPLACE_KHR: return !att;
   case VK_FRAGMENT_SHADING_RATE_COMBINER_OP_MIN_KHR: return a || !att;
   case VK_FRAGMENT_SHADING_RATE_COMBINER_OP_MAX_KHR: return a && !att;
   case VK_FRAGMENT_SHADING_RATE_COMBINER_OP_MUL_KHR: return a && !att && strict;
   default: return false;
   }
}

/* ---- SPIR-V ----
 * Entry points, execution modes and decorations all come before the first function, so the scan stops there. A
 * decoration counts whatever it decorates: more modules than necessary are taken to write the primitive rate (the
 * built-in of an entry point that is not the pipeline's last stage before the rasterizer), never fewer. */
unsigned
xfsr_spv_flags(const uint32_t *w, size_t n)
{
   enum { OpEntryPoint = 15, OpExecutionMode = 16, OpFunction = 54, OpDecorate = 71, OpMemberDecorate = 72 };
   enum { ModeXfb = 11, DecorationBuiltIn = 11, BuiltInPrimitiveShadingRateKHR = 4432 };
   if (!w || n < 5 || w[0] != 0x07230203u)
      return 0;
   unsigned f = XFSR_SPV_OK;
   for (size_t i = 5; i < n;) {
      const uint32_t op = w[i] & 0xffffu, wc = w[i] >> 16;
      if (!wc || wc > n - i)
         return 0;
      if (op == OpFunction)
         break;
      if (op == OpEntryPoint && wc >= 2) {
         const uint32_t m = w[i + 1];   /* Vertex .. Fragment, TaskNV, MeshNV, TaskEXT, MeshEXT */
         if (m <= 4 || m == 5267 || m == 5268 || m == 5364 || m == 5365)
            f |= XFSR_SPV_GRAPHICS;
      } else if (op == OpExecutionMode && wc >= 3 && w[i + 2] == ModeXfb) {
         f |= XFSR_SPV_XFB;
      } else if (op == OpDecorate && wc >= 4 && w[i + 2] == DecorationBuiltIn &&
                 w[i + 3] == BuiltInPrimitiveShadingRateKHR) {
         f |= XFSR_SPV_PRIM_RATE;
      } else if (op == OpMemberDecorate && wc >= 5 && w[i + 3] == DecorationBuiltIn &&
                 w[i + 4] == BuiltInPrimitiveShadingRateKHR) {
         f |= XFSR_SPV_PRIM_RATE;
      }
      i += wc;
   }
   return f;
}

/* ---- a create info ----
 * Which state subsets it defines itself (VK_EXT_graphics_pipeline_library): VkGraphicsPipelineLibraryCreateInfoEXT's
 * if chained; none if it is a library or links libraries without that structure ("it is as if flags is 0"); else all
 * that a complete pipeline has: pre-rasterization shader state always, vertex input state with a vertex shader,
 * fragment shader and fragment output state unless rasterization is statically discarded. The shading rate state
 * belongs to the pre-rasterization and to the fragment shader state. */
void
xfsr_classify(const VkGraphicsPipelineCreateInfo *ci, struct xfsr_info *in)
{
   memset(in, 0, sizeof(*in));
   in->flags = ci->flags;
   const VkGraphicsPipelineLibraryCreateInfoEXT *gpl = NULL;
   for (const VkBaseInStructure *s = ci->pNext; s; s = s->pNext) {
      switch ((int)s->sType) {
      case VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO:
         in->flags = ((const VkPipelineCreateFlags2CreateInfo *)s)->flags;
         break;
      case VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT:
         gpl = (const void *)s;
         break;
      case VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR:
         if (((const VkPipelineLibraryCreateInfoKHR *)s)->libraryCount)
            in->libs = (const void *)s;
         break;
      case VK_STRUCTURE_TYPE_PIPELINE_FRAGMENT_SHADING_RATE_STATE_CREATE_INFO_KHR:
         in->rate_info = (const void *)s;
         break;
      case VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO:
         in->feedback = (const void *)s;
         break;
      case VK_STRUCTURE_TYPE_PIPELINE_BINARY_INFO_KHR:
         if (((const VkPipelineBinaryInfoKHR *)s)->binaryCount)
            in->binary = true;
         break;
      default:
         break;
      }
   }
   if (ci->pDynamicState)
      for (uint32_t i = 0; i < ci->pDynamicState->dynamicStateCount; i++) {
         switch ((int)ci->pDynamicState->pDynamicStates[i]) {
         case VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR: in->dyn |= XFSR_DYN_RATE; break;
         case VK_DYNAMIC_STATE_VIEWPORT:
         case VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT: in->dyn |= XFSR_DYN_VIEWPORT; break;
         case VK_DYNAMIC_STATE_SCISSOR:
         case VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT: in->dyn |= XFSR_DYN_SCISSOR; break;
         case VK_DYNAMIC_STATE_VERTEX_INPUT_EXT: in->dyn |= XFSR_DYN_VERTEX_INPUT; break;
         case VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE: in->dyn |= XFSR_DYN_RASTERIZER_DISCARD; break;
         case VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT: in->dyn |= XFSR_DYN_BLEND_ENABLE; break;
         case VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT: in->dyn |= XFSR_DYN_BLEND_EQUATION; break;
         case VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT: in->dyn |= XFSR_DYN_COLOR_WRITE_MASK; break;
         default: break;
         }
      }
   const bool complete = !gpl && !in->libs && !(in->flags & VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR);
   if (gpl)
      in->lib = gpl->flags & (LIB_VI | LIB_PRE | LIB_FS | LIB_FO);
   /* pStages is only a valid pointer where shader state is defined (VUID-VkGraphicsPipelineCreateInfo-pStages-06600) */
   if (complete || (in->lib & (LIB_PRE | LIB_FS)))
      for (uint32_t i = 0; i < ci->stageCount; i++)
         in->stages |= ci->pStages[i].stage;
   if (complete) {
      in->lib = LIB_PRE;
      if (in->stages & VK_SHADER_STAGE_VERTEX_BIT)
         in->lib |= LIB_VI;
      if ((in->dyn & XFSR_DYN_RASTERIZER_DISCARD) || !ci->pRasterizationState ||
          !ci->pRasterizationState->rasterizerDiscardEnable)
         in->lib |= LIB_FS | LIB_FO;
   }
   in->rate = (in->lib & (LIB_PRE | LIB_FS)) != 0;
   in->dyn_rate = in->rate && (in->dyn & XFSR_DYN_RATE);
}

const char *
xfsr_reason_name(enum xfsr_reason r)
{
   static const char *const names[XFSR_R_N] = {
      [XFSR_OK] = "none",
      [XFSR_R_ALLOCATOR] = "allocation callbacks",
      [XFSR_R_BINARY] = "pipeline binaries",
      [XFSR_R_INDIRECT] = "indirect bindable",
      [XFSR_R_RENDER_PASS] = "render pass object",
      [XFSR_R_STATIC_RATE] = "static rate given",
      [XFSR_R_SAMPLE_SHADING] = "sample shading",
      [XFSR_R_STRUCT] = "unknown structure",
      [XFSR_R_HEAP] = "descriptor heap",
      [XFSR_R_NO_CODE] = "no shader code",
      [XFSR_R_XFB] = "transform feedback",
      [XFSR_R_PART] = "part left as made",
      [XFSR_R_MEMORY] = "out of memory",
      [XFSR_R_CAP] = "kept code at its cap",
   };
   return (unsigned)r < XFSR_R_N ? names[r] : "?";
}

enum xfsr_reason
xfsr_check(const VkGraphicsPipelineCreateInfo *ci, const struct xfsr_info *in)
{
   if (in->binary || (in->flags & VK_PIPELINE_CREATE_2_CAPTURE_DATA_BIT_KHR))
      return XFSR_R_BINARY;
   if (in->flags & VK_PIPELINE_CREATE_2_INDIRECT_BINDABLE_BIT_EXT)
      return XFSR_R_INDIRECT;
   /* its layout is not used then (and need not be a layout), its stages have descriptor mappings */
   if (in->flags & VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT)
      return XFSR_R_HEAP;
   /* renderPass is ignored (and may be anything) where no state that uses it is defined */
   if ((in->lib & (LIB_PRE | LIB_FS | LIB_FO)) && ci->renderPass != VK_NULL_HANDLE)
      return XFSR_R_RENDER_PASS;
   if (in->rate && in->rate_info &&
       (in->rate_info->fragmentSize.width != 1 || in->rate_info->fragmentSize.height != 1 ||
        in->rate_info->combinerOps[0] != VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR ||
        in->rate_info->combinerOps[1] != VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR))
      return XFSR_R_STATIC_RATE;
   /* a pMultisampleState that is not NULL is valid (VUID-VkGraphicsPipelineCreateInfo-pMultisampleState-09027) */
   if ((in->lib & (LIB_FS | LIB_FO)) && ci->pMultisampleState && ci->pMultisampleState->sampleShadingEnable)
      return XFSR_R_SAMPLE_SHADING;
   return XFSR_OK;
}

/* ---- the copy ---- */
struct xfsr_chunk {
   struct xfsr_chunk *next;
   size_t used, cap;   /* the bytes follow (8-byte aligned: the header is three words) */
};

struct sv {
   struct xfsr_saved *s;
   const struct xfsr_info *in;
   enum xfsr_reason why;
};

static void *
sv_alloc(struct sv *v, size_t n)
{
   struct xfsr_saved *s = v->s;
   n = (n + 7u) & ~(size_t)7u;
   struct xfsr_chunk *c = s->chunks;
   if (!c || c->cap - c->used < n) {
      const size_t cap = n > 1536 ? n : 1536;   /* one chunk holds a usual create info (about 1.3 KiB) */
      c = malloc(sizeof(*c) + cap);
      if (!c) {
         v->why = XFSR_R_MEMORY;
         return NULL;
      }
      c->next = s->chunks;
      c->used = 0;
      c->cap = cap;
      s->chunks = c;
      s->bytes += sizeof(*c) + cap;
   }
   void *p = (char *)(c + 1) + c->used;
   c->used += n;
   return p;
}

static void *
sv_dup(struct sv *v, const void *src, size_t n)
{
   void *p = sv_alloc(v, n);
   if (p && n)
      memcpy(p, src, n);
   return p;
}

/* a copy of a chained structure of n bytes, put at the end of the copy's chain (*tail: its last pNext) */
static void *
sv_link(struct sv *v, const void ***tail, const void *src, size_t n)
{
   VkBaseOutStructure *d = sv_dup(v, src, n);
   if (!d)
      return NULL;
   d->pNext = NULL;
   **tail = d;
   *tail = (const void **)&d->pNext;
   return d;
}

/* a chain in which every structure is one of these types without pointers of its own (types[i], sizes[i]) */
static bool
sv_flat_chain(struct sv *v, const void *chain, const void **tail, const VkStructureType *types, const size_t *sizes,
              unsigned ntypes)
{
   *tail = NULL;
   for (const VkBaseInStructure *b = chain; b; b = b->pNext) {
      unsigned t = 0;
      while (t < ntypes && types[t] != b->sType)
         t++;
      if (t == ntypes) {
         v->why = XFSR_R_STRUCT;
         return false;
      }
      if (!sv_link(v, &tail, b, sizes[t]))
         return false;
   }
   return true;
}

/* an array the copy needs: *p = its copy, or NULL for none */
#define SV_ARRAY(v, p, count)                                 \
   do {                                                       \
      if ((count) && (p)) {                                   \
         (p) = sv_dup((v), (p), (size_t)(count) * sizeof(*(p))); \
         if (!(p))                                            \
            return false;                                     \
      } else {                                                \
         (p) = NULL;                                          \
      }                                                       \
   } while (0)

static bool
sv_top_chain(struct sv *v, const void *chain, const void **tail)
{
   struct xfsr_saved *s = v->s;
   *tail = NULL;
   for (const VkBaseInStructure *b = chain; b; b = b->pNext) {
      switch ((int)b->sType) {
      case VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO: {
         VkPipelineRenderingCreateInfo *d = sv_link(v, &tail, b, sizeof(*d));
         if (!d)
            return false;
         /* the formats belong to the fragment output state; elsewhere they are ignored (and so is the pointer) */
         if (!(v->in->lib & LIB_FO))
            d->colorAttachmentCount = 0;
         SV_ARRAY(v, d->pColorAttachmentFormats, d->colorAttachmentCount);
         if (!d->pColorAttachmentFormats)
            d->colorAttachmentCount = 0;
         break;
      }
      case VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO:
         if (!(s->flags2 = sv_link(v, &tail, b, sizeof(VkPipelineCreateFlags2CreateInfo))))
            return false;
         break;
      case VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT:
         if (!sv_link(v, &tail, b, sizeof(VkGraphicsPipelineLibraryCreateInfoEXT)))
            return false;
         break;
      case VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR: {
         VkPipelineLibraryCreateInfoKHR *d = sv_link(v, &tail, b, sizeof(*d));
         if (!d)
            return false;
         SV_ARRAY(v, d->pLibraries, d->libraryCount);
         s->libs = (VkPipeline *)d->pLibraries;
         s->nlibs = d->libraryCount;
         break;
      }
      case VK_STRUCTURE_TYPE_PIPELINE_FRAGMENT_SHADING_RATE_STATE_CREATE_INFO_KHR:
         if (!sv_link(v, &tail, b, sizeof(VkPipelineFragmentShadingRateStateCreateInfoKHR)))
            return false;
         break;
      case VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO:
         if (!sv_link(v, &tail, b, sizeof(VkPipelineRobustnessCreateInfo)))
            return false;
         break;
      case VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO:
         break;   /* the application's output for its own call, not part of the pipeline */
      default:
         v->why = XFSR_R_STRUCT;
         return false;
      }
   }
   return true;
}

static bool
sv_stages(struct sv *v, const VkGraphicsPipelineCreateInfo *ci)
{
   struct xfsr_saved *s = v->s;
   const uint32_t n = ci->stageCount;
   VkPipelineShaderStageCreateInfo *st = sv_dup(v, ci->pStages, n * sizeof(*st));
   s->code = sv_alloc(v, n * sizeof(void *));
   if (!st || !s->code)
      return false;
   memset(s->code, 0, n * sizeof(void *));
   s->ci.pStages = st;
   s->ci.stageCount = n;
   for (uint32_t i = 0; i < n; i++) {
      const VkPipelineShaderStageCreateInfo *a = &ci->pStages[i];
      const void **tail = &st[i].pNext;
      st[i].pNext = NULL;
      st[i].module = VK_NULL_HANDLE;
      for (const VkBaseInStructure *b = a->pNext; b; b = b->pNext) {
         switch ((int)b->sType) {
         case VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO:
            break;   /* the code itself: ops.get keeps it */
         case VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT:
            break;
         case VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT:
            if (((const VkPipelineShaderStageModuleIdentifierCreateInfoEXT *)b)->identifierSize) {
               v->why = XFSR_R_NO_CODE;
               return false;
            }
            break;
         case VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO:
            if (!sv_link(v, &tail, b, sizeof(VkPipelineShaderStageRequiredSubgroupSizeCreateInfo)))
               return false;
            break;
         case VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO:
            if (!sv_link(v, &tail, b, sizeof(VkPipelineRobustnessCreateInfo)))
               return false;
            break;
         case VK_STRUCTURE_TYPE_SHADER_DESCRIPTOR_SET_AND_BINDING_MAPPING_INFO_EXT:
            v->why = XFSR_R_HEAP;
            return false;
         default:
            v->why = XFSR_R_STRUCT;
            return false;
         }
      }
      unsigned f = 0;
      void *code = s->ops.get(s->ops.user, a, &f);
      if (!code) {
         v->why = XFSR_R_NO_CODE;
         return false;
      }
      s->code[i] = code;
      s->ncode = i + 1;
      if (!(f & XFSR_SPV_OK)) {
         v->why = XFSR_R_NO_CODE;
         return false;
      }
      if (f & XFSR_SPV_XFB) {
         v->why = XFSR_R_XFB;
         return false;
      }
      if ((f & XFSR_SPV_PRIM_RATE) && a->stage != VK_SHADER_STAGE_FRAGMENT_BIT)
         s->prim = true;
      if (!(st[i].pName = sv_dup(v, a->pName, strlen(a->pName) + 1)))
         return false;
      if (a->pSpecializationInfo) {
         VkSpecializationInfo *sp = sv_dup(v, a->pSpecializationInfo, sizeof(*sp));
         if (!sp)
            return false;
         SV_ARRAY(v, sp->pMapEntries, sp->mapEntryCount);
         if (sp->dataSize && sp->pData) {
            if (!(sp->pData = sv_dup(v, sp->pData, sp->dataSize)))
               return false;
         } else {
            sp->pData = NULL;
            sp->dataSize = 0;
         }
         st[i].pSpecializationInfo = sp;
      }
   }
   return true;
}

/* The state structures. A pointer is followed only where the specification makes it valid:
 *  - pVertexInputState where the pipeline has vertex input state, no mesh shader and no dynamic vertex input
 *    (VUID-VkGraphicsPipelineCreateInfo-pStages-02097; else it is ignored and may dangle);
 *  - the other state pointers when they are not NULL (-pInputAssemblyState-09032, -pTessellationState-09023,
 *    -pViewportState-09025, -pRasterizationState-09040, -pMultisampleState-09027, -pDepthStencilState-09029/09034/
 *    09036, -pColorBlendState-09038, -pDynamicState-parameter), and only for a state subset the create info defines,
 *    which is all the driver reads them for;
 *  - pViewports, pScissors and pAttachments unless that state is dynamic (then they are ignored: -pDynamicStates-04130,
 *    -pDynamicStates-04131, and for pAttachments see below). */
static bool
sv_states(struct sv *v, const VkGraphicsPipelineCreateInfo *ci)
{
   static const VkStructureType rs_types[] = {
      VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT,
      VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_STREAM_CREATE_INFO_EXT,
      VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO,
      VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_CONSERVATIVE_STATE_CREATE_INFO_EXT,
      VK_STRUCTURE_TYPE_DEPTH_BIAS_REPRESENTATION_INFO_EXT,
      VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT,
   };
   static const size_t rs_sizes[] = {
      sizeof(VkPipelineRasterizationDepthClipStateCreateInfoEXT),
      sizeof(VkPipelineRasterizationStateStreamCreateInfoEXT),
      sizeof(VkPipelineRasterizationLineStateCreateInfo),
      sizeof(VkPipelineRasterizationConservativeStateCreateInfoEXT),
      sizeof(VkDepthBiasRepresentationInfoEXT),
      sizeof(VkPipelineRasterizationProvokingVertexStateCreateInfoEXT),
   };
   static const VkStructureType ts_types[] = {
      VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_DOMAIN_ORIGIN_STATE_CREATE_INFO,
   };
   static const size_t ts_sizes[] = { sizeof(VkPipelineTessellationDomainOriginStateCreateInfo) };
   static const VkStructureType vp_types[] = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT };
   static const size_t vp_sizes[] = { sizeof(VkPipelineViewportDepthClipControlCreateInfoEXT) };
   struct xfsr_saved *s = v->s;
   const struct xfsr_info *in = v->in;
   const uint32_t lib = in->lib;

   s->ci.pVertexInputState = NULL;
   if (ci->pVertexInputState && (lib & LIB_VI) && !(in->dyn & XFSR_DYN_VERTEX_INPUT) &&
       !(in->stages & (VK_SHADER_STAGE_MESH_BIT_EXT | VK_SHADER_STAGE_TASK_BIT_EXT))) {
      VkPipelineVertexInputStateCreateInfo *d = sv_dup(v, ci->pVertexInputState, sizeof(*d));
      if (!d)
         return false;
      const void **tail = &d->pNext;
      const void *chain = d->pNext;
      d->pNext = NULL;
      for (const VkBaseInStructure *b = chain; b; b = b->pNext) {
         if (b->sType != VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO) {
            v->why = XFSR_R_STRUCT;
            return false;
         }
         VkPipelineVertexInputDivisorStateCreateInfo *dv = sv_link(v, &tail, b, sizeof(*dv));
         if (!dv)
            return false;
         SV_ARRAY(v, dv->pVertexBindingDivisors, dv->vertexBindingDivisorCount);
         if (!dv->pVertexBindingDivisors)
            dv->vertexBindingDivisorCount = 0;
      }
      SV_ARRAY(v, d->pVertexBindingDescriptions, d->vertexBindingDescriptionCount);
      SV_ARRAY(v, d->pVertexAttributeDescriptions, d->vertexAttributeDescriptionCount);
      if (!d->pVertexBindingDescriptions)
         d->vertexBindingDescriptionCount = 0;
      if (!d->pVertexAttributeDescriptions)
         d->vertexAttributeDescriptionCount = 0;
      s->ci.pVertexInputState = d;
   }

   s->ci.pInputAssemblyState = NULL;
   if (ci->pInputAssemblyState && (lib & LIB_VI)) {
      if (ci->pInputAssemblyState->pNext) {
         v->why = XFSR_R_STRUCT;
         return false;
      }
      if (!(s->ci.pInputAssemblyState = sv_dup(v, ci->pInputAssemblyState, sizeof(*ci->pInputAssemblyState))))
         return false;
   }

   s->ci.pTessellationState = NULL;
   if (ci->pTessellationState && (lib & LIB_PRE) &&
       (in->stages & (VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT | VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT))) {
      VkPipelineTessellationStateCreateInfo *d = sv_dup(v, ci->pTessellationState, sizeof(*d));
      if (!d || !sv_flat_chain(v, ci->pTessellationState->pNext, &d->pNext, ts_types, ts_sizes, 1))
         return false;
      s->ci.pTessellationState = d;
   }

   s->ci.pViewportState = NULL;
   if (ci->pViewportState && (lib & LIB_PRE)) {
      VkPipelineViewportStateCreateInfo *d = sv_dup(v, ci->pViewportState, sizeof(*d));
      if (!d || !sv_flat_chain(v, ci->pViewportState->pNext, &d->pNext, vp_types, vp_sizes, 1))
         return false;
      if (in->dyn & XFSR_DYN_VIEWPORT)
         d->pViewports = NULL;
      if (in->dyn & XFSR_DYN_SCISSOR)
         d->pScissors = NULL;
      SV_ARRAY(v, d->pViewports, d->viewportCount);
      SV_ARRAY(v, d->pScissors, d->scissorCount);
      s->ci.pViewportState = d;
   }

   s->ci.pRasterizationState = NULL;
   if (ci->pRasterizationState && (lib & LIB_PRE)) {
      VkPipelineRasterizationStateCreateInfo *d = sv_dup(v, ci->pRasterizationState, sizeof(*d));
      if (!d || !sv_flat_chain(v, ci->pRasterizationState->pNext, &d->pNext, rs_types, rs_sizes,
                               sizeof(rs_types) / sizeof(rs_types[0])))
         return false;
      s->ci.pRasterizationState = d;
   }

   s->ci.pMultisampleState = NULL;
   if (ci->pMultisampleState && (lib & (LIB_PRE | LIB_FS | LIB_FO))) {
      if (ci->pMultisampleState->pNext) {
         v->why = XFSR_R_STRUCT;
         return false;
      }
      VkPipelineMultisampleStateCreateInfo *d = sv_dup(v, ci->pMultisampleState, sizeof(*d));
      if (!d)
         return false;
      const uint32_t words = d->rasterizationSamples == VK_SAMPLE_COUNT_64_BIT ? 2 : 1;   /* ceil(samples / 32) */
      SV_ARRAY(v, d->pSampleMask, words);
      s->ci.pMultisampleState = d;
   }

   s->ci.pDepthStencilState = NULL;
   if (ci->pDepthStencilState && (lib & LIB_FS)) {
      if (ci->pDepthStencilState->pNext) {
         v->why = XFSR_R_STRUCT;
         return false;
      }
      if (!(s->ci.pDepthStencilState = sv_dup(v, ci->pDepthStencilState, sizeof(*ci->pDepthStencilState))))
         return false;
   }

   s->ci.pColorBlendState = NULL;
   if (ci->pColorBlendState && (lib & LIB_FO)) {
      if (ci->pColorBlendState->pNext) {
         v->why = XFSR_R_STRUCT;
         return false;
      }
      VkPipelineColorBlendStateCreateInfo *d = sv_dup(v, ci->pColorBlendState, sizeof(*d));
      if (!d)
         return false;
      /* "It is ignored if the pipeline is created with" these three dynamic states "set, and either
       * VK_DYNAMIC_STATE_COLOR_BLEND_ADVANCED_EXT set or the VK_EXT_blend_operation_advanced extension not enabled"
       * (VUID-VkPipelineColorBlendStateCreateInfo-pAttachments-07353). The layer does nothing on a device where that
       * extension is enabled (x_CreateDevice), so the second condition always holds here. */
      const uint32_t all = XFSR_DYN_BLEND_ENABLE | XFSR_DYN_BLEND_EQUATION | XFSR_DYN_COLOR_WRITE_MASK;
      if ((in->dyn & all) == all)
         d->pAttachments = NULL;
      SV_ARRAY(v, d->pAttachments, d->attachmentCount);
      s->ci.pColorBlendState = d;
   }

   s->ci.pDynamicState = NULL;
   if (ci->pDynamicState) {
      if (ci->pDynamicState->pNext) {
         v->why = XFSR_R_STRUCT;
         return false;
      }
      VkPipelineDynamicStateCreateInfo *d = sv_dup(v, ci->pDynamicState, sizeof(*d));
      if (!d)
         return false;
      SV_ARRAY(v, d->pDynamicStates, d->dynamicStateCount);
      if (!d->pDynamicStates)
         d->dynamicStateCount = 0;
      s->ci.pDynamicState = d;
   }
   return true;
}

struct xfsr_saved *
xfsr_save(const VkGraphicsPipelineCreateInfo *ci, const struct xfsr_info *in, const struct xfsr_code_ops *ops,
          enum xfsr_reason *why)
{
   struct xfsr_saved *s = calloc(1, sizeof(*s));
   if (!s) {
      *why = XFSR_R_MEMORY;
      return NULL;
   }
   struct sv v = { s, in, XFSR_OK };
   s->bytes = sizeof(*s);
   s->ops = *ops;
   s->ci = *ci;
   s->ci.pNext = NULL;
   s->ci.pStages = NULL;
   s->ci.stageCount = 0;
   /* not a derivative: a hint only, and its base may be gone when the copy is used */
   s->ci.flags &= ~(VkPipelineCreateFlags)VK_PIPELINE_CREATE_DERIVATIVE_BIT;
   s->ci.basePipelineHandle = VK_NULL_HANDLE;
   s->ci.basePipelineIndex = -1;
   if (!(in->lib & (LIB_PRE | LIB_FS | LIB_FO))) {
      s->ci.renderPass = VK_NULL_HANDLE;   /* ignored there */
      s->ci.subpass = 0;
   }
   bool ok = sv_top_chain(&v, ci->pNext, &s->ci.pNext);
   if (ok && s->flags2)
      s->flags2->flags &= ~(VkPipelineCreateFlags2)VK_PIPELINE_CREATE_2_DERIVATIVE_BIT;
   if (ok && (in->lib & (LIB_PRE | LIB_FS)) && ci->stageCount)
      ok = sv_stages(&v, ci);
   ok = ok && sv_states(&v, ci);
   if (!ok) {
      *why = v.why != XFSR_OK ? v.why : XFSR_R_MEMORY;
      xfsr_saved_free(s);
      return NULL;
   }
   *why = XFSR_OK;
   return s;
}

void
xfsr_saved_free(struct xfsr_saved *s)
{
   if (!s)
      return;
   for (uint32_t i = 0; i < s->ncode; i++)
      if (s->code[i])
         s->ops.put(s->ops.user, s->code[i]);
   for (struct xfsr_chunk *c = s->chunks, *n; c; c = n) {
      n = c->next;
      free(c);
   }
   free(s);
}

void
xfsr_saved_lazy(struct xfsr_saved *s)
{
   const VkPipelineCreateFlags2 off = VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT |
                                      VK_PIPELINE_CREATE_2_EARLY_RETURN_ON_FAILURE_BIT;
   s->ci.flags &= ~(VkPipelineCreateFlags)off;
   if (s->flags2)
      s->flags2->flags &= ~off;
}

bool
xfsr_dyn_fixed(const VkPipelineDynamicStateCreateInfo *app, VkPipelineDynamicStateCreateInfo *out, VkDynamicState **mem)
{
   VkDynamicState *st = malloc((app->dynamicStateCount ? app->dynamicStateCount : 1) * sizeof(*st));
   if (!st)
      return false;
   uint32_t k = 0;
   for (uint32_t i = 0; i < app->dynamicStateCount; i++)
      if (app->pDynamicStates[i] != VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR)
         st[k++] = app->pDynamicStates[i];
   *out = *app;
   out->dynamicStateCount = k;
   out->pDynamicStates = st;
   *mem = st;
   return true;
}

/* the size of a structure that can be chained to a VkGraphicsPipelineCreateInfo (Vulkan 1.4.350, without those of
 * other platforms' headers); 0: not one of them */
static size_t
top_size(VkStructureType t)
{
   switch ((int)t) {
   case VK_STRUCTURE_TYPE_ATTACHMENT_SAMPLE_COUNT_INFO_AMD: return sizeof(VkAttachmentSampleCountInfoAMD);
   case VK_STRUCTURE_TYPE_CUSTOM_RESOLVE_CREATE_INFO_EXT: return sizeof(VkCustomResolveCreateInfoEXT);
   case VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT:
      return sizeof(VkGraphicsPipelineLibraryCreateInfoEXT);
   case VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_SHADER_GROUPS_CREATE_INFO_NV:
      return sizeof(VkGraphicsPipelineShaderGroupsCreateInfoNV);
   case VK_STRUCTURE_TYPE_MULTIVIEW_PER_VIEW_ATTRIBUTES_INFO_NVX: return sizeof(VkMultiviewPerViewAttributesInfoNVX);
   case VK_STRUCTURE_TYPE_PIPELINE_BINARY_INFO_KHR: return sizeof(VkPipelineBinaryInfoKHR);
   case VK_STRUCTURE_TYPE_PIPELINE_COMPILER_CONTROL_CREATE_INFO_AMD:
      return sizeof(VkPipelineCompilerControlCreateInfoAMD);
   case VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO: return sizeof(VkPipelineCreateFlags2CreateInfo);
   case VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO: return sizeof(VkPipelineCreationFeedbackCreateInfo);
   case VK_STRUCTURE_TYPE_PIPELINE_DISCARD_RECTANGLE_STATE_CREATE_INFO_EXT:
      return sizeof(VkPipelineDiscardRectangleStateCreateInfoEXT);
   case VK_STRUCTURE_TYPE_PIPELINE_FRAGMENT_DENSITY_MAP_LAYERED_CREATE_INFO_VALVE:
      return sizeof(VkPipelineFragmentDensityMapLayeredCreateInfoVALVE);
   case VK_STRUCTURE_TYPE_PIPELINE_FRAGMENT_SHADING_RATE_ENUM_STATE_CREATE_INFO_NV:
      return sizeof(VkPipelineFragmentShadingRateEnumStateCreateInfoNV);
   case VK_STRUCTURE_TYPE_PIPELINE_FRAGMENT_SHADING_RATE_STATE_CREATE_INFO_KHR:
      return sizeof(VkPipelineFragmentShadingRateStateCreateInfoKHR);
   case VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR: return sizeof(VkPipelineLibraryCreateInfoKHR);
   case VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO: return sizeof(VkPipelineRenderingCreateInfo);
   case VK_STRUCTURE_TYPE_PIPELINE_REPRESENTATIVE_FRAGMENT_TEST_STATE_CREATE_INFO_NV:
      return sizeof(VkPipelineRepresentativeFragmentTestStateCreateInfoNV);
   case VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO: return sizeof(VkPipelineRobustnessCreateInfo);
   case VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_LOCATION_INFO: return sizeof(VkRenderingAttachmentLocationInfo);
   case VK_STRUCTURE_TYPE_RENDERING_INPUT_ATTACHMENT_INDEX_INFO: return sizeof(VkRenderingInputAttachmentIndexInfo);
   default: return 0;
   }
}

/* The structures before the VkPipelineLibraryCreateInfoKHR are copied as they are (what they point to stays the
 * application's, which is there for the call), each pointing to the next copy; the copy of that structure points to
 * the application's next one. The order of the chain stays the same. */
void *
xfsr_relink(const void *chain, VkPipeline **libs, bool *nomem)
{
   *nomem = false;
   *libs = NULL;
   size_t bytes = 0;
   const VkPipelineLibraryCreateInfoKHR *li = NULL;
   for (const VkBaseInStructure *b = chain; b && !li; b = b->pNext) {
      const size_t n = top_size(b->sType);
      if (!n)
         return NULL;
      bytes += (n + 7u) & ~(size_t)7u;
      if (b->sType == VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR)
         li = (const void *)b;
   }
   if (!li || !li->libraryCount)
      return NULL;
   char *const blk = malloc(bytes + li->libraryCount * sizeof(VkPipeline));
   if (!blk) {
      *nomem = true;
      return NULL;
   }
   VkPipeline *const arr = (VkPipeline *)(void *)(blk + bytes);
   memcpy(arr, li->pLibraries, li->libraryCount * sizeof(VkPipeline));
   char *p = blk;
   for (const VkBaseInStructure *b = chain;; b = b->pNext) {
      const size_t n = top_size(b->sType);
      VkBaseOutStructure *const d = (VkBaseOutStructure *)(void *)p;
      memcpy(d, b, n);
      p += (n + 7u) & ~(size_t)7u;
      if ((const void *)b == (const void *)li) {
         ((VkPipelineLibraryCreateInfoKHR *)(void *)d)->pLibraries = arr;
         break;
      }
      d->pNext = (VkBaseOutStructure *)(void *)p;
   }
   *libs = arr;
   return blk;
}

/* ---- a command buffer ----
 * What the driver is given (docs/dev/how-it-works.md has the reasons):
 *  - While a fixed variant is bound, the driver gets no vkCmdSetFragmentShadingRateKHR: for it the pipeline's rate is
 *    static, and Mesa would let a set command overwrite a static rate. The application's state is kept here.
 *  - A bind of a fixed variant, as any bind of a pipeline with a static rate, leaves the driver's dynamic rate state
 *    undefined (drv = false). When a pipeline with the dynamic rate is bound after that, the layer sets the kept state
 *    again, because for the application it was never lost.
 *  - Before the application has set the state (valid = false) no draw with a dynamic-rate pipeline is allowed
 *    (VUID-vkCmdDraw-pipelineFragmentShadingRate-09238), so the choice is free: the fixed variant, which needs no
 *    compile. The set command that has to come before the draw chooses again. */
static bool
want_dyn(const struct xfsr_cmd *c, bool strict)
{
   return c->valid && !xfsr_rate_is_1x1(c->size.width, c->size.height, c->ops[0], c->ops[1], c->prim, c->att, strict);
}

void
xfsr_cmd_reset(struct xfsr_cmd *c, bool att)
{
   memset(c, 0, sizeof(*c));
   c->att = att;
}

/* the bound XFSR_PIPE_VAR pipeline after a change of the state, of the pipeline or of the render pass instance */
static struct xfsr_act
choose(struct xfsr_cmd *c, bool bound, bool strict)
{
   struct xfsr_act a = { 0, false };
   if (want_dyn(c, strict)) {
      if (!bound || !c->dyn)
         a.bind = 2;
      a.set = !c->drv;
      c->dyn = true;
      c->drv = true;
   } else {
      if (!bound || c->dyn)
         a.bind = 1;
      c->dyn = false;
      c->drv = false;
   }
   return a;
}

struct xfsr_act
xfsr_on_bind(struct xfsr_cmd *c, unsigned kind, bool prim, bool strict)
{
   struct xfsr_act a = { 0, false };
   c->kind = (uint8_t)kind;
   c->prim = prim;
   switch (kind) {
   case XFSR_PIPE_VAR:
      return choose(c, false, strict);
   case XFSR_PIPE_PASS:
      c->dyn = false;
      if (c->valid && !c->drv) {
         a.set = true;
         c->drv = true;
      }
      return a;
   default:   /* a static rate: "made invalid by binding a pipeline in which that state is statically specified" */
      c->kind = XFSR_PIPE_STATIC;
      c->prim = false;
      c->dyn = false;
      c->valid = false;
      c->drv = false;
      return a;
   }
}

struct xfsr_act
xfsr_on_set(struct xfsr_cmd *c, VkExtent2D size, const VkFragmentShadingRateCombinerOpKHR ops[2], bool strict)
{
   c->size = size;
   c->ops[0] = ops[0];
   c->ops[1] = ops[1];
   c->valid = true;
   if (c->kind != XFSR_PIPE_VAR) {
      c->drv = true;
      return (struct xfsr_act){ 0, true };   /* the application's call, passed on */
   }
   struct xfsr_act a = choose(c, true, strict);
   if (c->dyn)
      a.set = true;   /* the state changed: the driver needs the new one even if it had the old */
   return a;
}

struct xfsr_act
xfsr_on_rendering(struct xfsr_cmd *c, bool att, bool secondary, bool strict)
{
   c->att = att;
   if (secondary || c->kind != XFSR_PIPE_VAR || !c->valid)
      return (struct xfsr_act){ 0, false };
   return choose(c, true, strict);
}

void
xfsr_on_end_rendering(struct xfsr_cmd *c)
{
   c->att = false;
}

void
xfsr_on_execute(struct xfsr_cmd *c)
{
   c->kind = XFSR_PIPE_STATIC;
   c->prim = false;
   c->dyn = false;
   c->valid = false;
   c->drv = false;
}

void
xfsr_stay_fixed(struct xfsr_cmd *c)
{
   c->dyn = false;
   c->drv = false;
}

/* ---- counters ---- */
struct xfsr_stats xfsr_stats;

void
xfsr_keep(struct xfsr_kept *k, size_t bytes)
{
   atomic_fetch_add_explicit(&k->n, 1, memory_order_relaxed);
   const uint_fast64_t now = atomic_fetch_add_explicit(&k->bytes, bytes, memory_order_relaxed) + bytes;
   uint_fast64_t peak = atomic_load_explicit(&k->peak, memory_order_relaxed);
   while (now > peak && !atomic_compare_exchange_weak_explicit(&k->peak, &peak, now, memory_order_relaxed,
                                                               memory_order_relaxed))
      ;
}

void
xfsr_unkeep(struct xfsr_kept *k, size_t bytes)
{
   atomic_fetch_sub_explicit(&k->n, 1, memory_order_relaxed);
   atomic_fetch_sub_explicit(&k->bytes, bytes, memory_order_relaxed);
}

uint64_t
xfsr_stats_line(char *buf, size_t n)
{
#define L(x) ((unsigned long long)atomic_load_explicit(&xfsr_stats.x, memory_order_relaxed))
#define MIB(x) (L(x) / 1048576.0)
   unsigned long long left = 0, sum = 0;
   char why[400] = "", stuck[96] = "";
   size_t wn = 0;
   for (unsigned r = 1; r < XFSR_R_N; r++) {
      const unsigned long long c = L(left[r]);
      left += c;
      if (c && wn < sizeof(why))
         wn += snprintf(why + wn, sizeof(why) - wn, "%s%s %llu", wn ? ", " : "", xfsr_reason_name(r), c);
   }
   if (L(stuck))
      snprintf(stuck, sizeof(stuck), ", %llu of them linked from fixed variants (1x1 at any rate)", L(stuck));
   const unsigned long long fixed = L(fixed[XFSR_FIXED_COMPLETE]) + L(fixed[XFSR_FIXED_LIBRARY]) +
                                    L(fixed[XFSR_FIXED_LINKED]);
   snprintf(buf, n,
            "fsr: %llu pipelines created with the dynamic shading rate: %llu fixed (%llu complete, %llu libraries, "
            "%llu linked), %llu left as made%s%s%s%s; dynamic variants: %llu created (%.1f ms), %llu failed; binds: "
            "%llu fixed, %llu dynamic, %llu as made; switches: %llu to dynamic, %llu back; rate set %llu times (%llu "
            "not 1x1 KEEP KEEP); kept: %llu shaders (%.1f MiB, at most %.1f), %llu create infos (%.1f MiB, at most "
            "%.1f)",
            L(seen), fixed, L(fixed[XFSR_FIXED_COMPLETE]), L(fixed[XFSR_FIXED_LIBRARY]), L(fixed[XFSR_FIXED_LINKED]),
            left, wn ? " (" : "", why, wn ? ")" : "", stuck, L(dyn_made), L(dyn_ns) / 1e6, L(dyn_failed),
            L(cmd[XFSR_C_BIND_FIXED]), L(cmd[XFSR_C_BIND_DYN]), L(cmd[XFSR_C_BIND_PASS]), L(cmd[XFSR_C_TO_DYN]),
            L(cmd[XFSR_C_TO_FIXED]), L(cmd[XFSR_C_SET]), L(cmd[XFSR_C_SET_OTHER]), L(code.n), MIB(code.bytes),
            MIB(code.peak), L(saved.n), MIB(saved.bytes), MIB(saved.peak));
   sum = L(seen) + fixed + left + L(stuck) + L(dyn_made) + L(dyn_failed);
   for (unsigned i = 0; i < XFSR_C_N; i++)
      sum += L(cmd[i]);
   return sum + L(code.n) + L(saved.n);
#undef MIB
#undef L
}
