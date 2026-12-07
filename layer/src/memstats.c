/* memstats.c - see memstats.h; built into the layer only with XMX_LAYER_TOOLS=1 (layer/build.sh) */
#define _GNU_SOURCE
#include "memstats.h"
#include "map.h"
#if !XMX_LAYER_TOOLS
#error "memstats.c belongs to the layer with the developer tools: build it with -DXMX_LAYER_TOOLS=1"
#endif

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>
#include <time.h>

#define PERIOD_NS 10000000000ull
#define TOP 15
#define NT (VK_MAX_MEMORY_TYPES + 1)   /* the memory types, then one for a type not known */
#define KEY(h) ((uint64_t)(uintptr_t)(h))

enum { DED_NONE, DED_IMAGE, DED_BUFFER };
enum { EXT_EXPORT = 1, EXT_IMPORT_FD = 2, EXT_HOST_POINTER = 4 };
/* image classes, the first that applies: depth/stencil attachment, color attachment, storage, sampled, other */
enum { IC_DEPTH, IC_COLOR, IC_STORAGE, IC_SAMPLED, IC_OTHER, IC_N };
static const char *const ic_names[IC_N] = { "depth", "color", "storage", "sampled", "other" };
/* buffer classes: general = at least 3 of indirect/index/vertex/uniform/storage; else the first of these that
 * applies; transfer = transfer only; other = none of these (e.g. only a device address or acceleration structures) */
enum { BC_GENERAL, BC_INDIRECT, BC_INDEX, BC_VERTEX, BC_UNIFORM, BC_STORAGE, BC_TRANSFER, BC_OTHER, BC_N };
static const char *const bc_names[BC_N] = { "general", "indirect", "index", "vertex",
                                            "uniform", "storage", "transfer", "other" };

/* the records: each starts with its device, which purges them */
struct mem {
   void *dev;
   uint32_t type;
   VkDeviceSize size;
   uint8_t ded, ext;
   bool devaddr;
   uint64_t obj;                /* the image or buffer of a dedicated allocation */
};

struct img {
   void *dev;
   uint64_t h;
   VkFormat format;
   VkExtent3D extent;
   uint32_t mips, layers, views;   /* views: the formats of a VkImageFormatListCreateInfo */
   VkSampleCountFlagBits samples;
   VkImageUsageFlags usage;
   VkImageCreateFlags flags;
   VkImageTiling tiling;
   VkDeviceSize size;           /* memory requirements, 0 if not known */
   uint32_t bits;               /* memoryTypeBits */
   uint8_t dedreq;
   bool bound, ded;             /* ded: bound to an allocation dedicated to it */
   uint32_t type;               /* of the bound memory, NT - 1 if not known */
   VkDeviceSize off;
};

struct buf {
   void *dev;
   uint64_t h;
   VkDeviceSize size;           /* memory requirements, else the size created */
   VkBufferUsageFlags2 usage;
   VkBufferCreateFlags flags;
   uint32_t bits;
   uint8_t dedreq;
   bool bound, ded;
   uint32_t type;
   VkDeviceSize off;
};

static once_flag once = ONCE_FLAG_INIT;
static bool enabled;
static mtx_t mtx;                /* every record and the summary */
static struct xmap mems, imgs, bufs;
static xms_log_fn mlog;
static VkPhysicalDeviceMemoryProperties props;
static uint32_t devonly;         /* the memory types DEVICE_LOCAL but not HOST_VISIBLE */
static void *bdev;               /* the budget query, while its device lives */
static VkPhysicalDevice bphys;
static PFN_vkGetPhysicalDeviceMemoryProperties2 bfn;
static atomic_uint_fast64_t next_ns;
static uint64_t t0_ns;
static unsigned nsum;

