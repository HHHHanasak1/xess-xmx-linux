/* heaplog.c - XMX_LAYER_HEAP_LOG (heaplog.h): a capture of vkd3d-proton's VK_EXT_descriptor_heap path around the
 * shim's placeholder pipelines, a developer tool (built only with XMX_LAYER_TOOLS=1, tools.h). Nothing here runs unless
 * the variable is set.
 *
 * What it records, all in the layer's log ("heap:" lines):
 *  - the device: whether the application enabled VK_EXT_descriptor_heap, the driver's descriptor heap properties and
 *    descriptor sizes;
 *  - every placeholder pipeline created in heap mode (kernels and the self-test): create flags and flags2, the pNext
 *    chains of the create info and of the stage, the resources its SPIR-V declares (set/binding), every entry of the
 *    stage's VkShaderDescriptorSetAndBindingMappingInfoEXT, the push data bytes those entries read, and - when the
 *    kernel is in the layer's cache already - its surfaces (binding-table index, descriptor table, element) with the
 *    mapping each one would go through;
 *  - per command buffer: the last vkCmdBindResourceHeapEXT / vkCmdBindSamplerHeapEXT and a copy of the push data
 *    (vkCmdPushDataEXT); before each dispatch of a placeholder pipeline (the first XMX_LAYER_HEAP_LOG_N per kernel,
 *    default 50) the heaps, the push data commands since the previous dispatch, all push data written so far, and per
 *    surface its heap index, byte offset and address; for the first XMX_LAYER_HEAP_LOG_DESC (default 4) dispatches
 *    also the 64-byte descriptors there, read through the heap buffer's host mapping when the application mapped it
 *    (vkCreateBuffer with the descriptor heap usage, vkBindBufferMemory*, vkGetBufferDeviceAddress*, vkMapMemory*).
 * Push data is printed as 32-bit little-endian words; "--------" = a word never written in this command buffer. */
#define _GNU_SOURCE
#include "heaplog.h"

#include <inttypes.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>

#include "cmk.h"
#include "map.h"

#define DKEY(h) ((uint64_t)(uintptr_t)(*(void **)(h)))
#define HKEY(h) ((uint64_t)(h))
#define PUSH_MAX 256   /* the push data a command buffer keeps (ANV: maxPushDataSize = 256) */
#define RING 8         /* push data commands kept between two dispatches */
#define MAXMAP 128     /* mapping entries kept per pipeline */
#define MAXSURF 24
#define MAXBUF 64      /* descriptor heap buffers tracked per device */
#define MAXDEV 4

/* ---- settings, log ---- */
static once_flag cfg_once = ONCE_FLAG_INIT;
static int cfg_mode;
static unsigned cfg_dispatches = 50, cfg_desc = 4;
static xhl_log_fn log_line;

static void
cfg_init(void)
{
   const char *e = getenv("XMX_LAYER_HEAP_LOG");
   cfg_mode = !e || !*e || !strcmp(e, "0") ? 0 : e[0] == '2' ? 2 : 1;
   const char *n = getenv("XMX_LAYER_HEAP_LOG_N");
   if (n && *n)
      cfg_dispatches = (unsigned)strtoul(n, NULL, 0);
   const char *d = getenv("XMX_LAYER_HEAP_LOG_DESC");
   if (d && *d)
      cfg_desc = (unsigned)strtoul(d, NULL, 0);
}

int
xhl_mode(void)
{
   call_once(&cfg_once, cfg_init);
   return cfg_mode;
}

void
xhl_set_log(xhl_log_fn log)
{
   log_line = log;
}

/* one log line, built piece by piece */
struct line {
   char s[8192];
   size_t n;
};

static void __attribute__((format(printf, 2, 3)))
ap(struct line *l, const char *fmt, ...)
{
   if (l->n >= sizeof(l->s) - 1)
      return;
   va_list a;
   va_start(a, fmt);
   int k = vsnprintf(l->s + l->n, sizeof(l->s) - l->n, fmt, a);
   va_end(a);
   if (k > 0)
      l->n = l->n + (size_t)k < sizeof(l->s) ? l->n + (size_t)k : sizeof(l->s) - 1;
}

static void
emit(struct line *l)
{
   if (log_line)
      log_line(l->s);
   else
      fprintf(stderr, "xmx-layer heap: %s\n", l->s);
   l->n = 0;
   l->s[0] = 0;
}

static void __attribute__((format(printf, 1, 2)))
hlog(const char *fmt, ...)
{
   struct line l = { .n = 0 };
   l.s[0] = 0;
   ap(&l, "heap: ");
   va_list a;
   va_start(a, fmt);
   int k = vsnprintf(l.s + l.n, sizeof(l.s) - l.n, fmt, a);
   va_end(a);
   if (k > 0)
      l.n = l.n + (size_t)k < sizeof(l.s) ? l.n + (size_t)k : sizeof(l.s) - 1;
   emit(&l);
}

/* n bytes as 32-bit little-endian words (a tail of 1-3 bytes as bytes) */
static void
words(struct line *l, const uint8_t *p, const uint8_t *written, size_t n)
{
   size_t i = 0;
   for (; i + 4 <= n; i += 4) {
      if (written && !(written[i] | written[i + 1] | written[i + 2] | written[i + 3])) {
         ap(l, " --------");
         continue;
      }
      uint32_t v;
      memcpy(&v, p + i, 4);
      ap(l, " %08x", v);
   }
   for (; i < n; i++)
      ap(l, " %02x", p[i]);
}

/* ---- state ---- */
struct hmem {
   uint8_t *ptr;          /* host address of memory offset `off` */
   VkDeviceSize off, size;
};

struct hbuf {
   VkBuffer buf;
   VkDeviceSize size, memoff;
   VkDeviceMemory mem;
   VkDeviceAddress va;
};

struct xheaplog {
   VkDevice device;
   uint64_t key;
   bool heap_ext;
   struct xmx_dev_info info;
   PFN_vkCmdBindResourceHeapEXT CmdBindResourceHeapEXT;
   PFN_vkCmdBindSamplerHeapEXT CmdBindSamplerHeapEXT;
   PFN_vkCmdPushDataEXT CmdPushDataEXT;
   PFN_vkCreateBuffer CreateBuffer;
   PFN_vkDestroyBuffer DestroyBuffer;
   PFN_vkBindBufferMemory BindBufferMemory;
   PFN_vkBindBufferMemory2 BindBufferMemory2, BindBufferMemory2KHR;
   PFN_vkGetBufferDeviceAddress GetBufferDeviceAddress, GetBufferDeviceAddressKHR, GetBufferDeviceAddressEXT;
   PFN_vkMapMemory MapMemory;
   PFN_vkMapMemory2 MapMemory2, MapMemory2KHR;
   PFN_vkUnmapMemory UnmapMemory;
   PFN_vkUnmapMemory2 UnmapMemory2, UnmapMemory2KHR;
   PFN_vkFreeMemory FreeMemory;
   pthread_mutex_t mtx;   /* bufs */
   struct hbuf bufs[MAXBUF];
   unsigned nbufs;
   struct xmap mems;      /* VkDeviceMemory -> struct hmem, while mapped */
   atomic_uint pushes, res_binds, smp_binds, ph_dispatches, pipes;
};

/* dispatches per kernel hash, shared by the pipelines of one kernel */
struct hcount {
   char hash[17];
   atomic_uint n;
};
static struct hcount counts[512];
static unsigned ncounts;
static pthread_mutex_t counts_mtx = PTHREAD_MUTEX_INITIALIZER;

struct hpipe {
   struct xheaplog *h;    /* first: purged with its device */
   VkPipeline p;
   char kind[16], hash[17];
   struct hcount *count;
   uint32_t nmap;
   VkDescriptorSetAndBindingMappingEXT map[MAXMAP];   /* pointers inside (embedded samplers) not kept */
   bool cml;
   uint32_t nsurf, sampler, bti[MAXSURF], tidx[MAXSURF], elem[MAXSURF];
};

