/* test_fill.c - the driver-independent parts of XMX_LAYER_FILL (src/fill.c): what a fill becomes (xfill_plan) against
 * the rules of vkCmdFillBuffer written out a second time, the fill shader's index arithmetic for every plan it is
 * given (each word of the range stored once, nothing else), the shader's shape in its SPIR-V against fill.h, the
 * switch and the line of counters that tests/filltest.c reads.
 * test_fill <dir with fill.spv>          (test_fill env: prints what the environment says, for its own checks) */
#define _GNU_SOURCE
#include "../src/fill.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
static unsigned long long checks;
#define CHECK(c)                                                           \
   do {                                                                    \
      checks++;                                                            \
      if (!(c)) {                                                          \
         if (fails++ < 20)                                                 \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);   \
      }                                                                    \
   } while (0)

/* ---- the rules, a second time ---- */
struct want {
   enum xfill_reason why;
   uint64_t bytes, words, groups;
};

static struct want
rules(uint64_t buf, uint64_t off, uint64_t size, uint64_t min, uint32_t max_groups)
{
   struct want w = { XFILL_R_RANGE, 0, 0, 0 };
   /* "dstOffset must be less than the size of dstBuffer", "dstOffset must be a multiple of 4" */
   if (off >= buf || off % 4)
      return w;
   uint64_t bytes;
   if (size == VK_WHOLE_SIZE) {
      /* to the end of the buffer, rounded down to a multiple of 4 */
      bytes = buf - off;
      bytes -= bytes % 4;
   } else {
      /* "size must be a multiple of 4", "size must be less than or equal to the size of dstBuffer minus dstOffset" */
      if (size % 4 || size > buf - off)
         return w;
      bytes = size;
   }
   w.why = XFILL_R_SMALL;
   if (bytes == 0 || bytes < min)
      return w;
   w.bytes = bytes;
   w.words = bytes / 4;
   w.groups = w.words / XFILL_GROUP_WORDS + (w.words % XFILL_GROUP_WORDS != 0);
   /* one dispatch, and byte offsets below 2^32 (a compiler may compute them in 32 bits) */
   w.why = w.groups > max_groups || w.groups * XFILL_GROUP_WORDS * 4 > 0xffffffffull ? XFILL_R_LARGE : XFILL_OK;
   return w;
}

static void
check_plan(uint64_t buf, uint64_t off, uint64_t size, uint64_t min, uint32_t max_groups)
{
   struct xfill_plan p = { 0, 0, 0 };
   const enum xfill_reason r = xfill_plan(buf, off, size, min, max_groups, &p);
   const struct want w = rules(buf, off, size, min, max_groups);
   CHECK(r == w.why);
   if (r == XFILL_OK && w.why == XFILL_OK) {
      CHECK(p.bytes == w.bytes);
      CHECK(p.words == w.words);
      CHECK(p.groups == w.groups);
      /* the range is inside the buffer and the dispatch covers it */
      CHECK(off + p.bytes <= buf);
      CHECK((uint64_t)p.groups * XFILL_GROUP_WORDS >= p.words);
      CHECK((uint64_t)(p.groups - 1) * XFILL_GROUP_WORDS < p.words);
   }
}

static uint64_t rng = 0x9e3779b97f4a7c15ull;
static uint64_t
rnd(void)
{
   rng ^= rng << 13;
   rng ^= rng >> 7;
   rng ^= rng << 17;
   return rng;
}

/* ---- the shader's arithmetic (fill.comp), in the 32 bits it has ---- */
/* Runs every invocation of a dispatch of `groups` groups over `words` words: hits[i] = how often word i is stored.
 * Returns false if an invocation would store outside the hits array (n entries). */
static bool
shader(uint32_t words, uint32_t groups, uint8_t *hits, size_t n)
{
   const uint64_t invocations = (uint64_t)groups * XFILL_LOCAL;
   for (uint64_t g64 = 0; g64 < invocations; g64++) {
      const uint32_t g = (uint32_t)g64;
      const uint32_t first = g * XFILL_CHUNK_WORDS;                 /* uint arithmetic wraps, as in GLSL */
      if ((uint32_t)(first + XFILL_CHUNK_WORDS) <= words) {
         for (uint32_t k = 0; k < XFILL_CHUNK_WORDS; k++) {
            if ((uint64_t)g * XFILL_CHUNK_WORDS + k >= n)           /* the address is 64 bits wide: no wrap there */
               return false;
            hits[(uint64_t)g * XFILL_CHUNK_WORDS + k]++;
         }
      } else {
         for (uint32_t k = first; k < words; k++) {
            if (k >= n)
               return false;
            hits[k]++;
         }
      }
   }
   return true;
}

