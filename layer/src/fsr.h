/* fsr.h - XMX_LAYER_FSR: a fixed 1x1 fragment shading rate for pipelines that have the rate only as dynamic state
 * ("fsr" is Vulkan's fragment shading rate here, VK_KHR_fragment_shading_rate, not AMD's FSR of ffxfg/).
 *
 * vkd3d-proton adds VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR to every pipeline with render targets, because D3D12
 * sets the rate on the command list. ANV compiles the fragment shader of such a pipeline for coarse pixels and runs it
 * that way whatever rate is set at the draw (Mesa 26.3: pipeline_has_coarse_pixel in anv_shader_compile.c, the
 * coarse_pixel key in brw_compile_fs.cpp and jay_prog_data.c, PixelShaderIsPerCoarsePixel in genX_gfx_state.c). That
 * costs GPU time in every pass, most where the shader reads the depth.
 *
 * With XMX_LAYER_FSR=fixed the layer creates such a pipeline without that dynamic state: its rate is then the static
 * default, 1x1 with both combiner operations KEEP, and the driver compiles the ordinary per-pixel shader. The
 * application's handle is this "fixed variant". The layer keeps a copy of the create info, follows the shading rate
 * state of every command buffer, and binds the "dynamic variant" (the pipeline as the application asked for it, created
 * on first need) while the rate in force is not certain to be 1x1 for every fragment. XMX_LAYER_FSR=app leaves
 * everything as the application made it. Unset: fixed for vkd3d-proton on a driver known not to hang the GPU with it,
 * app otherwise (XFSR_DEFAULT_VKD3D and xfsr_driver_known below, engine.h).
 *
 * This file has the parts that need no driver, so that tests/test_fsr.c can run them: the drivers the unset switch
 * acts on (xfsr_driver_known, xfsr_package_driver), the rule (xfsr_rate_is_1x1), what a SPIR-V module says
 * (xfsr_spv_flags), the reading and the copy of a VkGraphicsPipelineCreateInfo (xfsr_classify, xfsr_check, xfsr_save)
 * and the state of a command buffer (xfsr_on_*). layer.c has the hooks, the pipelines and the calls into the driver;
 * docs/dev/how-it-works.md, "Fixed Fragment Shading Rate", has the rules and the reasons. */
#pragma once
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <vulkan/vulkan.h>

/* ---- the switch ---- */
/* What an unset XMX_LAYER_FSR means for vkd3d-proton (an application whose Vulkan engine name is "vkd3d", engine.h):
 * true = fixed, false = app. This line is the only place that decides it. For every other application unset means
 * app, whatever this line says: the mode was measured and device-tested under vkd3d-proton only (Wuthering Waves,
 * XeSS SR + FG 4x, Arc B390, 2026-12-08: the game never left 1x1, about 3% less GPU time in the graphics pipelines).
 * Its rules are the specification's and hold for any application, so XMX_LAYER_FSR=fixed opts another engine in,
 * and XMX_LAYER_FSR=app turns the mode off for vkd3d-proton too. Unset also means app next to this project's
 * patched driver, where the mode was not tested (engine.h; layer.c looks at the driver when a device is created),
 * and on a driver not known to have the fix for a GPU hang at the fixed rate (xfsr_driver_known below). */
#define XFSR_DEFAULT_VKD3D true
/* XMX_LAYER_FSR (read once): xfsr_fixed: it says fixed; xfsr_env_unset: unset or empty; xfsr_env_bad: a value that is
 * neither "fixed" nor "app" (it counts as app), else NULL */
bool xfsr_fixed(void);
bool xfsr_env_unset(void);
const char *xfsr_env_bad(void);
/* The mode for an application with this Vulkan engine name (NULL or "": none given): what the variable says, and
 * while it is unset XFSR_DEFAULT_VKD3D for vkd3d-proton and app for everything else. */
bool xfsr_wanted(const char *engine);

/* ---- the driver: where the unset switch means fixed ----
 * Mesa 26.3.0 to 26.3.2 as released end a fragment shader thread that writes no render target of its own (a shader
 * that discards every pixel, or whose lanes are all demoted) with a plain SEND instead of SENDC (Jay: jay_emit_eot,
 * setup_exit_block), so the thread can retire ahead of the threads before it on the same pixels. Compiled per pixel,
 * as the fixed variants have it, such a shader can hang the render engine (Arc B390: the Black Myth: Wukong benchmark
 * tool about 60 s in, every run; the coarse form of the application's own pipeline does not). So an unset
 * XMX_LAYER_FSR acts only on a driver known not to do that; XMX_LAYER_FSR=fixed acts on any.
 * xfsr_driver_known: whether Mesa's Intel driver with this driverInfo is one: Mesa 26.1 (brw compiles every shader),
 * or one of the package's own drivers (package: xfsr_package_driver) from Mesa 26.3.2 on, which carry
 * patches/mesa-26.3/0010. A Mesa release with Mesa's own fix (dc4d2685f2a, "Backport-to: 26.3") goes into the table
 * in fsr.c once it is out and checked. */