struct hcmd {
   struct xheaplog *h;    /* first: purged with its device */
   VkCommandBuffer cb;
   VkPipeline bound;      /* a placeholder pipeline (struct hpipe in `pipes`), or none */
   bool res_set, smp_set;
   VkDeviceAddress res_va, smp_va;
   VkDeviceSize res_size, res_roff, res_rsize, smp_size, smp_roff, smp_rsize;
   unsigned res_binds, smp_binds, npush, ndisp;
   uint8_t push[PUSH_MAX], written[PUSH_MAX];
   uint32_t push_hi;      /* bytes [0, push_hi) hold every byte written */
   struct {
      uint32_t off, size;
      uint8_t data[PUSH_MAX];
   } ring[RING];
   unsigned nring, ring_lost;
};

/* read without a lock (every push data command looks its device up), written under devs_mtx */
static _Atomic(struct xheaplog *) devs[MAXDEV];
static pthread_mutex_t devs_mtx = PTHREAD_MUTEX_INITIALIZER;
static struct xmap pipes, cmds;
static once_flag maps_once = ONCE_FLAG_INIT;
static void
maps_init(void)
{
   xmap_init(&pipes);
   xmap_init(&cmds);
}

static struct xheaplog *
hl_of(const void *handle)
{
   if (!handle)
      return NULL;
   const uint64_t k = DKEY(handle);
   for (unsigned i = 0; i < MAXDEV; i++) {
      struct xheaplog *h = atomic_load_explicit(&devs[i], memory_order_acquire);
      if (h && h->key == k)
         return h;
   }
   return NULL;
}

static struct hcmd *
cmd_get(VkCommandBuffer cb, struct xheaplog *h)
{
   struct hcmd *c = xmap_get(&cmds, HKEY(cb));
   if (c || !h)
      return c;
   c = calloc(1, sizeof(*c));
   if (!c)
      return NULL;
   c->h = h;
   c->cb = cb;
   xmap_put(&cmds, HKEY(cb), c);
   return c;
}

static struct hcount *
count_of(const char *hash)
{
   pthread_mutex_lock(&counts_mtx);
   struct hcount *c = NULL;
   for (unsigned i = 0; i < ncounts && !c; i++)
      if (!strcmp(counts[i].hash, hash))
         c = &counts[i];
   if (!c && ncounts < sizeof(counts) / sizeof(counts[0])) {
      c = &counts[ncounts++];
      snprintf(c->hash, sizeof(c->hash), "%s", hash);
   }
   if (!c)
      c = &counts[ncounts - 1];   /* table full: shared */
   pthread_mutex_unlock(&counts_mtx);
   return c;
}

/* ---- names ---- */
static const char *
stype_name(VkStructureType t)
{
   switch ((int)t) {
   case VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO: return "PipelineCreateFlags2";
   case VK_STRUCTURE_TYPE_PIPELINE_BINARY_INFO_KHR: return "PipelineBinaryInfo";
   case VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO: return "PipelineCreationFeedback";
   case VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO: return "PipelineRobustness";
   case VK_STRUCTURE_TYPE_SHADER_DESCRIPTOR_SET_AND_BINDING_MAPPING_INFO_EXT: return "ShaderDescriptorSetAndBindingMappingInfo";
   case VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO: return "RequiredSubgroupSize";
   case VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT: return "ModuleIdentifier";
   case VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO: return "ShaderModuleCreateInfo";
   case VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT: return "DebugUtilsObjectName";
   case VK_STRUCTURE_TYPE_OPAQUE_CAPTURE_DATA_CREATE_INFO_EXT: return "OpaqueCaptureData";
   default: return NULL;
   }
}

static void
chain(struct line *l, const void *pnext)
{
   ap(l, "[");
   int i = 0;
   for (const VkBaseInStructure *s = pnext; s && i < 16; s = s->pNext, i++) {
      const char *n = stype_name(s->sType);
      if (n)
         ap(l, "%s%s (%d)", i ? ", " : "", n, (int)s->sType);
      else
         ap(l, "%s%d", i ? ", " : "", (int)s->sType);
   }
   ap(l, "]");
}

static const char *
source_name(VkDescriptorMappingSourceEXT s)
{
   static const char *n[] = { "HEAP_WITH_CONSTANT_OFFSET", "HEAP_WITH_PUSH_INDEX", "HEAP_WITH_INDIRECT_INDEX",
                              "HEAP_WITH_INDIRECT_INDEX_ARRAY", "RESOURCE_HEAP_DATA", "PUSH_DATA", "PUSH_ADDRESS",
                              "INDIRECT_ADDRESS", "HEAP_WITH_SHADER_RECORD_INDEX", "SHADER_RECORD_DATA",
                              "SHADER_RECORD_ADDRESS" };
   return (unsigned)s < sizeof(n) / sizeof(n[0]) ? n[s] : "?";
}

static void
mask_names(struct line *l, VkSpirvResourceTypeFlagsEXT m)
{
   if (m == VK_SPIRV_RESOURCE_TYPE_ALL_EXT) {
      ap(l, "ALL");
      return;
   }
   static const char *n[] = { "sampler", "sampled_image", "ro_image", "rw_image", "combined", "ubo", "ro_ssbo",
                              "rw_ssbo", "accel", "tensor" };
   int first = 1;
   for (unsigned b = 0; b < sizeof(n) / sizeof(n[0]); b++)
      if (m & (1u << b)) {
         ap(l, "%s%s", first ? "" : "|", n[b]);
         first = 0;
      }
   if (first)
      ap(l, "%#x", m);
}

static void
sampler_info(struct line *l, const VkSamplerCreateInfo *s)
{
   if (!s) {
      ap(l, "none");
      return;
   }
   ap(l, "{mag %d min %d mip %d, address %d/%d/%d, lod bias %g, aniso %d (%g), compare %d (op %d), lod %g..%g, "
         "border %d, unnormalized %d, flags %#x%s}",
      s->magFilter, s->minFilter, s->mipmapMode, s->addressModeU, s->addressModeV, s->addressModeW,
      (double)s->mipLodBias, s->anisotropyEnable, (double)s->maxAnisotropy, s->compareEnable, s->compareOp,
      (double)s->minLod, (double)s->maxLod, s->borderColor, s->unnormalizedCoordinates, s->flags,
      s->pNext ? ", pNext" : "");
}

/* the push data bytes a mapping reads: [*lo, *hi) widened */
static void
push_use(const VkDescriptorSetAndBindingMappingEXT *m, uint32_t *lo, uint32_t *hi)
{
#define USE(off, n) do { uint32_t o_ = (off); if (o_ < *lo) *lo = o_; if (o_ + (n) > *hi) *hi = o_ + (n); } while (0)
   const VkDescriptorMappingSourceDataEXT *d = &m->sourceData;
   switch (m->source) {
   case VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_PUSH_INDEX_EXT:
      USE(d->pushIndex.pushOffset, 4);
      if (m->resourceMask & (VK_SPIRV_RESOURCE_TYPE_COMBINED_SAMPLED_IMAGE_BIT_EXT))
         USE(d->pushIndex.samplerPushOffset, 4);
      break;
   case VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_INDIRECT_INDEX_EXT:
      USE(d->indirectIndex.pushOffset, 8);
      break;
   case VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_INDIRECT_INDEX_ARRAY_EXT:
      USE(d->indirectIndexArray.pushOffset, 8);
      break;
   case VK_DESCRIPTOR_MAPPING_SOURCE_RESOURCE_HEAP_DATA_EXT:
      USE(d->heapData.pushOffset, 4);
      break;
   case VK_DESCRIPTOR_MAPPING_SOURCE_PUSH_DATA_EXT:
      USE(d->pushDataOffset, 4);   /* a uniform buffer from there on; its length is the shader's */
      break;
   case VK_DESCRIPTOR_MAPPING_SOURCE_PUSH_ADDRESS_EXT:
      USE(d->pushAddressOffset, 8);
      break;
   case VK_DESCRIPTOR_MAPPING_SOURCE_INDIRECT_ADDRESS_EXT:
      USE(d->indirectAddress.pushOffset, 8);
      break;
   default:
      break;
   }
#undef USE
}