static void
check_shader(uint32_t words, uint8_t *hits, size_t n)
{
   struct xfill_plan p;
   if (xfill_plan((uint64_t)words * 4, 0, (uint64_t)words * 4, 0, 0x7fffffff, &p) != XFILL_OK) {
      CHECK(!"plan");
      return;
   }
   memset(hits, 0, n);
   CHECK(shader(p.words, p.groups, hits, n));
   size_t wrong = 0;
   for (size_t i = 0; i < n; i++)
      wrong += hits[i] != (i < words);
   CHECK(wrong == 0);
}

/* ---- the shader's SPIR-V ---- */
static void
check_spv(const char *dir)
{
   char path[700];
   snprintf(path, sizeof(path), "%s/fill.spv", dir);
   FILE *f = fopen(path, "rb");
   if (!f) {
      fprintf(stderr, "missing %s\n", path);
      exit(2);
   }
   static uint32_t w[1 << 14];
   const size_t n = fread(w, 4, sizeof(w) / 4, f);
   fclose(f);
   CHECK(n > 5 && w[0] == 0x07230203);
   uint32_t local[3] = { 0, 0, 0 }, max_stride = 0, push_id = 0, offs[8] = { 0 }, noffs = 0, sets = 0;
   /* the struct named "Push", then its member offsets; the largest array stride is the chunk's */
   for (size_t i = 5; i < n;) {
      const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
      if (!wc || i + wc > n)
         break;
      if (op == 5 && wc >= 3 && !strcmp((const char *)&w[i + 2], "Push"))   /* OpName */
         push_id = w[i + 1];
      if (op == 16 && wc == 6 && w[i + 2] == 17)                             /* OpExecutionMode LocalSize */
         memcpy(local, &w[i + 3], 12);
      if (op == 71 && wc == 4 && w[i + 2] == 6 && w[i + 3] > max_stride)     /* OpDecorate ArrayStride */
         max_stride = w[i + 3];
      if (op == 71 && wc == 4 && (w[i + 2] == 34 || w[i + 2] == 33))         /* OpDecorate DescriptorSet / Binding */
         sets++;
      i += wc;
   }
   for (size_t i = 5; i < n;) {
      const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
      if (!wc || i + wc > n)
         break;
      if (op == 72 && wc == 5 && w[i + 1] == push_id && w[i + 3] == 35 && w[i + 2] < 8) {   /* OpMemberDecorate Offset */
         offs[w[i + 2]] = w[i + 4];
         noffs = w[i + 2] + 1 > noffs ? w[i + 2] + 1 : noffs;
      }
      i += wc;
   }
   CHECK(local[0] == XFILL_LOCAL && local[1] == 1 && local[2] == 1);
   CHECK(max_stride == XFILL_CHUNK_WORDS * 4);
   CHECK(push_id != 0 && noffs == 3);
   CHECK(offs[0] == offsetof(struct xfill_push, addr) && offs[1] == offsetof(struct xfill_push, words) &&
         offs[2] == offsetof(struct xfill_push, value));
   CHECK(sizeof(struct xfill_push) == XFILL_PUSH_BYTES);
   CHECK(sets == 0);   /* no descriptor: a dispatch of it leaves the application's sets alone */
}

/* ---- the switch ---- */
static void
check_env(const char *self, const char *env, const char *want)
{
   char cmd[1200], out[200] = "";
   snprintf(cmd, sizeof(cmd), "env -u XMX_LAYER_FILL -u XMX_LAYER_FILL_MIN -u XMX_LAYER_FILL_ANY_DRIVER %s '%s' env",
            env, self);
   FILE *p = popen(cmd, "r");
   if (p) {
      if (!fgets(out, sizeof(out), p))
         out[0] = 0;
      pclose(p);
   }
   out[strcspn(out, "\n")] = 0;
   checks++;
   if (strcmp(out, want)) {
      fprintf(stderr, "FAIL environment \"%s\": \"%s\", expected \"%s\"\n", env, out, want);
      fails++;
   }
}