static uint64_t
now_ns(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void
init(void)
{
   const char *e = getenv("XMX_LAYER_MEMSTATS");
   if (!e || !*e || !strcmp(e, "0"))
      return;
   mtx_init(&mtx, mtx_plain);
   xmap_init(&mems);
   xmap_init(&imgs);
   xmap_init(&bufs);
   t0_ns = now_ns();
   atomic_store(&next_ns, t0_ns + PERIOD_NS);
   enabled = true;
}

bool
xms_enabled(void)
{
   call_once(&once, init);
   return enabled;
}

static double
mib(uint64_t b)
{
   return b / 1048576.0;
}

/* "DL+HV+HCoh heap 0" */
static const char *
type_str(char *s, size_t n, uint32_t t)
{
   if (t >= props.memoryTypeCount) {
      snprintf(s, n, "unknown");
      return s;
   }
   const VkMemoryPropertyFlags f = props.memoryTypes[t].propertyFlags;
   snprintf(s, n, "%s%s%s%s%s%s heap %u", f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT ? "DL" : "-",
            f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT ? "+HV" : "",
            f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT ? "+HCoh" : "",
            f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT ? "+HCached" : "",
            f & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT ? "+Lazy" : "",
            f & VK_MEMORY_PROPERTY_PROTECTED_BIT ? "+Prot" : "", props.memoryTypes[t].heapIndex);
   return s;
}

void
xms_device(void *dev, VkPhysicalDevice phys, const VkPhysicalDeviceMemoryProperties *mp,
           PFN_vkGetPhysicalDeviceMemoryProperties2 budget, xms_log_fn log)
{
   mtx_lock(&mtx);
   const bool same = mlog && !memcmp(&props, mp, sizeof(props));
   props = *mp;
   devonly = 0;
   for (uint32_t t = 0; t < mp->memoryTypeCount && t < 32; t++)
      if ((mp->memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) &&
          !(mp->memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
         devonly |= 1u << t;
   mlog = log;
   bdev = dev;
   bphys = phys;
   bfn = budget;
   mtx_unlock(&mtx);
   if (same)
      return;
   log("memstats: XMX_LAYER_MEMSTATS: %u memory types, %u heaps; summaries every 10 s at presents, at device "
       "destruction and at exit%s", mp->memoryTypeCount, mp->memoryHeapCount,
       budget ? "" : " (no VK_EXT_memory_budget)");
   for (uint32_t t = 0; t < mp->memoryTypeCount; t++) {
      char s[64];
      log("memstats: memory type %u: flags 0x%x %s", t, mp->memoryTypes[t].propertyFlags, type_str(s, sizeof(s), t));
   }
   for (uint32_t h = 0; h < mp->memoryHeapCount; h++)
      log("memstats: memory heap %u: %.1f MiB flags 0x%x%s", h, mib(mp->memoryHeaps[h].size),
          mp->memoryHeaps[h].flags, mp->memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT ? " DEVICE_LOCAL" : "");
}

void
xms_alloc(void *dev, VkDeviceMemory mem, const VkMemoryAllocateInfo *ai)
{
   struct mem *m = calloc(1, sizeof(*m));
   if (!m)
      return;
   m->dev = dev;
   m->type = ai->memoryTypeIndex;
   m->size = ai->allocationSize;
   for (const VkBaseInStructure *s = ai->pNext; s; s = s->pNext) {
      switch (s->sType) {
      case VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO: {
         const VkMemoryDedicatedAllocateInfo *di = (const void *)s;
         if (di->image) {
            m->ded = DED_IMAGE;
            m->obj = KEY(di->image);
         } else if (di->buffer) {
            m->ded = DED_BUFFER;
            m->obj = KEY(di->buffer);
         }
         break;
      }
      case VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO:
         m->devaddr = ((const VkMemoryAllocateFlagsInfo *)(const void *)s)->flags &
                      VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
         break;
      case VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO:
         m->ext |= EXT_EXPORT;
         break;
      case VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR:
         m->ext |= EXT_IMPORT_FD;
         break;
      case VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT:
         m->ext |= EXT_HOST_POINTER;
         break;
      default:
         break;
      }
   }
   mtx_lock(&mtx);
   free(xmap_take(&mems, KEY(mem)));   /* a stale record of a reused handle */
   xmap_put(&mems, KEY(mem), m);
   mtx_unlock(&mtx);
}

void
xms_free(VkDeviceMemory mem)
{
   mtx_lock(&mtx);
   free(xmap_take(&mems, KEY(mem)));
   mtx_unlock(&mtx);
}

void
xms_image(void *dev, VkImage im, const VkImageCreateInfo *ci, const VkMemoryRequirements *req, unsigned dedreq)
{
   struct img *r = calloc(1, sizeof(*r));
   if (!r)
      return;
   r->dev = dev;
   r->h = KEY(im);
   r->format = ci->format;
   r->extent = ci->extent;
   r->mips = ci->mipLevels;
   r->layers = ci->arrayLayers;
   r->samples = ci->samples;
   r->usage = ci->usage;
   r->flags = ci->flags;
   r->tiling = ci->tiling;
   for (const VkBaseInStructure *s = ci->pNext; s; s = s->pNext)
      if (s->sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO)
         r->views = ((const VkImageFormatListCreateInfo *)(const void *)s)->viewFormatCount;
   r->size = req ? req->size : 0;
   r->bits = req ? req->memoryTypeBits : 0;
   r->dedreq = dedreq;
   r->type = NT - 1;
   mtx_lock(&mtx);
   free(xmap_take(&imgs, r->h));
   xmap_put(&imgs, r->h, r);
   mtx_unlock(&mtx);
}

void
xms_image_gone(VkImage im)
{
   mtx_lock(&mtx);
   free(xmap_take(&imgs, KEY(im)));
   mtx_unlock(&mtx);
}

void
xms_buffer(void *dev, VkBuffer b, const VkBufferCreateInfo *ci, const VkMemoryRequirements *req, unsigned dedreq)
{
   struct buf *r = calloc(1, sizeof(*r));
   if (!r)
      return;
   r->dev = dev;
   r->h = KEY(b);
   r->size = req ? req->size : ci->size;
   r->usage = ci->usage;
   for (const VkBaseInStructure *s = ci->pNext; s; s = s->pNext)
      if (s->sType == VK_STRUCTURE_TYPE_BUFFER_USAGE_FLAGS_2_CREATE_INFO)
         r->usage = ((const VkBufferUsageFlags2CreateInfo *)(const void *)s)->usage;
   r->flags = ci->flags;
   r->bits = req ? req->memoryTypeBits : 0;
   r->dedreq = dedreq;
   r->type = NT - 1;
   mtx_lock(&mtx);
   free(xmap_take(&bufs, r->h));
   xmap_put(&bufs, r->h, r);
   mtx_unlock(&mtx);
}

void
xms_buffer_gone(VkBuffer b)
{
   mtx_lock(&mtx);
   free(xmap_take(&bufs, KEY(b)));
   mtx_unlock(&mtx);
}

/* the first binding counts (the planes of a disjoint image share its record) */
void
xms_bind_image(VkImage im, VkDeviceMemory mem, VkDeviceSize off)
{
   mtx_lock(&mtx);
   struct img *r = xmap_get(&imgs, KEY(im));
   const struct mem *m = xmap_get(&mems, KEY(mem));
   if (r && !r->bound) {
      r->bound = true;
      r->off = off;
      r->type = m && m->type < NT - 1 ? m->type : NT - 1;
      r->ded = m && m->ded == DED_IMAGE && m->obj == r->h;
   }
   mtx_unlock(&mtx);
}

void
xms_bind_buffer(VkBuffer b, VkDeviceMemory mem, VkDeviceSize off)
{
   mtx_lock(&mtx);
   struct buf *r = xmap_get(&bufs, KEY(b));
   const struct mem *m = xmap_get(&mems, KEY(mem));
   if (r && !r->bound) {
      r->bound = true;
      r->off = off;
      r->type = m && m->type < NT - 1 ? m->type : NT - 1;
      r->ded = m && m->ded == DED_BUFFER && m->obj == r->h;
   }
   mtx_unlock(&mtx);
}

/* ---- the summary (under mtx) ---- */
struct agg {
   uint64_t an, ab, dn, db, dimg, dbuf, devaddr, ext;          /* allocations */
   uint64_t in[IC_N], ib[IC_N], idn, idb, ion, iob;            /* images; io: a device-only type was allowed */
   uint64_t bn[BC_N], bb[BC_N], bdn, bdb;                      /* buffers */
};
static struct {
   struct agg t[NT], unbound;
   uint64_t isparse, bsparse;
   const struct img *top[TOP];
   unsigned ntop;
} S;

static unsigned
img_class(VkImageUsageFlags u)
{
   return u & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT ? IC_DEPTH
          : u & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT       ? IC_COLOR
          : u & VK_IMAGE_USAGE_STORAGE_BIT                ? IC_STORAGE
          : u & VK_IMAGE_USAGE_SAMPLED_BIT                ? IC_SAMPLED
                                                          : IC_OTHER;
}

static unsigned
buf_class(VkBufferUsageFlags2 u)
{
   const bool ind = u & VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, idx = u & VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
              vtx = u & VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
              uni = u & (VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT),
              sto = u & (VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT);
   if (ind + idx + vtx + uni + sto >= 3)
      return BC_GENERAL;
   if (ind || idx || vtx || uni || sto)
      return ind ? BC_INDIRECT : idx ? BC_INDEX : vtx ? BC_VERTEX : uni ? BC_UNIFORM : BC_STORAGE;
   const VkBufferUsageFlags2 xfer = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
   return u && !(u & ~xfer) ? BC_TRANSFER : BC_OTHER;
}

static void
each_mem(void *v, void *u)
{
   const struct mem *m = v;
   struct agg *a = &S.t[m->type < NT - 1 ? m->type : NT - 1];
   a->an++;
   a->ab += m->size;
   if (m->ded) {
      a->dn++;
      a->db += m->size;
      if (m->ded == DED_IMAGE)
         a->dimg++;
      else
         a->dbuf++;
   }
   a->devaddr += m->devaddr;
   a->ext += m->ext != 0;
}

static void
top_add(const struct img *r)
{
   unsigned k;
   if (S.ntop < TOP)
      k = S.ntop++;
   else if (r->size > S.top[TOP - 1]->size)
      k = TOP - 1;
   else
      return;
   while (k > 0 && S.top[k - 1]->size < r->size) {
      S.top[k] = S.top[k - 1];
      k--;
   }
   S.top[k] = r;
}

static void
each_img(void *v, void *u)
{
   const struct img *r = v;
   struct agg *a = r->bound ? &S.t[r->type] : &S.unbound;
   const unsigned c = img_class(r->usage);
   a->in[c]++;
   a->ib[c] += r->size;
   if (r->ded) {
      a->idn++;
      a->idb += r->size;
   }
   if (r->bound && (r->bits & devonly) && !(r->type < 32 && (devonly >> r->type & 1))) {
      a->ion++;
      a->iob += r->size;
   }
   if (!r->bound && (r->flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT))
      S.isparse++;
   top_add(r);
}

static void
each_buf(void *v, void *u)
{
   const struct buf *r = v;
   struct agg *a = r->bound ? &S.t[r->type] : &S.unbound;
   const unsigned c = buf_class(r->usage);
   a->bn[c]++;
   a->bb[c] += r->size;
   if (r->ded) {
      a->bdn++;
      a->bdb += r->size;
   }
   if (!r->bound && (r->flags & VK_BUFFER_CREATE_SPARSE_BINDING_BIT))
      S.bsparse++;
}

static uint64_t
sum(const uint64_t *x, unsigned n)
{
   uint64_t s = 0;
   for (unsigned i = 0; i < n; i++)
      s += x[i];
   return s;
}

/* "<who> <n> <MiB> MiB: color=<n>/<MiB> ..." */
static void
class_line(const char *who, const uint64_t *n, const uint64_t *b, const char *const *names, unsigned nc,
           const char *tail)
{
   char s[640];
   size_t k = (size_t)snprintf(s, sizeof(s), "%s %llu %.1f MiB:", who, (unsigned long long)sum(n, nc),
                               mib(sum(b, nc)));
   for (unsigned c = 0; c < nc && k < sizeof(s); c++)
      k += (size_t)snprintf(s + k, sizeof(s) - k, " %s=%llu/%.1f", names[c], (unsigned long long)n[c], mib(b[c]));
   mlog("memstats: %s%s", s, tail);
}

static const char *
img_flags(char *s, size_t n, VkImageCreateFlags f)
{
   static const struct { VkImageCreateFlags bit; const char *name; } names[] = {
      { VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, "mutable" }, { VK_IMAGE_CREATE_ALIAS_BIT, "alias" },
      { VK_IMAGE_CREATE_SPARSE_BINDING_BIT, "sparse" }, { VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT, "cube" },
      { VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT, "2d-array" },
      { VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT, "block-texel-view" },
      { VK_IMAGE_CREATE_EXTENDED_USAGE_BIT, "extended-usage" }, { VK_IMAGE_CREATE_DISJOINT_BIT, "disjoint" },
   };
   size_t k = (size_t)snprintf(s, n, "0x%x", f);
   const char *sep = "(";
   for (size_t i = 0; i < sizeof(names) / sizeof(names[0]) && k < n; i++)
      if (f & names[i].bit) {
         k += (size_t)snprintf(s + k, n - k, "%s%s", sep, names[i].name);
         sep = "+";
      }
   if (*sep == '+' && k < n)
      snprintf(s + k, n - k, ")");
   return s;
}

static void
summary(const char *why, const VkPhysicalDeviceMemoryBudgetPropertiesEXT *bp, uint32_t nheaps)
{
   memset(&S, 0, sizeof(S));
   xmap_each(&mems, each_mem, NULL);
   xmap_each(&imgs, each_img, NULL);
   xmap_each(&bufs, each_buf, NULL);
   struct agg tot = S.unbound;
   for (unsigned t = 0; t < NT; t++) {
      tot.an += S.t[t].an;
      tot.ab += S.t[t].ab;
      tot.dn += S.t[t].dn;
      tot.db += S.t[t].db;
      for (unsigned c = 0; c < IC_N; c++) {
         tot.in[c] += S.t[t].in[c];
         tot.ib[c] += S.t[t].ib[c];
      }
      for (unsigned c = 0; c < BC_N; c++) {
         tot.bn[c] += S.t[t].bn[c];
         tot.bb[c] += S.t[t].bb[c];
      }
   }
   mlog("memstats: == %s #%u at %.0f s: memory %llu allocations %.1f MiB (dedicated %llu %.1f MiB); images %llu "
        "%.1f MiB (unbound %llu, sparse %llu); buffers %llu %.1f MiB (unbound %llu, sparse %llu)",
        why, ++nsum, (now_ns() - t0_ns) / 1e9, (unsigned long long)tot.an, mib(tot.ab), (unsigned long long)tot.dn,
        mib(tot.db), (unsigned long long)sum(tot.in, IC_N), mib(sum(tot.ib, IC_N)),
        (unsigned long long)sum(S.unbound.in, IC_N), (unsigned long long)S.isparse,
        (unsigned long long)sum(tot.bn, BC_N), mib(sum(tot.bb, BC_N)), (unsigned long long)sum(S.unbound.bn, BC_N),
        (unsigned long long)S.bsparse);
   for (uint32_t h = 0; bp && h < nheaps; h++)
      mlog("memstats: heap %u: budget %.1f MiB, usage %.1f MiB", h, mib(bp->heapBudget[h]), mib(bp->heapUsage[h]));
   for (unsigned t = 0; t < NT; t++) {
      const struct agg *a = &S.t[t];
      const uint64_t ni = sum(a->in, IC_N), nb = sum(a->bn, BC_N);
      if (!a->an && !ni && !nb)
         continue;
      char ts[64], who[96], tail[160];
      type_str(ts, sizeof(ts), t);
      if (t == NT - 1)
         snprintf(who, sizeof(who), "type ?");
      else
         snprintf(who, sizeof(who), "type %u", t);
      mlog("memstats: %s [%s] allocations %llu %.1f MiB, dedicated %llu %.1f MiB (to images %llu, buffers %llu), "
           "device-address %llu, export/import %llu", who, ts, (unsigned long long)a->an, mib(a->ab),
           (unsigned long long)a->dn, mib(a->db), (unsigned long long)a->dimg, (unsigned long long)a->dbuf,
           (unsigned long long)a->devaddr, (unsigned long long)a->ext);
      snprintf(tail, sizeof(tail), "; dedicated %llu/%.1f; device-only type allowed %llu/%.1f",
               (unsigned long long)a->idn, mib(a->idb), (unsigned long long)a->ion, mib(a->iob));
      char w2[128];
      snprintf(w2, sizeof(w2), "%s images", who);
      if (ni)
         class_line(w2, a->in, a->ib, ic_names, IC_N, tail);
      snprintf(tail, sizeof(tail), "; dedicated %llu/%.1f", (unsigned long long)a->bdn, mib(a->bdb));
      snprintf(w2, sizeof(w2), "%s buffers", who);
      if (nb)
         class_line(w2, a->bn, a->bb, bc_names, BC_N, tail);
   }
   if (sum(S.unbound.in, IC_N))
      class_line("unbound images", S.unbound.in, S.unbound.ib, ic_names, IC_N, "");
   if (sum(S.unbound.bn, BC_N))
      class_line("unbound buffers", S.unbound.bn, S.unbound.bb, bc_names, BC_N, "");
   if (S.ntop)
      mlog("memstats: largest images:");
   for (unsigned i = 0; i < S.ntop; i++) {
      const struct img *r = S.top[i];
      char ty[16], fl[128];
      if (!r->bound)
         snprintf(ty, sizeof(ty), "unbound");
      else if (r->type == NT - 1)
         snprintf(ty, sizeof(ty), "type ?");
      else
         snprintf(ty, sizeof(ty), "type %u", r->type);
      mlog("memstats: %2u. %.1f MiB 0x%llx %s %s off %llu f%d %ux%ux%u m%u a%u s%d %s usage 0x%x flags %s tiling %d "
           "viewformats %u bits 0x%x dedicated-req %s",
           i + 1, mib(r->size), (unsigned long long)r->h, ty, r->ded ? "dedicated" : r->bound ? "placed" : "-",
           (unsigned long long)r->off, (int)r->format, r->extent.width, r->extent.height, r->extent.depth, r->mips,
           r->layers, (int)r->samples, ic_names[img_class(r->usage)], r->usage, img_flags(fl, sizeof(fl), r->flags),
           (int)r->tiling, r->views, r->bits, r->dedreq == 2 ? "requires" : r->dedreq ? "prefers" : "no");
   }
}

/* the budget of the heaps (while the device lives) */
static uint32_t
budget(VkPhysicalDeviceMemoryBudgetPropertiesEXT *bp)
{
   mtx_lock(&mtx);
   PFN_vkGetPhysicalDeviceMemoryProperties2 fn = bfn;
   VkPhysicalDevice ph = bphys;
   mtx_unlock(&mtx);
   if (!fn)
      return 0;
   *bp = (VkPhysicalDeviceMemoryBudgetPropertiesEXT){ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT };
   VkPhysicalDeviceMemoryProperties2 p2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, bp };
   fn(ph, &p2);
   return p2.memoryProperties.memoryHeapCount;
}

void
xms_tick(void)
{
   const uint64_t t = now_ns();
   uint_fast64_t n = atomic_load_explicit(&next_ns, memory_order_relaxed);
   if (t < n || !atomic_compare_exchange_strong(&next_ns, &n, t + PERIOD_NS))
      return;
   VkPhysicalDeviceMemoryBudgetPropertiesEXT bp;
   const uint32_t nh = budget(&bp);
   mtx_lock(&mtx);
   if (mlog)
      summary("periodic", nh ? &bp : NULL, nh);
   mtx_unlock(&mtx);
}

static int
of_dev(void *v, void *u)
{
   return *(void **)v == u;
}

static void
free_rec(void *v, void *u)
{
   (void)u;
   free(v);
}

void
xms_device_gone(void *dev)
{
   VkPhysicalDeviceMemoryBudgetPropertiesEXT bp;
   const uint32_t nh = budget(&bp);
   mtx_lock(&mtx);
   if (mlog)
      summary("device destroyed", nh ? &bp : NULL, nh);
   xmap_take_if(&mems, of_dev, free_rec, dev);
   xmap_take_if(&imgs, of_dev, free_rec, dev);
   xmap_take_if(&bufs, of_dev, free_rec, dev);
   if (bdev == dev)
      bfn = NULL;
   mtx_unlock(&mtx);
}

static void
count(void *v, void *u)
{
   (void)v;
   ++*(unsigned *)u;
}

/* at exit (or when the loader unloads the layer): a summary if anything is left (no budget: the driver may be gone) */
static void __attribute__((destructor))
fini(void)
{
   if (!enabled || mtx_trylock(&mtx) != thrd_success)
      return;
   unsigned n = 0;
   xmap_each(&mems, count, &n);
   xmap_each(&imgs, count, &n);
   xmap_each(&bufs, count, &n);
   if (mlog && n)
      summary("exit", NULL, 0);
   mtx_unlock(&mtx);
}