static void
mapping(struct line *l, unsigned i, const VkDescriptorSetAndBindingMappingEXT *m)
{
   ap(l, "heap:   map[%u] set %u bindings %u+", i, m->descriptorSet, m->firstBinding);
   if (m->bindingCount == UINT32_MAX)
      ap(l, "ALL");
   else
      ap(l, "%u", m->bindingCount);
   ap(l, " mask ");
   mask_names(l, m->resourceMask);
   ap(l, " %s:", source_name(m->source));
   const VkDescriptorMappingSourceDataEXT *d = &m->sourceData;
   switch (m->source) {
   case VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_CONSTANT_OFFSET_EXT:
      ap(l, " heapOffset %u heapArrayStride %u samplerHeapOffset %u samplerHeapArrayStride %u embedded sampler ",
         d->constantOffset.heapOffset, d->constantOffset.heapArrayStride, d->constantOffset.samplerHeapOffset,
         d->constantOffset.samplerHeapArrayStride);
      sampler_info(l, d->constantOffset.pEmbeddedSampler);
      break;
   case VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_PUSH_INDEX_EXT:
      ap(l, " heapOffset %u pushOffset %u heapIndexStride %u heapArrayStride %u useCombinedImageSamplerIndex %u "
            "samplerHeapOffset %u samplerPushOffset %u samplerHeapIndexStride %u samplerHeapArrayStride %u "
            "embedded sampler ",
         d->pushIndex.heapOffset, d->pushIndex.pushOffset, d->pushIndex.heapIndexStride, d->pushIndex.heapArrayStride,
         d->pushIndex.useCombinedImageSamplerIndex, d->pushIndex.samplerHeapOffset, d->pushIndex.samplerPushOffset,
         d->pushIndex.samplerHeapIndexStride, d->pushIndex.samplerHeapArrayStride);
      sampler_info(l, d->pushIndex.pEmbeddedSampler);
      break;
   case VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_INDIRECT_INDEX_EXT:
      ap(l, " heapOffset %u pushOffset %u addressOffset %u heapIndexStride %u heapArrayStride %u "
            "useCombinedImageSamplerIndex %u samplerHeapOffset %u samplerPushOffset %u samplerAddressOffset %u "
            "samplerHeapIndexStride %u samplerHeapArrayStride %u embedded sampler ",
         d->indirectIndex.heapOffset, d->indirectIndex.pushOffset, d->indirectIndex.addressOffset,
         d->indirectIndex.heapIndexStride, d->indirectIndex.heapArrayStride,
         d->indirectIndex.useCombinedImageSamplerIndex, d->indirectIndex.samplerHeapOffset,
         d->indirectIndex.samplerPushOffset, d->indirectIndex.samplerAddressOffset,
         d->indirectIndex.samplerHeapIndexStride, d->indirectIndex.samplerHeapArrayStride);
      sampler_info(l, d->indirectIndex.pEmbeddedSampler);
      break;
   case VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_INDIRECT_INDEX_ARRAY_EXT:
      ap(l, " heapOffset %u pushOffset %u addressOffset %u heapIndexStride %u useCombinedImageSamplerIndex %u "
            "samplerHeapOffset %u samplerPushOffset %u samplerAddressOffset %u samplerHeapIndexStride %u "
            "embedded sampler ",
         d->indirectIndexArray.heapOffset, d->indirectIndexArray.pushOffset, d->indirectIndexArray.addressOffset,
         d->indirectIndexArray.heapIndexStride, d->indirectIndexArray.useCombinedImageSamplerIndex,
         d->indirectIndexArray.samplerHeapOffset, d->indirectIndexArray.samplerPushOffset,
         d->indirectIndexArray.samplerAddressOffset, d->indirectIndexArray.samplerHeapIndexStride);
      sampler_info(l, d->indirectIndexArray.pEmbeddedSampler);
      break;
   case VK_DESCRIPTOR_MAPPING_SOURCE_RESOURCE_HEAP_DATA_EXT:
      ap(l, " heapOffset %u pushOffset %u", d->heapData.heapOffset, d->heapData.pushOffset);
      break;
   case VK_DESCRIPTOR_MAPPING_SOURCE_PUSH_DATA_EXT:
      ap(l, " pushDataOffset %u", d->pushDataOffset);
      break;
   case VK_DESCRIPTOR_MAPPING_SOURCE_PUSH_ADDRESS_EXT:
      ap(l, " pushAddressOffset %u", d->pushAddressOffset);
      break;
   case VK_DESCRIPTOR_MAPPING_SOURCE_INDIRECT_ADDRESS_EXT:
      ap(l, " pushOffset %u addressOffset %u", d->indirectAddress.pushOffset, d->indirectAddress.addressOffset);
      break;
   case VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_SHADER_RECORD_INDEX_EXT:
      ap(l, " heapOffset %u shaderRecordOffset %u heapIndexStride %u heapArrayStride %u",
         d->shaderRecordIndex.heapOffset, d->shaderRecordIndex.shaderRecordOffset,
         d->shaderRecordIndex.heapIndexStride, d->shaderRecordIndex.heapArrayStride);
      break;
   case VK_DESCRIPTOR_MAPPING_SOURCE_SHADER_RECORD_DATA_EXT:
      ap(l, " shaderRecordDataOffset %u", d->shaderRecordDataOffset);
      break;
   case VK_DESCRIPTOR_MAPPING_SOURCE_SHADER_RECORD_ADDRESS_EXT:
      ap(l, " shaderRecordAddressOffset %u", d->shaderRecordAddressOffset);
      break;
   default:
      break;
   }
   if (m->pNext)
      ap(l, " (pNext %d)", (int)((const VkBaseInStructure *)m->pNext)->sType);
}

