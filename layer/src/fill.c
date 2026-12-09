/* fill.c - see fill.h: the parts of XMX_LAYER_FILL that need no driver. */
#define _GNU_SOURCE
#include "fill.h"

#include "engine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>

/* ---- XMX_LAYER_FILL, XMX_LAYER_FILL_MIN, XMX_LAYER_FILL_ANY_DRIVER ---- */
static once_flag env_once = ONCE_FLAG_INIT;
static bool env_cs, env_unset = true, env_any;
static const char *env_bad;
static uint64_t env_min = XFILL_MIN_DEFAULT;

static void
env_init(void)
{
   const char *e = getenv("XMX_LAYER_FILL");
   if (e && *e) {
      env_unset = false;
      if (!strcmp(e, "cs"))
         env_cs = true;
      else if (strcmp(e, "off"))
         env_bad = e;   /* a value that is not understood must not replace any fill */
   }
   e = getenv("XMX_LAYER_FILL_MIN");
   if (e && *e) {
      char *end;
      const unsigned long long v = strtoull(e, &end, 0);
      if (end != e && !*end)
         env_min = v;
   }
   e = getenv("XMX_LAYER_FILL_ANY_DRIVER");
   env_any = e && !strcmp(e, "1");
}

bool
xfill_cs(void)
{
   call_once(&env_once, env_init);
   return env_cs;
}

bool
xfill_env_unset(void)
{
   call_once(&env_once, env_init);
   return env_unset;
}

bool
xfill_wanted(const char *engine)
{
   call_once(&env_once, env_init);
   return env_unset ? XFILL_DEFAULT_VKD3D && xmx_engine_is_vkd3d(engine) : env_cs;
}

const char *
xfill_env_bad(void)
{
   call_once(&env_once, env_init);
   return env_bad;
}

uint64_t
xfill_min(void)
{
   call_once(&env_once, env_init);
   return env_min;
}

bool
xfill_any_driver(void)
{
   call_once(&env_once, env_init);
   return env_any;
}

/* ---- what a fill becomes ----
 * Vulkan 1.4, vkCmdFillBuffer: dstOffset is less than the buffer's size and a multiple of 4; size is a multiple of 4,
 * greater than 0 and at most the size minus dstOffset, or VK_WHOLE_SIZE: then the buffer is filled from dstOffset to
 * its end, and "if VK_WHOLE_SIZE is used and the remaining size of the buffer is not a multiple of 4, then the nearest
 * smaller multiple is used". A call that breaks one of these rules is passed on as it is (RANGE).
 * The shader stores XFILL_CHUNK_WORDS words per invocation. Its index arithmetic is 32 bits wide; where an index
 * becomes an address it counts as a signed number (SPIR-V's access chains), and a compiler may multiply it by the
 * element size in 32 bits (Mesa does for a chain that is declared in bounds: nir_lower_explicit_io.c). So every byte
 * offset up to 4 * groups * XFILL_GROUP_WORDS has to stay below 2^32 (fill.comp): a fill of 4 GiB or more is the
 * driver's (LARGE). */
enum xfill_reason
xfill_plan(VkDeviceSize buf_size, VkDeviceSize off, VkDeviceSize size, uint64_t min_bytes, uint32_t max_groups,
           struct xfill_plan *out)
{
   if (off >= buf_size || (off & 3))
      return XFILL_R_RANGE;
   const VkDeviceSize bytes = size == VK_WHOLE_SIZE ? (buf_size - off) & ~(VkDeviceSize)3 : size;
   if ((bytes & 3) || bytes > buf_size - off)
      return XFILL_R_RANGE;
   if (bytes == 0 || bytes < min_bytes)
      return XFILL_R_SMALL;
   const uint64_t words = bytes / 4;
   const uint64_t groups = (words + XFILL_GROUP_WORDS - 1) / XFILL_GROUP_WORDS;
   if (groups > max_groups || groups * XFILL_GROUP_WORDS * 4 > UINT32_MAX)
      return XFILL_R_LARGE;
   out->bytes = bytes;
   out->words = (uint32_t)words;
   out->groups = (uint32_t)groups;
   return XFILL_OK;
}

/* ---- counters ---- */
struct xfill_stats xfill_stats;

const char *
xfill_reason_name(enum xfill_reason r)
{
   static const char *const names[XFILL_R_N] = {
      [XFILL_OK] = "replaced",
      [XFILL_R_SMALL] = "below the threshold",
      [XFILL_R_BUFFER] = "no device address",
      [XFILL_R_RANGE] = "not a valid range",
      [XFILL_R_LARGE] = "too large",
      [XFILL_R_ADDRESS] = "no usable address",
      [XFILL_R_SECONDARY] = "secondary command buffer",
      [XFILL_R_FAMILY] = "queue family",
      [XFILL_R_CONDITIONAL] = "conditional rendering",
      [XFILL_R_STATISTICS] = "statistics query",
   };
   return (unsigned)r < XFILL_R_N ? names[r] : "?";
}

uint64_t
xfill_stats_line(char *buf, size_t n)
{
   const uint64_t seen = atomic_load(&xfill_stats.seen), rep = atomic_load(&xfill_stats.replaced);
   uint64_t sum = seen * 1000003u + rep, left = 0;
   char why[400] = "";
   for (unsigned r = XFILL_R_SMALL; r < XFILL_R_N; r++) {
      const uint64_t k = atomic_load(&xfill_stats.left[r]);
      left += k;
      sum = sum * 31 + k;
      snprintf(why + strlen(why), sizeof(why) - strlen(why), "%s%s %llu", r == XFILL_R_SMALL ? "" : ", ",
               xfill_reason_name(r), (unsigned long long)k);
   }
   snprintf(buf, n,
            "fill: %llu vkCmdFillBuffer calls (%llu bytes): %llu replaced by a compute dispatch (%llu bytes), %llu "
            "left to the driver (%s)",
            (unsigned long long)seen, (unsigned long long)atomic_load(&xfill_stats.seen_bytes),
            (unsigned long long)rep, (unsigned long long)atomic_load(&xfill_stats.replaced_bytes),
            (unsigned long long)left, why);
   return sum;
}