bool xfsr_driver_known(const char *driver_info, bool package);
/* Whether the driver library at driver (the path the process loaded it from) is one of the package's drivers:
 * lib/mesa-<build>/<file> of the package the layer at layer is in (<package>/layer/<file>), as icd/xmx-icd.c loads
 * them. The two lib/ folders are compared as files (device and inode), since Steam's runtime container can show them
 * under other paths. */
bool xfsr_package_driver(const char *driver, const char *layer);
/* why an unset XMX_LAYER_FSR does nothing on a driver xfsr_driver_known does not take, for the log */
#define XFSR_WHY_DRIVER                                                                                               \
   "a driver not known to have the fix for a GPU hang at the fixed rate (Mesa 26.3.0 to 26.3.2 as released lack "    \
   "it); XMX_LAYER_FSR=fixed turns it on"

/* ---- the rule ----
 * True if the fragment shading rate of every fragment is certain to be 1x1 with this pipeline rate (w x h) and these
 * combiner operations: prim = the last pre-rasterization stage may write PrimitiveShadingRateKHR, att = the render pass
 * instance may have a shading rate attachment, strict = the device's fragmentShadingRateStrictMultiplyCombiner. Without
 * a written primitive rate, and without an attachment, that rate is 1x1 (see fsr.c for the clauses). */
bool xfsr_rate_is_1x1(uint32_t w, uint32_t h, VkFragmentShadingRateCombinerOpKHR op0,
                      VkFragmentShadingRateCombinerOpKHR op1, bool prim, bool att, bool strict);

/* ---- what a SPIR-V module says (everything before its first function) ---- */
#define XFSR_SPV_OK 1u          /* SPIR-V the scan could walk */
#define XFSR_SPV_GRAPHICS 2u    /* an entry point of a graphics stage */
#define XFSR_SPV_PRIM_RATE 4u   /* a variable or member decorated BuiltIn PrimitiveShadingRateKHR */
#define XFSR_SPV_XFB 8u         /* an entry point with the Xfb execution mode (transform feedback) */
unsigned xfsr_spv_flags(const uint32_t *code, size_t words);

/* ---- a create info ---- */
/* dynamic states the copy has to know (bits of xfsr_info.dyn) */
enum {
   XFSR_DYN_RATE = 1u << 0,
   XFSR_DYN_VIEWPORT = 1u << 1,              /* VIEWPORT or VIEWPORT_WITH_COUNT: pViewports is ignored */
   XFSR_DYN_SCISSOR = 1u << 2,               /* SCISSOR or SCISSOR_WITH_COUNT: pScissors is ignored */
   XFSR_DYN_VERTEX_INPUT = 1u << 3,          /* pVertexInputState is ignored */
   XFSR_DYN_RASTERIZER_DISCARD = 1u << 4,
   XFSR_DYN_BLEND_ENABLE = 1u << 5,          /* with the next two: pAttachments is ignored */
   XFSR_DYN_BLEND_EQUATION = 1u << 6,
   XFSR_DYN_COLOR_WRITE_MASK = 1u << 7,
};

struct xfsr_info {
   VkPipelineCreateFlags2 flags;             /* VkPipelineCreateFlags2CreateInfo's if chained, else the create info's */
   VkGraphicsPipelineLibraryFlagsEXT lib;    /* the state subsets the create info defines itself (0: only links) */
   uint32_t stages;                          /* the stages it has (0 unless it defines shader state) */
   uint32_t dyn;                             /* XFSR_DYN_* of its dynamic state list */
   bool rate;                                /* it defines pre-rasterization or fragment shader state, so the shading
                                              * rate state is its own */
   bool dyn_rate;                            /* ... as dynamic state */
   bool binary;                              /* created from pipeline binaries (VkPipelineBinaryInfoKHR) */
   const VkPipelineLibraryCreateInfoKHR *libs;                         /* NULL, or with libraryCount > 0 */
   const VkPipelineFragmentShadingRateStateCreateInfoKHR *rate_info;   /* its static rate, NULL if not chained */
   const VkPipelineCreationFeedbackCreateInfo *feedback;
};
void xfsr_classify(const VkGraphicsPipelineCreateInfo *ci, struct xfsr_info *in);