/* ---- device ---- */
struct xheaplog *
xhl_create(VkDevice device, VkPhysicalDevice phys, PFN_vkGetDeviceProcAddr gdpa,
           PFN_vkGetPhysicalDeviceProperties2 props2, PFN_vkGetPhysicalDeviceDescriptorSizeEXT desc_size,
           const VkDeviceCreateInfo *ci, const struct xmx_dev_info *info)
{
   if (!xhl_mode())
      return NULL;
   call_once(&maps_once, maps_init);
   struct xheaplog *h = calloc(1, sizeof(*h));
   if (!h)
      return NULL;
   h->device = device;
   h->key = DKEY(device);
   h->info = *info;
   pthread_mutex_init(&h->mtx, NULL);
   xmap_init(&h->mems);
#define G(n) h->n = (PFN_vk##n)gdpa(device, "vk" #n)
   G(CmdBindResourceHeapEXT); G(CmdBindSamplerHeapEXT); G(CmdPushDataEXT); G(CreateBuffer); G(DestroyBuffer);
   G(BindBufferMemory); G(BindBufferMemory2); G(GetBufferDeviceAddress); G(MapMemory); G(MapMemory2);
   G(UnmapMemory); G(UnmapMemory2); G(FreeMemory);
#undef G
   h->BindBufferMemory2KHR = (PFN_vkBindBufferMemory2)gdpa(device, "vkBindBufferMemory2KHR");
   h->GetBufferDeviceAddressKHR = (PFN_vkGetBufferDeviceAddress)gdpa(device, "vkGetBufferDeviceAddressKHR");
   h->GetBufferDeviceAddressEXT = (PFN_vkGetBufferDeviceAddress)gdpa(device, "vkGetBufferDeviceAddressEXT");
   h->MapMemory2KHR = (PFN_vkMapMemory2)gdpa(device, "vkMapMemory2KHR");
   h->UnmapMemory2KHR = (PFN_vkUnmapMemory2)gdpa(device, "vkUnmapMemory2KHR");

   struct line l = { .n = 0 };
   l.s[0] = 0;
   ap(&l, "heap: capture mode %d (placeholder pipelines in heap mode are logged%s); the first %u dispatches per kernel, "
          "descriptor bytes for the first %u; extensions enabled by the application:",
      cfg_mode, cfg_mode >= 2 ? ", the self-test is answered in heap mode even where the layer does not serve it" : "",
      cfg_dispatches, cfg_desc);
   for (uint32_t i = 0; i < ci->enabledExtensionCount; i++) {
      const char *e = ci->ppEnabledExtensionNames[i];
      if (!strcmp(e, "VK_EXT_descriptor_heap"))
         h->heap_ext = true;
      if (strstr(e, "descriptor") || strstr(e, "push_descriptor") || strstr(e, "mutable") ||
          strstr(e, "pipeline_binary") || strstr(e, "maintenance") || strstr(e, "untyped"))
         ap(&l, " %s", e);
   }
   emit(&l);
   for (const VkBaseInStructure *s = ci->pNext; s; s = s->pNext)
      if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_HEAP_FEATURES_EXT) {
         const VkPhysicalDeviceDescriptorHeapFeaturesEXT *f = (const void *)s;
         hlog("device: VkPhysicalDeviceDescriptorHeapFeaturesEXT descriptorHeap %u descriptorHeapCaptureReplay %u",
              f->descriptorHeap, f->descriptorHeapCaptureReplay);
      }
   if (props2) {
      VkPhysicalDeviceDescriptorHeapPropertiesEXT hp = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_HEAP_PROPERTIES_EXT };
      VkPhysicalDeviceProperties2 p2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &hp };
      props2(phys, &p2);
      hlog("device: VK_EXT_descriptor_heap %s by the application; samplerHeapAlignment %" PRIu64
           " resourceHeapAlignment %" PRIu64 " maxSamplerHeapSize %#" PRIx64 " maxResourceHeapSize %#" PRIx64
           " minSamplerHeapReservedRange %" PRIu64 " minSamplerHeapReservedRangeWithEmbedded %" PRIu64
           " minResourceHeapReservedRange %" PRIu64 " samplerDescriptorSize %" PRIu64 " imageDescriptorSize %" PRIu64
           " bufferDescriptorSize %" PRIu64 " samplerDescriptorAlignment %" PRIu64 " imageDescriptorAlignment %" PRIu64
           " bufferDescriptorAlignment %" PRIu64 " maxPushDataSize %" PRIu64 " imageCaptureReplayOpaqueDataSize %zu"
           " maxDescriptorHeapEmbeddedSamplers %u samplerYcbcrConversionCount %u sparse %u protected %u",
           h->heap_ext ? "ENABLED" : "not enabled", (uint64_t)hp.samplerHeapAlignment,
           (uint64_t)hp.resourceHeapAlignment, (uint64_t)hp.maxSamplerHeapSize, (uint64_t)hp.maxResourceHeapSize,
           (uint64_t)hp.minSamplerHeapReservedRange, (uint64_t)hp.minSamplerHeapReservedRangeWithEmbedded,
           (uint64_t)hp.minResourceHeapReservedRange, (uint64_t)hp.samplerDescriptorSize,
           (uint64_t)hp.imageDescriptorSize, (uint64_t)hp.bufferDescriptorSize, (uint64_t)hp.samplerDescriptorAlignment,
           (uint64_t)hp.imageDescriptorAlignment, (uint64_t)hp.bufferDescriptorAlignment, (uint64_t)hp.maxPushDataSize,
           hp.imageCaptureReplayOpaqueDataSize, hp.maxDescriptorHeapEmbeddedSamplers, hp.samplerYcbcrConversionCount,
           hp.sparseDescriptorHeaps, hp.protectedDescriptorHeaps);
   }
   if (desc_size) {
      static const VkDescriptorType t[] = { VK_DESCRIPTOR_TYPE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                            VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                            VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,
                                            VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                            VK_DESCRIPTOR_TYPE_STORAGE_BUFFER };
      ap(&l, "heap: device: descriptor sizes (type: bytes):");
      for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++)
         ap(&l, " %d: %" PRIu64, t[i], (uint64_t)desc_size(phys, t[i]));
      emit(&l);
   }
   pthread_mutex_lock(&devs_mtx);
   bool put = false;
   for (unsigned i = 0; i < MAXDEV && !put; i++)
      if (!atomic_load(&devs[i])) {
         atomic_store_explicit(&devs[i], h, memory_order_release);
         put = true;
      }
   pthread_mutex_unlock(&devs_mtx);
   if (!put) {
      hlog("device: more than %u devices, this one is not captured", MAXDEV);
      free(h);
      return NULL;
   }
   return h;
}

static int of_hl(void *v, void *u) { return *(struct xheaplog **)v == u; }
static void free_it(void *v, void *u) { (void)u; free(v); }
static int any(void *v, void *u) { (void)v; (void)u; return 1; }

void
xhl_destroy(struct xheaplog *h)
{
   if (!h)
      return;
   hlog("device destroyed: %u placeholder pipelines, %u placeholder dispatches, %u push data commands, %u resource / "
        "%u sampler heap binds", atomic_load(&h->pipes), atomic_load(&h->ph_dispatches), atomic_load(&h->pushes),
        atomic_load(&h->res_binds), atomic_load(&h->smp_binds));
   pthread_mutex_lock(&counts_mtx);
   for (unsigned i = 0; i < ncounts; i++)
      hlog("   kernel %s: %u dispatches", counts[i].hash, atomic_load(&counts[i].n));
   pthread_mutex_unlock(&counts_mtx);
   pthread_mutex_lock(&devs_mtx);
   for (unsigned i = 0; i < MAXDEV; i++)
      if (atomic_load(&devs[i]) == h)
         atomic_store(&devs[i], NULL);
   pthread_mutex_unlock(&devs_mtx);
   xmap_take_if(&pipes, of_hl, free_it, h);
   xmap_take_if(&cmds, of_hl, free_it, h);
   xmap_take_if(&h->mems, any, free_it, NULL);
   free(h->mems.keys);
   free(h->mems.vals);
   pthread_mutex_destroy(&h->mtx);
   free(h);
}

/* ---- the heap buffers' host addresses ---- */
static struct hbuf *
buf_find(struct xheaplog *h, VkBuffer b)
{
   for (unsigned i = 0; i < h->nbufs; i++)
      if (h->bufs[i].buf == b)
         return &h->bufs[i];
   return NULL;
}

/* host address of [va, va + n) inside a descriptor heap buffer the application has mapped; NULL otherwise */
static const uint8_t *
host_of(struct xheaplog *h, VkDeviceAddress va, VkDeviceSize n)
{
   const uint8_t *p = NULL;
   pthread_mutex_lock(&h->mtx);
   for (unsigned i = 0; i < h->nbufs && !p; i++) {
      const struct hbuf *b = &h->bufs[i];
      if (!b->va || !b->mem || va < b->va || va + n > b->va + b->size)
         continue;
      const struct hmem *m = xmap_get(&h->mems, HKEY(b->mem));
      if (!m)
         break;
      const VkDeviceSize mo = b->memoff + (va - b->va);
      if (mo >= m->off && (m->size == VK_WHOLE_SIZE || mo + n <= m->off + m->size))
         p = m->ptr + (mo - m->off);
      break;
   }
   pthread_mutex_unlock(&h->mtx);
   return p;
}

static void
mem_mapped(struct xheaplog *h, VkDeviceMemory mem, void *ptr, VkDeviceSize off, VkDeviceSize size)
{
   struct hmem *m = malloc(sizeof(*m));
   if (!m)
      return;
   m->ptr = ptr;
   m->off = off;
   m->size = size;
   free(xmap_take(&h->mems, HKEY(mem)));
   xmap_put(&h->mems, HKEY(mem), m);
}

static void
mem_gone(struct xheaplog *h, VkDeviceMemory mem)
{
   if (mem)
      free(xmap_take(&h->mems, HKEY(mem)));
}