int
main(int argc, char **argv)
{
   if (argc > 1 && !strcmp(argv[1], "env")) {
      /* on: xfill_wanted for the engines "vkd3d", "DXVK", "vkd3d-proton", "" and none */
      printf("cs=%d unset=%d bad=%s min=%llu any=%d on=%d%d%d%d%d\n", xfill_cs(), xfill_env_unset(),
             xfill_env_bad() ? xfill_env_bad() : "-", (unsigned long long)xfill_min(), xfill_any_driver(),
             xfill_wanted("vkd3d"), xfill_wanted("DXVK"), xfill_wanted("vkd3d-proton"), xfill_wanted(""),
             xfill_wanted(NULL));
      return 0;
   }
   const char *dir = argc > 1 ? argv[1] : ".";

   /* the fills of the game and of XeSS frame generation, as the layer plans them */
   struct xfill_plan p;
   CHECK(xfill_plan(23134208, 0, 8208648, 65536, 65535, &p) == XFILL_OK && p.words == 2052162 && p.groups == 2005);
   CHECK(xfill_plan(23134208, 18481152, 4608000, 65536, 65535, &p) == XFILL_OK && p.words == 1152000 && p.groups == 1125);
   CHECK(xfill_plan(33554432, 524288, 7154840, 65536, 65535, &p) == XFILL_OK && p.words == 1788710 && p.groups == 1747);
   CHECK(xfill_plan(33554432, 3211264, 2036, 65536, 65535, &p) == XFILL_R_SMALL);
   CHECK(xfill_plan(1048578, 8, VK_WHOLE_SIZE, 65536, 65535, &p) == XFILL_OK && p.bytes == 1048568);
   CHECK(xfill_plan(1048576, 1048576, VK_WHOLE_SIZE, 0, 65535, &p) == XFILL_R_RANGE);
   CHECK(xfill_plan(1048576, 1048572, 8, 0, 65535, &p) == XFILL_R_RANGE);
   CHECK(xfill_plan(1048576, 2, 64, 0, 65535, &p) == XFILL_R_RANGE);
   CHECK(xfill_plan(1048576, 0, 66, 0, 65535, &p) == XFILL_R_RANGE);
   CHECK(xfill_plan(1048576, 0, 0, 0, 65535, &p) == XFILL_R_SMALL);
   CHECK(xfill_plan(1048579, 1048576, VK_WHOLE_SIZE, 0, 65535, &p) == XFILL_R_SMALL);   /* 3 bytes left: none filled */
   /* the largest fill of one dispatch at the device's limit of 65535 groups, and one group more */
   CHECK(xfill_plan(1ull << 40, 0, 65535ull * 4096, 0, 65535, &p) == XFILL_OK && p.groups == 65535);
   CHECK(xfill_plan(1ull << 40, 0, 65535ull * 4096 + 4, 0, 65535, &p) == XFILL_R_LARGE);
   /* a device without that limit (ANV on Xe3: 2^31 - 1): the shader's byte offsets are the limit, 4 GiB */
   CHECK(xfill_plan(1ull << 40, 0, 0xfffffull * 4096, 0, 0x7fffffff, &p) == XFILL_OK && p.groups == 0xfffff);
   CHECK(xfill_plan(1ull << 40, 0, 0xfffffull * 4096 + 4, 0, 0x7fffffff, &p) == XFILL_R_LARGE);
   CHECK(xfill_plan(1ull << 40, 0, 1ull << 32, 0, 0xffffffff, &p) == XFILL_R_LARGE);
   CHECK(xfill_plan(1ull << 40, 0, 0xfffffc00ull * 4, 0, 0xffffffff, &p) == XFILL_R_LARGE);

   /* against the rules: edges of every kind, then random calls */
   static const uint64_t bufs[] = { 1, 3, 4, 5, 8, 63, 64, 65, 4095, 4096, 4097, 65535, 65536, 65537, 65540, 1048576,
                                    1048578, 23134208, 33554432, 1ull << 32, (1ull << 32) + 4, 1ull << 36 };
   static const uint64_t mins[] = { 0, 1, 4, 5, 64, 4096, 65536, 1ull << 33 };
   static const uint32_t maxg[] = { 0, 1, 2, 16, 65535, 0x7fffffff, 0xffffffff };
   for (unsigned b = 0; b < sizeof(bufs) / sizeof(bufs[0]); b++)
      for (unsigned m = 0; m < sizeof(mins) / sizeof(mins[0]); m++)
         for (unsigned g = 0; g < sizeof(maxg) / sizeof(maxg[0]); g++) {
            const uint64_t buf = bufs[b];
            const uint64_t offs[] = { 0, 1, 2, 4, 8, 60, 64, buf / 2, (buf / 2) & ~3ull, buf - 1, (buf - 1) & ~3ull,
                                      buf >= 4 ? buf - 4 : 0, buf, buf + 4 };
            for (unsigned o = 0; o < sizeof(offs) / sizeof(offs[0]); o++) {
               const uint64_t off = offs[o], left = off < buf ? buf - off : 0;
               const uint64_t sizes[] = { 0, 1, 4, 5, 8, 64, 4096, 65532, 65536, 65540, left, left & ~3ull,
                                          (left & ~3ull) + 4, left > 4 ? (left & ~3ull) - 4 : 0, left + 1,
                                          4096ull * maxg[g], 4096ull * maxg[g] + 4, VK_WHOLE_SIZE };
               for (unsigned s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++)
                  check_plan(buf, off, sizes[s], mins[m], maxg[g]);
            }
         }
   for (unsigned i = 0; i < 2000000; i++) {
      const uint64_t buf = (rnd() >> (rnd() % 60)) + 1;
      const uint64_t off = rnd() % 8 ? (rnd() % (buf + 8)) & ~3ull : rnd() % (buf + 8);
      const uint64_t left = off < buf ? buf - off : 0;
      const unsigned kind = rnd() % 8;
      const uint64_t size = kind == 0 ? VK_WHOLE_SIZE : kind == 1 ? rnd() % (left + 9)
                                                                  : (rnd() % (left + 9)) & ~3ull;
      check_plan(buf, off, size, mins[rnd() % 8], maxg[rnd() % 7]);
   }

   /* the shader stores every word of a plan's range once and nothing else: every word count up to 20000, the real
    * fills, counts around groups */
   const size_t n = (32u << 20) / 4 + 4096;
   uint8_t *hits = malloc(n);
   if (!hits)
      return 2;
   for (uint32_t words = 1; words <= 20000; words++)
      check_shader(words, hits, 24000);
   static const uint32_t counts[] = { 2052162, 1152000, 1788710, 8388608, 8388607, 8388609, 1048576 - 1, 1048576,
                                      1048576 + 1, 1048576 + 15, 1048576 + 16, 1048576 + 17 };
   for (unsigned i = 0; i < sizeof(counts) / sizeof(counts[0]); i++)
      check_shader(counts[i], hits, n);
   free(hits);
   /* the largest plan: the last invocation's index arithmetic does not wrap, no index it can use (a chunk's number,
    * a word's number) reaches 2^31, and no byte offset 2^32 */
   CHECK(xfill_plan(1ull << 40, 0, 0xfffffull * 4096, 0, 0x7fffffff, &p) == XFILL_OK);
   CHECK(((uint64_t)p.groups * XFILL_LOCAL - 1) * XFILL_CHUNK_WORDS + XFILL_CHUNK_WORDS <= 0x7fffffffull);
   CHECK(p.words - 1 <= 0x7fffffffu && (uint64_t)p.groups * XFILL_LOCAL <= 0x7fffffffull);
   CHECK((uint64_t)p.groups * XFILL_GROUP_WORDS * 4 <= 0xffffffffull);

   check_spv(dir);

   /* the counters' line, as tests/filltest.c reads it */
   atomic_store(&xfill_stats.seen, 79);
   atomic_store(&xfill_stats.seen_bytes, 385324948);
   atomic_store(&xfill_stats.replaced, 61);
   atomic_store(&xfill_stats.replaced_bytes, 364223540);
   atomic_store(&xfill_stats.left[XFILL_R_SMALL], 14);
   atomic_store(&xfill_stats.left[XFILL_R_STATISTICS], 1);
   char line[900];
   const uint64_t sum = xfill_stats_line(line, sizeof(line));
   unsigned long long a = 0, b = 0, c = 0;
   CHECK(sscanf(line, "fill: %llu vkCmdFillBuffer calls (%llu bytes): %llu replaced", &a, &b, &c) == 3);
   CHECK(a == 79 && b == 385324948 && c == 61);
   CHECK(strstr(line, "61 replaced by a compute dispatch (364223540 bytes), 15 left to the driver (below the "
                      "threshold 14, ") != NULL);
   CHECK(strstr(line, "statistics query 1)") != NULL);
   atomic_fetch_add(&xfill_stats.left[XFILL_R_BUFFER], 1);
   CHECK(xfill_stats_line(line, sizeof(line)) != sum);
   for (int r = 0; r < XFILL_R_N; r++)
      CHECK(strcmp(xfill_reason_name(r), "?") != 0);

   /* the switch. Unset (or empty): the default, which is for vkd3d-proton alone (its engine name exactly); every
    * other engine: off */
   char want[80];
   snprintf(want, sizeof(want), "cs=0 unset=1 bad=- min=65536 any=0 on=%d0000", XFILL_DEFAULT_VKD3D ? 1 : 0);
   check_env(argv[0], "", want);
   check_env(argv[0], "XMX_LAYER_FILL=", want);
   snprintf(want, sizeof(want), "cs=0 unset=1 bad=- min=4 any=1 on=%d0000", XFILL_DEFAULT_VKD3D ? 1 : 0);
   check_env(argv[0], "XMX_LAYER_FILL_MIN=4 XMX_LAYER_FILL_ANY_DRIVER=1", want);
   /* set: "cs" turns it on and "off" turns it off, for every engine */
   check_env(argv[0], "XMX_LAYER_FILL=cs", "cs=1 unset=0 bad=- min=65536 any=0 on=11111");
   check_env(argv[0], "XMX_LAYER_FILL=off", "cs=0 unset=0 bad=- min=65536 any=0 on=00000");
   /* anything else must not replace any fill, for vkd3d-proton either */
   check_env(argv[0], "XMX_LAYER_FILL=CS", "cs=0 unset=0 bad=CS min=65536 any=0 on=00000");
   check_env(argv[0], "XMX_LAYER_FILL=1", "cs=0 unset=0 bad=1 min=65536 any=0 on=00000");
   check_env(argv[0], "XMX_LAYER_FILL=on", "cs=0 unset=0 bad=on min=65536 any=0 on=00000");
   check_env(argv[0], "XMX_LAYER_FILL=OFF", "cs=0 unset=0 bad=OFF min=65536 any=0 on=00000");
   check_env(argv[0], "XMX_LAYER_FILL=driver", "cs=0 unset=0 bad=driver min=65536 any=0 on=00000");
   check_env(argv[0], "XMX_LAYER_FILL=fixed", "cs=0 unset=0 bad=fixed min=65536 any=0 on=00000");
   /* the threshold is a whole number of bytes */
   check_env(argv[0], "XMX_LAYER_FILL=cs XMX_LAYER_FILL_MIN=4", "cs=1 unset=0 bad=- min=4 any=0 on=11111");
   check_env(argv[0], "XMX_LAYER_FILL=cs XMX_LAYER_FILL_MIN=0x100000", "cs=1 unset=0 bad=- min=1048576 any=0 on=11111");
   check_env(argv[0], "XMX_LAYER_FILL=cs XMX_LAYER_FILL_MIN=64k", "cs=1 unset=0 bad=- min=65536 any=0 on=11111");
   check_env(argv[0], "XMX_LAYER_FILL=cs XMX_LAYER_FILL_MIN=", "cs=1 unset=0 bad=- min=65536 any=0 on=11111");
   check_env(argv[0], "XMX_LAYER_FILL=cs XMX_LAYER_FILL_ANY_DRIVER=1", "cs=1 unset=0 bad=- min=65536 any=1 on=11111");
   check_env(argv[0], "XMX_LAYER_FILL=cs XMX_LAYER_FILL_ANY_DRIVER=0", "cs=1 unset=0 bad=- min=65536 any=0 on=11111");

   printf("test_fill: unset XMX_LAYER_FILL means %s for engine vkd3d (XFILL_DEFAULT_VKD3D), off for every other\n",
          XFILL_DEFAULT_VKD3D ? "cs" : "off");
   printf("test_fill: %llu checks, %d failed\n", checks, fails);
   return fails ? 1 : 0;
}