/* why a pipeline with the dynamic shading rate is left as the application made it */
enum xfsr_reason {
   XFSR_OK,
   XFSR_R_ALLOCATOR,        /* it, its layout or a library it links was created with allocation callbacks: the layer
                             * could not create and destroy its variant, or keep what the variant is made from */
   XFSR_R_BINARY,           /* VK_KHR_pipeline_binary: created from binaries, or its data is captured */
   XFSR_R_INDIRECT,         /* VK_PIPELINE_CREATE_2_INDIRECT_BINDABLE_BIT_EXT: bound by the GPU, not by a command */
   XFSR_R_RENDER_PASS,      /* made for a VkRenderPass (the layer follows dynamic rendering only) */
   XFSR_R_STATIC_RATE,      /* a static rate other than 1x1 KEEP KEEP is chained (ignored, but not by this layer) */
   XFSR_R_SAMPLE_SHADING,   /* sampleShadingEnable: the rate is 1x1 anyway and the driver compiles per sample */
   XFSR_R_STRUCT,           /* a structure the copy does not know */
   XFSR_R_HEAP,             /* VK_EXT_descriptor_heap (vkd3d-proton's heap mode): the pipeline's flag, or a descriptor
                             * mapping in a stage, which the copy does not take */
   XFSR_R_NO_CODE,          /* a stage whose SPIR-V the layer does not have (a module identifier, or not understood) */
   XFSR_R_XFB,              /* a stage with transform feedback: no bind is allowed while it is active */
   XFSR_R_PART,             /* linked from a library that was left as made */
   XFSR_R_MEMORY,           /* out of memory for the copy */
   XFSR_R_CAP,              /* what is kept for dynamic variants has reached its cap (layer.c, XMX_LAYER_FSR_KEEP) */
   XFSR_R_N
};
const char *xfsr_reason_name(enum xfsr_reason r);
/* the reasons that need no copy; XFSR_OK: go on with xfsr_save */
enum xfsr_reason xfsr_check(const VkGraphicsPipelineCreateInfo *ci, const struct xfsr_info *in);

/* The shader code of a stage is kept by the caller, not in the copy: get returns what it keeps for the stage (NULL:
 * it has none) and what xfsr_spv_flags said about it, put gives one back. */
struct xfsr_code_ops {
   void *(*get)(void *user, const VkPipelineShaderStageCreateInfo *stage, unsigned *spv_flags);
   void (*put)(void *user, void *code);
   void *user;
};

/* A copy of a create info with everything it points to that the driver reads, for the dynamic variant. Pointers the
 * specification lets the application leave dangling (state the pipeline does not have, or state that is dynamic) are
 * not followed and are NULL in the copy. */
struct xfsr_saved {
   VkGraphicsPipelineCreateInfo ci;   /* the copy: stages without modules (code[]), no creation feedback, not a
                                       * derivative */
   void **code;                       /* per stage, from ops.get */
   uint32_t ncode;
   VkPipeline *libs;                  /* the copy of pLibraries, for the caller to put the dynamic variants in */
   uint32_t nlibs;
   bool prim;                         /* a stage before the rasterizer may write the primitive shading rate */
   size_t bytes;                      /* the copy's memory */
   struct xfsr_code_ops ops;
   VkPipelineCreateFlags2CreateInfo *flags2;   /* the copy of that structure, NULL if none */
   struct xfsr_chunk *chunks;
};
/* NULL and *why set: the pipeline has to be left as made */
struct xfsr_saved *xfsr_save(const VkGraphicsPipelineCreateInfo *ci, const struct xfsr_info *in,
                             const struct xfsr_code_ops *ops, enum xfsr_reason *why);
void xfsr_saved_free(struct xfsr_saved *s);
/* before the copy is used outside the application's own call: no VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED
 * (the variant has to be compiled) and no EARLY_RETURN_ON_FAILURE */
void xfsr_saved_lazy(struct xfsr_saved *s);

/* the fixed variant's dynamic state: the application's without the shading rate (*mem to free; false: out of memory) */
bool xfsr_dyn_fixed(const VkPipelineDynamicStateCreateInfo *app, VkPipelineDynamicStateCreateInfo *out,
                    VkDynamicState **mem);

/* For a create info that is to link other libraries than it names: a copy of its pNext chain up to the
 * VkPipelineLibraryCreateInfoKHR, whose copy has its own array of the libraries (*libs: the application's handles, for
 * the caller to change); behind that structure the chain is the application's. One block, to free() after the call
 * that uses it. NULL: the chain has no such structure, a structure before it is not one whose size the layer knows,
 * or there is no memory (*nomem). */