static VKAPI_ATTR VkResult VKAPI_CALL
h_CreateBuffer(VkDevice device, const VkBufferCreateInfo *ci, const VkAllocationCallbacks *alloc, VkBuffer *out)
{
   struct xheaplog *h = hl_of(device);
   VkResult r = h->CreateBuffer(device, ci, alloc, out);
   if (r != VK_SUCCESS)
      return r;
   uint64_t usage = ci->usage;
   for (const VkBaseInStructure *s = ci->pNext; s; s = s->pNext)
      if (s->sType == VK_STRUCTURE_TYPE_BUFFER_USAGE_FLAGS_2_CREATE_INFO)
         usage = ((const VkBufferUsageFlags2CreateInfo *)s)->usage;
   if (!(usage & VK_BUFFER_USAGE_2_DESCRIPTOR_HEAP_BIT_EXT))
      return r;
   pthread_mutex_lock(&h->mtx);
   bool kept = h->nbufs < MAXBUF;
   if (kept)
      h->bufs[h->nbufs++] = (struct hbuf){ .buf = *out, .size = ci->size };
   pthread_mutex_unlock(&h->mtx);
   hlog("descriptor heap buffer %#" PRIx64 ": %" PRIu64 " bytes, usage %#" PRIx64 "%s", HKEY(*out),
        (uint64_t)ci->size, usage, kept ? "" : " (not tracked: too many)");
   return r;
}

static VKAPI_ATTR void VKAPI_CALL
h_DestroyBuffer(VkDevice device, VkBuffer b, const VkAllocationCallbacks *alloc)
{
   struct xheaplog *h = hl_of(device);
   pthread_mutex_lock(&h->mtx);
   struct hbuf *e = b ? buf_find(h, b) : NULL;
   if (e)
      *e = h->bufs[--h->nbufs];
   pthread_mutex_unlock(&h->mtx);
   h->DestroyBuffer(device, b, alloc);
}

static void
buf_bound(struct xheaplog *h, VkBuffer b, VkDeviceMemory mem, VkDeviceSize off)
{
   pthread_mutex_lock(&h->mtx);
   struct hbuf *e = buf_find(h, b);
   if (e) {
      e->mem = mem;
      e->memoff = off;
   }
   pthread_mutex_unlock(&h->mtx);
}

static VKAPI_ATTR VkResult VKAPI_CALL
h_BindBufferMemory(VkDevice device, VkBuffer b, VkDeviceMemory mem, VkDeviceSize off)
{
   struct xheaplog *h = hl_of(device);
   VkResult r = h->BindBufferMemory(device, b, mem, off);
   if (r == VK_SUCCESS)
      buf_bound(h, b, mem, off);
   return r;
}

#define BIND2(name)                                                                                                    \
   static VKAPI_ATTR VkResult VKAPI_CALL                                                                               \
   h_##name(VkDevice device, uint32_t n, const VkBindBufferMemoryInfo *bi)                                             \
   {                                                                                                                   \
      struct xheaplog *h = hl_of(device);                                                                              \
      VkResult r = h->name(device, n, bi);                                                                             \
      if (r == VK_SUCCESS)                                                                                             \
         for (uint32_t i = 0; i < n; i++)                                                                              \
            buf_bound(h, bi[i].buffer, bi[i].memory, bi[i].memoryOffset);                                              \
      return r;                                                                                                        \
   }
BIND2(BindBufferMemory2)
BIND2(BindBufferMemory2KHR)

static void
buf_address(struct xheaplog *h, VkBuffer b, VkDeviceAddress va)
{
   pthread_mutex_lock(&h->mtx);
   struct hbuf *e = buf_find(h, b);
   const bool first = e && !e->va;
   VkDeviceSize size = e ? e->size : 0;
   if (e)
      e->va = va;
   pthread_mutex_unlock(&h->mtx);
   if (first)
      hlog("descriptor heap buffer %#" PRIx64 ": address %#" PRIx64 " .. %#" PRIx64, HKEY(b), (uint64_t)va,
           (uint64_t)(va + size));
}

#define ADDR(name)                                                                                                     \
   static VKAPI_ATTR VkDeviceAddress VKAPI_CALL                                                                        \
   h_##name(VkDevice device, const VkBufferDeviceAddressInfo *info)                                                    \
   {                                                                                                                   \
      struct xheaplog *h = hl_of(device);                                                                              \
      VkDeviceAddress va = h->name(device, info);                                                                      \
      if (va && info)                                                                                                  \
         buf_address(h, info->buffer, va);                                                                             \
      return va;                                                                                                       \
   }
ADDR(GetBufferDeviceAddress)
ADDR(GetBufferDeviceAddressKHR)
ADDR(GetBufferDeviceAddressEXT)

static VKAPI_ATTR VkResult VKAPI_CALL
h_MapMemory(VkDevice device, VkDeviceMemory mem, VkDeviceSize off, VkDeviceSize size, VkMemoryMapFlags flags,
            void **pp)
{
   struct xheaplog *h = hl_of(device);
   VkResult r = h->MapMemory(device, mem, off, size, flags, pp);
   if (r == VK_SUCCESS && pp && *pp)
      mem_mapped(h, mem, *pp, off, size);
   return r;
}

#define MAP2(name)                                                                                                     \
   static VKAPI_ATTR VkResult VKAPI_CALL                                                                               \
   h_##name(VkDevice device, const VkMemoryMapInfo *mi, void **pp)                                                     \
   {                                                                                                                   \
      struct xheaplog *h = hl_of(device);                                                                              \
      VkResult r = h->name(device, mi, pp);                                                                            \
      if (r == VK_SUCCESS && mi && pp && *pp)                                                                          \
         mem_mapped(h, mi->memory, *pp, mi->offset, mi->size);                                                         \
      return r;                                                                                                        \
   }
MAP2(MapMemory2)
MAP2(MapMemory2KHR)

static VKAPI_ATTR void VKAPI_CALL
h_UnmapMemory(VkDevice device, VkDeviceMemory mem)
{
   struct xheaplog *h = hl_of(device);
   mem_gone(h, mem);
   h->UnmapMemory(device, mem);
}

#define UNMAP2(name)                                                                                                   \
   static VKAPI_ATTR VkResult VKAPI_CALL                                                                               \
   h_##name(VkDevice device, const VkMemoryUnmapInfo *ui)                                                              \
   {                                                                                                                   \
      struct xheaplog *h = hl_of(device);                                                                              \
      if (ui)                                                                                                          \
         mem_gone(h, ui->memory);                                                                                      \
      return h->name(device, ui);                                                                                      \
   }
UNMAP2(UnmapMemory2)
UNMAP2(UnmapMemory2KHR)

static VKAPI_ATTR void VKAPI_CALL
h_FreeMemory(VkDevice device, VkDeviceMemory mem, const VkAllocationCallbacks *alloc)
{
   struct xheaplog *h = hl_of(device);
   mem_gone(h, mem);
   h->FreeMemory(device, mem, alloc);
}

/* ---- heap binds and push data ---- */
static VKAPI_ATTR void VKAPI_CALL
h_CmdBindResourceHeapEXT(VkCommandBuffer cb, const VkBindHeapInfoEXT *bi)
{
   struct xheaplog *h = hl_of(cb);
   struct hcmd *c = cmd_get(cb, h);
   if (c && bi) {
      c->res_set = true;
      c->res_va = bi->heapRange.address;
      c->res_size = bi->heapRange.size;
      c->res_roff = bi->reservedRangeOffset;
      c->res_rsize = bi->reservedRangeSize;
      c->res_binds++;
   }
   atomic_fetch_add(&h->res_binds, 1);
   h->CmdBindResourceHeapEXT(cb, bi);
}

static VKAPI_ATTR void VKAPI_CALL
h_CmdBindSamplerHeapEXT(VkCommandBuffer cb, const VkBindHeapInfoEXT *bi)
{
   struct xheaplog *h = hl_of(cb);
   struct hcmd *c = cmd_get(cb, h);
   if (c && bi) {
      c->smp_set = true;
      c->smp_va = bi->heapRange.address;
      c->smp_size = bi->heapRange.size;
      c->smp_roff = bi->reservedRangeOffset;
      c->smp_rsize = bi->reservedRangeSize;
      c->smp_binds++;
   }
   atomic_fetch_add(&h->smp_binds, 1);
   h->CmdBindSamplerHeapEXT(cb, bi);
}

static VKAPI_ATTR void VKAPI_CALL
h_CmdPushDataEXT(VkCommandBuffer cb, const VkPushDataInfoEXT *pi)
{
   struct xheaplog *h = hl_of(cb);
   struct hcmd *c = cmd_get(cb, h);
   if (c && pi && pi->data.address) {
      const uint32_t off = pi->offset;
      const size_t n = pi->data.size;
      if (off < PUSH_MAX) {
         const size_t k = n <= PUSH_MAX - off ? n : PUSH_MAX - off;
         memcpy(c->push + off, pi->data.address, k);
         memset(c->written + off, 1, k);
         if (off + k > c->push_hi)
            c->push_hi = off + (uint32_t)k;
      }
      if (c->nring < RING) {
         c->ring[c->nring].off = off;
         c->ring[c->nring].size = (uint32_t)n;
         memcpy(c->ring[c->nring].data, pi->data.address, n <= PUSH_MAX ? n : PUSH_MAX);
         c->nring++;
      } else {
         c->ring_lost++;
      }
      c->npush++;
   }
   atomic_fetch_add(&h->pushes, 1);
   h->CmdPushDataEXT(cb, pi);
}

PFN_vkVoidFunction
xhl_proc(VkDevice device, const char *name)
{
   if (!device || strncmp(name, "vk", 2) || !xhl_mode())
      return NULL;
   struct xheaplog *h = hl_of(device);
   if (!h)
      return NULL;
#define P(n) if (!strcmp(name + 2, #n)) return h->n ? (PFN_vkVoidFunction)h_##n : NULL
   P(CmdBindResourceHeapEXT); P(CmdBindSamplerHeapEXT); P(CmdPushDataEXT); P(CreateBuffer); P(DestroyBuffer);
   P(BindBufferMemory); P(BindBufferMemory2); P(BindBufferMemory2KHR); P(GetBufferDeviceAddress);
   P(GetBufferDeviceAddressKHR); P(GetBufferDeviceAddressEXT); P(MapMemory); P(MapMemory2); P(MapMemory2KHR);
   P(UnmapMemory); P(UnmapMemory2); P(UnmapMemory2KHR); P(FreeMemory);
#undef P
   return NULL;
}

/* ---- SPIR-V ---- */
void
xhl_spv_bindings(const uint32_t *w, size_t size, char *out, size_t outlen)
{
   /* decorated ids (DescriptorSet / Binding) and the storage class of the module-scope variables */
   struct res {
      uint32_t id, set, binding, sc;
      unsigned has;   /* 1 set, 2 binding, 4 storage class */
   } r[32];
   unsigned nr = 0;
   const size_t nw = size / 4;
   if (!outlen)
      return;
   out[0] = 0;
   if (!w || nw < 5)
      return;
   for (size_t i = 5; i < nw;) {
      const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
      if (!wc || i + wc > nw || op == 54 /* OpFunction */)
         break;
      uint32_t id = 0;
      int kind = -1;
      if (op == 71 && wc >= 4 && (w[i + 2] == 34 || w[i + 2] == 33)) {   /* OpDecorate DescriptorSet / Binding */
         id = w[i + 1];
         kind = w[i + 2] == 34 ? 0 : 1;
      } else if (op == 59 && wc >= 4) {   /* OpVariable <type> <id> <storage class> */
         id = w[i + 2];
         kind = 2;
      }
      if (kind >= 0) {
         unsigned j = 0;
         while (j < nr && r[j].id != id)
            j++;
         if (j == nr && nr < 32) {
            memset(&r[nr], 0, sizeof(r[nr]));
            r[nr++].id = id;
         }
         if (j < nr) {
            if (kind == 0)
               r[j].set = w[i + 3];
            else if (kind == 1)
               r[j].binding = w[i + 3];
            else
               r[j].sc = w[i + 3];
            r[j].has |= 1u << kind;
         }
      }
      i += wc;
   }
   size_t n = 0;
   for (unsigned j = 0; j < nr && n + 64 < outlen; j++) {
      /* resources (set or binding) and push constant blocks (storage class 9) */
      if (!(r[j].has & 3) && !((r[j].has & 4) && r[j].sc == 9))
         continue;
      int k;
      if (r[j].has & 3)
         k = snprintf(out + n, outlen - n, "%%%u %u/%u (storage class %d); ", r[j].id, r[j].set, r[j].binding,
                      (r[j].has & 4) ? (int)r[j].sc : -1);
      else
         k = snprintf(out + n, outlen - n, "%%%u push constants; ", r[j].id);
      n += k > 0 ? (size_t)k : 0;
   }
}

/* ---- pipelines ---- */
static bool
read_cml(const struct xmx_dev_info *info, const char *hash, struct hpipe *hp, char *why, size_t whylen)
{
   char dir[600], path[800];
   if (!xmx_cache_path(info, hash, dir, sizeof(dir), path, sizeof(path))) {
      snprintf(why, whylen, "no kernel cache (neither XDG_CACHE_HOME nor HOME is an absolute path)");
      return false;
   }
   FILE *f = fopen(path, "rb");
   /* else the bindless build of the layer's heap mode (CMLB): surface k is table k, element 0, as replace_heap reads
    * it */
   struct xmx_dev_info bl = *info;
   bl.bindless = true;
   char blpath[800];
   xmx_cache_path(&bl, hash, dir, sizeof(dir), blpath, sizeof(blpath));
   const bool cmlb = !f && (f = fopen(blpath, "rb")) != NULL;
   if (cmlb)
      snprintf(path, sizeof(path), "%s", blpath);
   if (!f) {
      snprintf(why, whylen, "not in the layer's cache (%s)", path);
      return false;
   }
   uint8_t *img = NULL;
   size_t n = 0, cap = 0;
   for (;;) {
      if (n == cap) {
         cap = cap ? cap * 2 : 1 << 16;
         uint8_t *g = realloc(img, cap);
         if (!g)
            break;
         img = g;
      }
      size_t k = fread(img + n, 1, cap - n, f);
      if (!k)
         break;
      n += k;
   }
   fclose(f);
   struct xmx_cml k;
   const bool ok = img && (cmlb ? xmx_cmlb_parse(img, n, &k) : xmx_cml_parse(img, n, &k));
   if (ok) {
      hp->nsurf = xmx_rd32(k.hdr + (cmlb ? XMX_B_NSURF : XMX_H_NSURF));
      if (hp->nsurf > MAXSURF)
         hp->nsurf = MAXSURF;
      hp->sampler = (xmx_rd32(k.hdr + XMX_H_BARRIERS) & 0x80000000u) != 0;
      for (uint32_t s = 0; s < hp->nsurf; s++) {
         hp->bti[s] = cmlb ? s + 1 : xmx_rd32(k.hdr + XMX_H_BTI + 4 * s);
         hp->tidx[s] = cmlb ? s : xmx_rd32(k.hdr + XMX_H_TABLE_IDX + 4 * s);
         hp->elem[s] = cmlb ? 0 : xmx_rd32(k.hdr + XMX_H_ELEM + 4 * s);
      }
      snprintf(why, whylen, "cross-thread data %u bytes, group_count %s%s", xmx_rd32(k.hdr + XMX_H_CROSS_SIZE),
               k.gc_off == XMX_NO_GC ? "not used" : "used", cmlb ? " (bindless build)" : "");
   } else {
      snprintf(why, whylen, "cache file does not parse (%s)", path);
   }
   free(img);
   return ok;
}