void *xfsr_relink(const void *chain, VkPipeline **libs, bool *nomem);

/* ---- a command buffer ---- */
enum {
   XFSR_PIPE_STATIC,   /* no graphics pipeline bound, or one with a static rate: the layer has no entry for it */
   XFSR_PIPE_PASS,     /* the dynamic rate, left as the application made it */
   XFSR_PIPE_VAR,      /* the dynamic rate, with a fixed variant (the application's handle) and a dynamic one */
};

struct xfsr_cmd {
   /* vkCmdSetFragmentShadingRateKHR as the application last called it; valid: called since the command buffer was
    * begun and since the last bind of a pipeline with a static rate (which makes the state undefined) */
   VkExtent2D size;
   VkFragmentShadingRateCombinerOpKHR ops[2];
   bool valid;
   bool drv;       /* the driver's shading rate state is the application's (set, and no static rate bound since) */
   bool att;       /* inside a render pass instance that may have a shading rate attachment */
   uint8_t kind;   /* the bound graphics pipeline as the application sees it, XFSR_PIPE_* */
   bool prim;      /* ... may write a primitive shading rate */
   bool dyn;       /* XFSR_PIPE_VAR: the layer has the dynamic variant bound */
};

/* what the layer has to tell the driver: first bind the fixed (1) or the dynamic (2) variant of the bound pipeline
 * (0: nothing; in xfsr_on_bind: 0 = the application's handle), then set the application's shading rate state */
struct xfsr_act {
   uint8_t bind;
   bool set;
};

/* the command buffer is begun or reset; att: a secondary command buffer that continues a render pass instance which
 * may have a shading rate attachment */
void xfsr_cmd_reset(struct xfsr_cmd *c, bool att);
struct xfsr_act xfsr_on_bind(struct xfsr_cmd *c, unsigned kind, bool prim, bool strict);
struct xfsr_act xfsr_on_set(struct xfsr_cmd *c, VkExtent2D size, const VkFragmentShadingRateCombinerOpKHR ops[2],
                            bool strict);
/* a render pass instance began (after the driver's call): att = it has a shading rate attachment, secondary = its
 * contents are secondary command buffers only (then nothing may be bound or set here) */
struct xfsr_act xfsr_on_rendering(struct xfsr_cmd *c, bool att, bool secondary, bool strict);
void xfsr_on_end_rendering(struct xfsr_cmd *c);
/* after vkCmdExecuteCommands, and when the bound pipeline is gone: no pipeline and no dynamic state are defined */
void xfsr_on_execute(struct xfsr_cmd *c);
/* the dynamic variant an action asked for could not be bound: the fixed one still is */
void xfsr_stay_fixed(struct xfsr_cmd *c);

/* ---- counters, for the log ---- */
enum { XFSR_FIXED_COMPLETE, XFSR_FIXED_LIBRARY, XFSR_FIXED_LINKED, XFSR_FIXED_N };
enum { XFSR_C_BIND_FIXED, XFSR_C_BIND_DYN, XFSR_C_BIND_PASS, XFSR_C_TO_DYN, XFSR_C_TO_FIXED, XFSR_C_SET,
       XFSR_C_SET_OTHER, XFSR_C_N };

/* what is kept for dynamic variants: how many, their bytes now and at most */
struct xfsr_kept {
   atomic_uint_fast64_t n, bytes, peak;
};
void xfsr_keep(struct xfsr_kept *k, size_t bytes);
void xfsr_unkeep(struct xfsr_kept *k, size_t bytes);

struct xfsr_stats {
   atomic_uint_fast64_t seen;                 /* graphics pipelines created with the shading rate as dynamic state */
   atomic_uint_fast64_t fixed[XFSR_FIXED_N];  /* ... created as fixed variants */
   atomic_uint_fast64_t left[XFSR_R_N];       /* ... left as made, by reason */
   atomic_uint_fast64_t stuck;                /* ... of those: linked from fixed variants, so 1x1 at any rate */
   atomic_uint_fast64_t dyn_made, dyn_failed, dyn_ns;   /* dynamic variants created / not created, the time it took */
   atomic_uint_fast64_t cmd[XFSR_C_N];        /* binds of fixed and dynamic variants and of pipelines left as made;
                                               * switches of a bound pipeline to its dynamic variant and back; calls of
                                               * vkCmdSetFragmentShadingRateKHR, those not 1x1 KEEP KEEP */
   struct xfsr_kept code, saved;              /* the SPIR-V of shader modules, the create infos */
};
extern struct xfsr_stats xfsr_stats;
/* the counters as one line; returns a number that changes when a counter does */
uint64_t xfsr_stats_line(char *buf, size_t n);