#define IMG_BITS (VK_SPIRV_RESOURCE_TYPE_SAMPLED_IMAGE_BIT_EXT | VK_SPIRV_RESOURCE_TYPE_READ_ONLY_IMAGE_BIT_EXT |          \
                  VK_SPIRV_RESOURCE_TYPE_READ_WRITE_IMAGE_BIT_EXT)
#define BUF_BITS (VK_SPIRV_RESOURCE_TYPE_UNIFORM_BUFFER_BIT_EXT | VK_SPIRV_RESOURCE_TYPE_READ_ONLY_STORAGE_BUFFER_BIT_EXT | \
                  VK_SPIRV_RESOURCE_TYPE_READ_WRITE_STORAGE_BUFFER_BIT_EXT)

/* the mapping of (set, binding) for resources of `bits`; -1 if none */
static int
find_map(const struct hpipe *hp, uint32_t set, uint32_t binding, uint32_t bits)
{
   for (uint32_t i = 0; i < hp->nmap; i++) {
      const VkDescriptorSetAndBindingMappingEXT *m = &hp->map[i];
      if (m->descriptorSet == set && binding >= m->firstBinding &&
          (m->bindingCount == UINT32_MAX || binding - m->firstBinding < m->bindingCount) && (m->resourceMask & bits))
         return (int)i;
   }
   return -1;
}

void
xhl_pipeline(struct xheaplog *h, const VkComputePipelineCreateInfo *ci, const char *kind, const char *hash,
             const char *spvb, VkPipeline p, VkResult r)
{
   if (!h)
      return;
   atomic_fetch_add(&h->pipes, 1);
   struct hpipe *hp = calloc(1, sizeof(*hp));
   if (!hp)
      return;
   hp->h = h;
   hp->p = p;
   snprintf(hp->kind, sizeof(hp->kind), "%s", kind);
   snprintf(hp->hash, sizeof(hp->hash), "%s", hash && *hash ? hash : "-");
   hp->count = count_of(hp->hash);
   uint64_t flags2 = 0;
   bool has_f2 = false;
   for (const VkBaseInStructure *s = ci->pNext; s; s = s->pNext)
      if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO) {
         flags2 = ((const VkPipelineCreateFlags2CreateInfo *)s)->flags;
         has_f2 = true;
      }
   struct line l = { .n = 0 };
   l.s[0] = 0;
   ap(&l, "heap: pipeline %s %s: result %d, pipeline %#" PRIx64 ", layout %#" PRIx64 ", flags %#x, flags2 ", hp->kind,
      hp->hash, r, HKEY(p), HKEY(ci->layout), ci->flags);
   if (has_f2)
      ap(&l, "%#" PRIx64 "%s", flags2, (flags2 & VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT) ? " (DESCRIPTOR_HEAP)" : "");
   else
      ap(&l, "none");
   ap(&l, ", base %#" PRIx64 "/%d, create info chain ", HKEY(ci->basePipelineHandle), ci->basePipelineIndex);
   chain(&l, ci->pNext);
   emit(&l);
   const VkPipelineShaderStageCreateInfo *st = &ci->stage;
   ap(&l, "heap:   stage %#x flags %#x module %#" PRIx64 " entry %s spec %s, stage chain ", st->stage, st->flags,
      HKEY(st->module), st->pName ? st->pName : "(null)", st->pSpecializationInfo ? "yes" : "no");
   chain(&l, st->pNext);
   for (const VkBaseInStructure *s = st->pNext; s; s = s->pNext)
      if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO)
         ap(&l, ", required subgroup size %u",
            ((const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *)s)->requiredSubgroupSize);
   ap(&l, "; SPIR-V resources (%%id set/binding): %s", spvb && *spvb ? spvb : "none");
   emit(&l);
   const VkShaderDescriptorSetAndBindingMappingInfoEXT *mi = NULL;
   for (const VkBaseInStructure *s = st->pNext; s; s = s->pNext)
      if (s->sType == VK_STRUCTURE_TYPE_SHADER_DESCRIPTOR_SET_AND_BINDING_MAPPING_INFO_EXT)
         mi = (const void *)s;
   uint32_t lo = UINT32_MAX, hi = 0;
   if (mi) {
      hlog("  mapping info: %u entries%s", mi->mappingCount, mi->pNext ? " (with pNext)" : "");
      for (uint32_t i = 0; i < mi->mappingCount; i++) {
         mapping(&l, i, &mi->pMappings[i]);
         emit(&l);
         push_use(&mi->pMappings[i], &lo, &hi);
         if (hp->nmap < MAXMAP)
            hp->map[hp->nmap++] = mi->pMappings[i];
      }
      if (hi)
         hlog("  push data the mappings read: bytes %u..%u (a PUSH_DATA uniform buffer reads on from its offset)", lo,
              hi);
      else
         hlog("  push data the mappings read: none");
   } else {
      hlog("  no VkShaderDescriptorSetAndBindingMappingInfoEXT in the stage");
   }
   if (!strcmp(kind, "kernel")) {
      char why[900];
      hp->cml = read_cml(&h->info, hp->hash, hp, why, sizeof(why));
      if (hp->cml) {
         ap(&l, "heap:   kernel %s: %u surfaces, sampler %s, %s; surface (bti, table, element) -> mapping (image, "
                "buffer):",
            hp->hash, hp->nsurf, hp->sampler ? "yes" : "no", why);
         for (uint32_t s = 0; s < hp->nsurf; s++)
            ap(&l, " %u (%u, %u, %u) -> (%d, %d);", s, hp->bti[s], hp->tidx[s], hp->elem[s],
               find_map(hp, hp->tidx[s], hp->elem[s], IMG_BITS), find_map(hp, hp->tidx[s], hp->elem[s], BUF_BITS));
         emit(&l);
      } else {
         hlog("  kernel %s: %s - surfaces not resolved (a run that serves the kernel compiles it)", hp->hash, why);
      }
   }
   if (p) {
      free(xmap_take(&pipes, HKEY(p)));
      xmap_put(&pipes, HKEY(p), hp);
   } else {
      free(hp);
   }
}

void
xhl_pipeline_gone(VkPipeline p)
{
   if (p && xhl_mode())
      free(xmap_take(&pipes, HKEY(p)));
}

/* ---- command buffers ---- */
void
xhl_bind(VkCommandBuffer cb, VkPipeline p)
{
   struct hpipe *hp = p ? xmap_get(&pipes, HKEY(p)) : NULL;
   struct hcmd *c = xmap_get(&cmds, HKEY(cb));
   if (!c && !hp)
      return;
   if (!c)
      c = cmd_get(cb, hl_of(cb));
   if (c)
      c->bound = hp ? p : VK_NULL_HANDLE;   /* looked up again at the dispatch: the pipeline may be gone by then */
}

static void
rss(struct line *l, const uint8_t *s)
{
   uint32_t d[16];
   memcpy(d, s, 64);
   static const char *tn[8] = { "1D", "2D", "3D", "CUBE", "BUFFER", "STRBUF", "SCRATCH", "NULL" };
   const unsigned type = d[0] >> 29, fmt = (d[0] >> 18) & 0x1ff;
   const uint64_t base = d[8] | (uint64_t)d[9] << 32;
   if (type == 4) {
      const uint64_t n = ((uint64_t)(d[2] & 0x7f) | (uint64_t)((d[2] >> 16) & 0x3fff) << 7 | (uint64_t)(d[3] >> 21) << 21) + 1;
      ap(l, "{BUFFER fmt %#x, %" PRIu64 " elements, pitch %u, base %#" PRIx64 "}", fmt, n, (d[3] & 0x3ffff) + 1, base);
   } else {
      ap(l, "{%s%s fmt %#x, %ux%ux%u, pitch %u, base %#" PRIx64 "}", tn[type], (d[0] >> 28 & 1) ? " array" : "", fmt,
         (d[2] & 0x3fff) + 1, ((d[2] >> 16) & 0x3fff) + 1, (d[3] >> 21) + 1, (d[3] & 0x3ffff) + 1, base);
   }
}

/* heap offset of (mapping m, binding b) with the push data of c; false if the push word was never written */
static bool
heap_offset(const struct hcmd *c, const VkDescriptorSetAndBindingMappingEXT *m, uint32_t b, uint32_t *push_off,
            uint32_t *push_val, uint64_t *off)
{
   const uint32_t rel = b - m->firstBinding;
   switch (m->source) {
   case VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_CONSTANT_OFFSET_EXT:
      *push_off = UINT32_MAX;
      *push_val = 0;
      *off = m->sourceData.constantOffset.heapOffset + (uint64_t)rel * m->sourceData.constantOffset.heapArrayStride;
      return true;
   case VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_PUSH_INDEX_EXT: {
      const uint32_t po = m->sourceData.pushIndex.pushOffset;
      *push_off = po;
      if (po + 4 > PUSH_MAX || !(c->written[po] & c->written[po + 1] & c->written[po + 2] & c->written[po + 3]))
         return false;
      memcpy(push_val, c->push + po, 4);
      *off = m->sourceData.pushIndex.heapOffset + (uint64_t)*push_val * m->sourceData.pushIndex.heapIndexStride +
             (uint64_t)rel * m->sourceData.pushIndex.heapArrayStride;
      return true;
   }
   default:
      return false;
   }
}

static void
surface(struct line *l, struct hcmd *c, const struct hpipe *hp, uint32_t s, bool desc)
{
   ap(l, "heap:   surface %u (bti %u, table %u + %u):", s, hp->bti[s], hp->tidx[s], hp->elem[s]);
   static const uint32_t bits[2] = { IMG_BITS, BUF_BITS };
   static const char *what[2] = { "image", "buffer" };
   for (int k = 0; k < 2; k++) {
      const int mi = find_map(hp, hp->tidx[s], hp->elem[s], bits[k]);
      if (mi < 0) {
         ap(l, " %s: no mapping;", what[k]);
         continue;
      }
      uint32_t po, pv;
      uint64_t off;
      if (!heap_offset(c, &hp->map[mi], hp->elem[s], &po, &pv, &off)) {
         ap(l, " %s: map[%d], push+%u not written;", what[k], mi, po);
         continue;
      }
      if (po != UINT32_MAX)
         ap(l, " %s: map[%d] push+%u = %u -> heap +%#" PRIx64, what[k], mi, po, pv, off);
      else
         ap(l, " %s: map[%d] constant -> heap +%#" PRIx64, what[k], mi, off);
      if (c->res_set) {
         const uint64_t va = c->res_va + off;
         ap(l, " (va %#" PRIx64 "%s)", va, off + 64 > c->res_size ? ", PAST THE HEAP" : "");
         if (desc) {
            const uint8_t *hb = host_of(c->h, va, 64);
            if (hb) {
               uint8_t d[64];
               memcpy(d, hb, 64);
               ap(l, " ");
               rss(l, d);
               ap(l, " raw");
               words(l, d, NULL, 64);
            } else {
               ap(l, " (not readable: heap memory not mapped by the application)");
            }
         }
      }
      ap(l, ";");
   }
   emit(l);
}

void
xhl_dispatch(VkCommandBuffer cb, const char *what, uint32_t x, uint32_t y, uint32_t z)
{
   struct hcmd *c = xmap_get(&cmds, HKEY(cb));
   if (!c)
      return;
   c->ndisp++;
   struct hpipe *hp = c->bound ? xmap_get(&pipes, HKEY(c->bound)) : NULL;
   if (hp) {
      atomic_fetch_add(&c->h->ph_dispatches, 1);
      const unsigned n = atomic_fetch_add(&hp->count->n, 1) + 1;
      if (n <= cfg_dispatches) {
         struct line l = { .n = 0 };
         l.s[0] = 0;
         ap(&l, "heap: dispatch %s %s #%u: %s %ux%ux%u, cb %#" PRIx64 " (dispatch %u in it, %u push data commands); ",
            hp->kind, hp->hash, n, what, x, y, z, HKEY(cb), c->ndisp, c->npush);
         if (c->res_set)
            ap(&l, "resource heap %#" PRIx64 " size %#" PRIx64 " reserved +%#" PRIx64 " size %#" PRIx64 " (%u binds)",
               (uint64_t)c->res_va, (uint64_t)c->res_size, (uint64_t)c->res_roff, (uint64_t)c->res_rsize,
               c->res_binds);
         else
            ap(&l, "no resource heap bound in this command buffer");
         if (c->smp_set)
            ap(&l, "; sampler heap %#" PRIx64 " size %#" PRIx64 " reserved +%#" PRIx64 " size %#" PRIx64 " (%u binds)",
               (uint64_t)c->smp_va, (uint64_t)c->smp_size, (uint64_t)c->smp_roff, (uint64_t)c->smp_rsize,
               c->smp_binds);
         else
            ap(&l, "; no sampler heap bound in this command buffer");
         emit(&l);
         ap(&l, "heap:   push data since the previous dispatch: %u commands%s", c->nring + c->ring_lost,
            c->ring_lost ? " (the first 8 shown)" : "");
         for (unsigned i = 0; i < c->nring; i++) {
            ap(&l, " | +%u %u:", c->ring[i].off, c->ring[i].size);
            words(&l, c->ring[i].data, NULL, c->ring[i].size <= PUSH_MAX ? c->ring[i].size : PUSH_MAX);
         }
         emit(&l);
         ap(&l, "heap:   push data written in this command buffer, bytes 0..%u:", c->push_hi);
         words(&l, c->push, c->written, c->push_hi);
         emit(&l);
         const bool desc = n <= cfg_desc;
         if (hp->cml)
            for (uint32_t s = 0; s < hp->nsurf; s++)
               surface(&l, c, hp, s, desc);
         /* a sampling kernel (or one not in the cache): the sampler mappings that are not just the sampler half of a
          * surface's table - static samplers (constant offset, usually embedded) and sampler tables */
         unsigned shown = 0;
         for (uint32_t i = 0; i < hp->nmap && (hp->sampler || !hp->cml) && shown < 6; i++) {
            const VkDescriptorSetAndBindingMappingEXT *m = &hp->map[i];
            if (m->resourceMask != VK_SPIRV_RESOURCE_TYPE_SAMPLER_BIT_EXT)
               continue;
            bool surface_table = false;
            for (uint32_t s = 0; s < hp->nsurf && hp->cml; s++)
               surface_table |= hp->tidx[s] == m->descriptorSet;
            uint32_t po, pv;
            uint64_t off;
            if (m->source == VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_PUSH_INDEX_EXT && !surface_table &&
                heap_offset(c, m, m->firstBinding, &po, &pv, &off)) {
               hlog("  sampler map[%u] set %u: push+%u = %u -> sampler heap +%#" PRIx64 " (va %#" PRIx64 ")", i,
                    m->descriptorSet, po, pv, off, c->smp_set ? (uint64_t)(c->smp_va + off) : 0);
               shown++;
            } else if (m->source == VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_CONSTANT_OFFSET_EXT) {
               hlog("  sampler map[%u] set %u binding %u: %s", i, m->descriptorSet, m->firstBinding,
                    m->sourceData.constantOffset.pEmbeddedSampler ? "embedded sampler (see the pipeline's map line)"
                                                                  : "constant offset in the sampler heap");
               shown++;
            }
         }
      }
   }
   c->nring = 0;
   c->ring_lost = 0;
}

void
xhl_cmd_reset(VkCommandBuffer cb)
{
   struct hcmd *c = xmap_get(&cmds, HKEY(cb));
   if (!c)
      return;
   struct xheaplog *h = c->h;
   memset(c, 0, sizeof(*c));
   c->h = h;
   c->cb = cb;
}

void
xhl_cmd_gone(VkCommandBuffer cb)
{
   if (xhl_mode())
      free(xmap_take(&cmds, HKEY(cb)));
}
