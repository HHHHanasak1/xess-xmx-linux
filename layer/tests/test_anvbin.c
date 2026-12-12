/* test_anvbin.c - parse and rewrite of the driver's serialized shaders.
 * test_anvbin <blob>... : each blob (a shader object binary exported by ANV 26.1.2) must parse completely and be
 * written back byte-identical, BLAKE3 included. A one-byte change of the payload must change the recomputed hash.
 * test_anvbin -v <driverInfo> <file>... : the same with the layout table of that Mesa version (e.g. "Mesa 27.0.0"),
 * for the exports of `probe export`: <name>.so is a shader object (80-byte header), <name>.pb a pipeline binary (the
 * payload alone, no hash to check).
 * test_anvbin --builds : which build of a Mesa version wrote a template (anvbin_detect), on made-up binaries: for every
 * version of the table and each of its builds (Mesa as released, this project's patched driver, a build with the
 * performance series) a binary written with that layout is taken by that layout alone, whatever the bytes of the
 * blocks that differ; and the heap template's push range is read where the layout has it. No driver needed.
 * test_anvbin -f <fixture.hex>... : the same on what real drivers exported (tests/fixtures: the layer's template as a
 * pipeline binary, as hexadecimal text; the lines "# driverInfo: <string>" and "# build: mesa|patched|perf" say what
 * wrote it): the build is found, by one layout only, and the binary is written back byte-identical. And the rule of
 * the modes that are on without their switch (src/engine.h), asked as the layer asks it: next to a build with the
 * performance series and next to Mesa as released they act for vkd3d-proton, next to the patched driver they do not.
 * Prints counts and sizes only. */
#include "../src/anvbin.h"
#include "../src/engine.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *
rd(const char *p, size_t *n)
{
   FILE *f = fopen(p, "rb");
   if (!f)
      return NULL;
   fseek(f, 0, SEEK_END);
   long sz = ftell(f);
   fseek(f, 0, SEEK_SET);
   uint8_t *b = malloc(sz ? sz : 1);
   *n = fread(b, 1, sz, f);
   fclose(f);
   return b;
}

/* ---- --builds ---- */
#define ANV_SET_PUSH_CONSTANTS 253
#define ANV_INLINE_PUSH_LDW 255
#define ANV_INLINE_PUSH_UDW 254

static const enum anvbin_build all_builds[] = { ANVBIN_BUILD_MESA, ANVBIN_BUILD_PATCHED, ANVBIN_BUILD_PERF };

/* the layout of a build of a version; false if the version has no such build */
static bool
layout_of(const struct anv_layout *L, enum anvbin_build build, struct anv_layout *out)
{
   switch (build) {
   case ANVBIN_BUILD_MESA:
      *out = *L;
      return true;
   case ANVBIN_BUILD_PATCHED:
      return anv_layout_patched(L, out);
   case ANVBIN_BUILD_PERF:
      return anv_layout_perf(L, out);
   default:
      return false;
   }
}

/* one push range, written where the layout has its fields; the bytes the fields leave are `fill` */
static void
put_range(const struct anv_layout *L, uint8_t *r, uint8_t fill, unsigned set, unsigned start, unsigned length)
{
   memset(r, fill, L->pr_size);
   r[L->pr_set] = (uint8_t)set;
   r[L->pr_start] = (uint8_t)start;
   if (L->pr_start_size == 2)
      r[L->pr_start + 1] = (uint8_t)(start >> 8);
   r[L->pr_length] = (uint8_t)length;
}

/* A template of layout L: `fill` in every block whose size a layout decides or that follows one (prog_data past the
 * fields the parser reads, statistics, push ranges, dynamic descriptors), `inl` inline dwords, `heap`: the bind map of
 * the heap template. code[] and stats[] must outlive the result. */
static void
make_template(const struct anv_layout *L, uint8_t fill, unsigned inl, bool heap, const uint8_t *code, uint8_t *stats,
              struct anvbin *b)
{
   memset(b, 0, sizeof(*b));
   b->L = L;
   b->stage = STAGE_COMPUTE;
   b->code = code;
   b->code_len = 64;
   memset(b->prog_data, fill, L->pd_size);
   const uint32_t stage = STAGE_COMPUTE, zero = 0;
   memcpy(b->prog_data + L->stage, &stage, 4);
   if (L->num_relocs >= 0)
      memcpy(b->prog_data + L->num_relocs, &zero, 4);
   b->num_relocs = 0;
   b->num_stats = 1;
   memset(stats, fill, L->stats_size);
   b->stats = stats;
   b->instance_multiplier = fill;
   b->used_descriptors = fill;
   b->fully_promoted = fill;
   b->push_set_buffer = fill;
   memset(b->blake3s, fill, sizeof(b->blake3s));
   b->layout_type = heap ? L->layout_type_heap : L->layout_type_direct;
   b->binding_mask = fill;
   b->surface_count = heap ? 0 : 3;
   b->sampler_count = heap ? 0 : 1;
   memset(b->surf, fill, (size_t)b->surface_count * SIZEOF_BINDING);
   memset(b->samp, fill, (size_t)b->sampler_count * SIZEOF_BINDING);
   memset(b->input_att, fill, L->input_att_size);
   put_range(L, b->push_ranges, fill, ANV_SET_PUSH_CONSTANTS, 0, 8);
   for (unsigned i = 1; i < 4; i++)
      put_range(L, b->push_ranges + i * L->pr_size, fill, fill, fill | (unsigned)fill << 8, fill);
   const uint8_t heap_dwords[6] = { L->inl_num_wg[0], L->inl_num_wg[1], L->inl_num_wg[2], 70, ANV_INLINE_PUSH_LDW,
                                    ANV_INLINE_PUSH_UDW };
   b->inline_count = (uint8_t)inl;
   for (unsigned i = 0; i < inl; i++)
      b->inline_dwords[i] = heap && i < 6 ? heap_dwords[i] : fill;
   b->used_surface_sets = fill;
   b->used_sampler_sets = fill;
   b->pushed_sets = fill;
   memset(b->dyn_desc, fill, L->dyn_desc_size);
   b->inferred_behavior = fill;
}

static int
test_builds(void)
{
   static const uint8_t fills[] = { 0, 1, 8, 16, 0xff };
   uint8_t code[64], stats[128];
   for (unsigned i = 0; i < sizeof(code); i++)
      code[i] = (uint8_t)(i * 7 + 1);
   int cases = 0, bad = 0;
   for (unsigned v = 0; v < sizeof(anv_layouts) / sizeof(anv_layouts[0]); v++) {
      const struct anv_layout *L = &anv_layouts[v];
      unsigned nbuilds = 0;
      for (unsigned bi = 0; bi < 3; bi++) {
         struct anv_layout lb;
         if (!layout_of(L, all_builds[bi], &lb))
            continue;
         nbuilds++;
         for (unsigned fi = 0; fi < sizeof(fills); fi++)
            for (unsigned inl = 0; inl <= L->max_inline; inl++) {
               struct anvbin t, p;
               make_template(&lb, fills[fi], inl, false, code, stats, &t);
               size_t n;
               uint8_t *d = anvbin_write(&t, &n);
               struct anv_layout out;
               char err[200] = "";
               const enum anvbin_build got = d ? anvbin_detect(L, d, n, 0, &out, &p, err, sizeof(err)) :
                                                 ANVBIN_BUILD_NONE;
               size_t wn = 0;
               uint8_t *w = got != ANVBIN_BUILD_NONE ? anvbin_write(&p, &wn) : NULL;
               const bool ok = got == all_builds[bi] && out.pd_size == lb.pd_size &&
                               out.push_ranges_size == lb.push_ranges_size && w && wn == n && !memcmp(w, d, n);
               cases++;
               if (!ok) {
                  bad++;
                  printf("%s written as %s, fill %#x, %u inline dwords: found %s (%s)\n", L->version,
                         anvbin_build_name(all_builds[bi]), fills[fi], inl, anvbin_build_name(got), err);
               }
               free(w);
               free(d);
            }
         /* the heap template: its push range 0 is read where this build has the fields */
         if (lb.dyn_state_base) {
            struct anvbin t;
            uint8_t so = 0;
            char info[300];
            make_template(&lb, 0, 6, true, code, stats, &t);
            const bool good = anvbin_heap_template(&t, &so, info, sizeof(info)) && so == 70;
            /* each field wrong in turn: start 1, start 256 (the high byte of a 16-bit start), length 7, another set */
            put_range(&lb, t.push_ranges, 0, ANV_SET_PUSH_CONSTANTS, 1, 8);
            const bool r1 = anvbin_heap_template(&t, &so, info, sizeof(info));
            put_range(&lb, t.push_ranges, 0, ANV_SET_PUSH_CONSTANTS, 256, 8);
            const bool r2 = lb.pr_start_size == 2 && anvbin_heap_template(&t, &so, info, sizeof(info));
            put_range(&lb, t.push_ranges, 0, ANV_SET_PUSH_CONSTANTS, 0, 7);
            const bool r3 = anvbin_heap_template(&t, &so, info, sizeof(info));
            put_range(&lb, t.push_ranges, 0, 0, 0, 8);
            const bool r4 = anvbin_heap_template(&t, &so, info, sizeof(info));
            /* and a range that is right for the other struct only is refused */
            struct anv_layout other;
            bool r5 = false;
            if (layout_of(L, all_builds[bi] == ANVBIN_BUILD_PERF ? ANVBIN_BUILD_MESA : ANVBIN_BUILD_PERF, &other)) {
               memset(t.push_ranges, 0, sizeof(t.push_ranges));
               put_range(&other, t.push_ranges, 0, ANV_SET_PUSH_CONSTANTS, 0, 8);
               r5 = anvbin_heap_template(&t, &so, info, sizeof(info));
            }
            cases++;
            if (!good || r1 || r2 || r3 || r4 || r5) {
               bad++;
               printf("%s, %s: heap template check: good %d, wrong ones taken %d %d %d %d %d\n", L->version,
                      anvbin_build_name(all_builds[bi]), good, r1, r2, r3, r4, r5);
            }
         }
      }
      printf("%s %u build(s)\n", L->version, nbuilds);
   }
   printf("test_anvbin --builds: %d cases, %d failed\n", cases, bad);
   return bad != 0 || cases == 0;
}

/* ---- -f ---- */
/* a fixture: "#" lines (driverInfo, build), then hexadecimal bytes */
static uint8_t *
rd_fixture(const char *path, size_t *n, char *driver_info, size_t dlen, char *build, size_t blen)
{
   FILE *f = fopen(path, "r");
   if (!f)
      return NULL;
   uint8_t *d = malloc(1);
   size_t cap = 1;
   char line[600];
   *n = 0;
   driver_info[0] = build[0] = 0;
   while (fgets(line, sizeof(line), f)) {
      line[strcspn(line, "\r\n")] = 0;
      if (line[0] == '#') {
         if (!strncmp(line, "# driverInfo: ", 14))
            snprintf(driver_info, dlen, "%s", line + 14);
         else if (!strncmp(line, "# build: ", 9))
            snprintf(build, blen, "%s", line + 9);
         continue;
      }
      for (const char *c = line; isxdigit((unsigned char)c[0]) && isxdigit((unsigned char)c[1]); c += 2) {
         if (*n == cap) {
            cap *= 2;
            d = realloc(d, cap);
         }
         unsigned v;
         sscanf(c, "%2x", &v);
         d[(*n)++] = (uint8_t)v;
      }
   }
   fclose(f);
   return d;
}

static int
test_fixtures(int argc, char **argv)
{
   int ok = 0, bad = 0;
   int acting[4] = { 0 }, standing[4] = { 0 };   /* per build: files whose driver the defaults act next to / not */
   for (int i = 0; i < argc; i++) {
      const char *name = strrchr(argv[i], '/') ? strrchr(argv[i], '/') + 1 : argv[i];
      char driver_info[256], build[32], err[200] = "";
      size_t n;
      uint8_t *d = rd_fixture(argv[i], &n, driver_info, sizeof(driver_info), build, sizeof(build));
      const struct anv_layout *L = d ? anv_layout_for(driver_info) : NULL;
      const enum anvbin_build want = !d ? ANVBIN_BUILD_NONE :
                                     !strcmp(build, "mesa") ? ANVBIN_BUILD_MESA :
                                     !strcmp(build, "patched") ? ANVBIN_BUILD_PATCHED :
                                     !strcmp(build, "perf") ? ANVBIN_BUILD_PERF : ANVBIN_BUILD_NONE;
      if (!L || want == ANVBIN_BUILD_NONE) {
         printf("%s: %s\n", name, !d ? "unreadable" : !L ? "no layout table for its driverInfo" : "no build line");
         bad++;
         free(d);
         continue;
      }
      /* each layout of the version by itself: only the one of the build may take it */
      unsigned takes = 0;
      for (unsigned bi = 0; bi < 3; bi++) {
         struct anv_layout lb;
         struct anvbin p;
         char e[200];
         if (layout_of(L, all_builds[bi], &lb) && anvbin_parse(&lb, d, n, 0, 0, 0, &p, e, sizeof(e)))
            takes |= 1u << bi;
      }
      struct anv_layout out = *L;
      struct anvbin b;
      memset(&b, 0, sizeof(b));
      const enum anvbin_build got = anvbin_detect(L, d, n, 0, &out, &b, err, sizeof(err));
      size_t wn = 0;
      uint8_t *w = got != ANVBIN_BUILD_NONE ? anvbin_write(&b, &wn) : NULL;
      const bool same = w && wn == n && !memcmp(w, d, n);
      /* XMX_LAYER_FSR, XMX_LAYER_FILL and XMX_LAYER_SUBMIT_BARRIER with nothing set, in a game on vkd3d-proton: the
       * layer hands engine.h the predicate that also picks its layout slot (layer.c, x_CreateDevice) */
      const bool acts = xmx_default_acts(XMX_ENGINE_VKD3D, anvbin_build_is_patched_driver(got));
      const bool good = got == want && same && takes == 1u << (want - ANVBIN_BUILD_MESA) &&
                        acts == (want != ANVBIN_BUILD_PATCHED) && !xmx_default_acts("DXVK", false);
      printf("%s: %s, %zu bytes: %s (prog_data %u, push ranges %u bytes), layouts that take it %#x, round trip %s, "
             "%u surfaces, %u samplers, %u inline dwords, the modes' defaults for vkd3d-proton %s%s%s\n", name,
             driver_info, n, anvbin_build_name(got), out.pd_size, out.push_ranges_size, takes,
             same ? "identical" : "DIFFERS", b.surface_count, b.sampler_count, b.inline_count,
             acts ? "act" : "stand back", good ? "" : " - NOT the build it is: ", good ? "" : build);
      if (good)
         (acts ? acting : standing)[got]++;
      if (good)
         ok++;
      else
         bad++;
      free(w);
      free(d);
   }
   printf("test_anvbin -f: %d ok, %d failed; the modes' defaults act next to %d build(s) with the performance series "
          "and %d of Mesa as released, and stand back from %d patched driver(s)\n", ok, bad,
          acting[ANVBIN_BUILD_PERF], acting[ANVBIN_BUILD_MESA], standing[ANVBIN_BUILD_PATCHED]);
   return bad != 0 || ok == 0;
}

int
main(int argc, char **argv)
{
   if (argc >= 2 && !strcmp(argv[1], "--builds"))
      return test_builds();
   if (argc >= 3 && !strcmp(argv[1], "-f"))
      return test_fixtures(argc - 2, argv + 2);
   const struct anv_layout *L = &anv_layouts[0];   /* 26.1.2 blobs */
   int first = 1;
   if (argc >= 3 && !strcmp(argv[1], "-v")) {
      L = anv_layout_for(argv[2]);
      if (!L) {
         printf("test_anvbin: no layout table for \"%s\"\n", argv[2]);
         return 1;
      }
      first = 3;
   }
   int ok = 0, bad = 0;
   for (int i = first; i < argc; i++) {
      size_t n, wn;
      uint8_t *d = rd(argv[i], &n);
      struct anvbin b;
      char err[200];
      const char *name = strrchr(argv[i], '/') ? strrchr(argv[i], '/') + 1 : argv[i];
      const size_t len = strlen(name);
      const size_t hdr = len > 3 && !strcmp(name + len - 3, ".pb") ? 0 : 80;
      if (!d || !anvbin_parse(L, d, n, hdr, 0, 0, &b, err, sizeof(err))) {
         printf("%s: parse failed (%s): %s\n", name, L->version, d ? err : "unreadable");
         bad++;
         free(d);
         continue;
      }
      uint8_t *w = anvbin_write(&b, &wn);
      const bool same = w && wn == n && !memcmp(w, d, n);
      /* a changed payload byte must give another hash */
      bool hash_moves = false;
      if (same && b.code_len && hdr) {
         uint8_t *c = malloc(b.code_len);
         memcpy(c, b.code, b.code_len);
         c[0] ^= 1;
         struct anvbin b2 = b;
         b2.code = c;
         size_t n2;
         uint8_t *w2 = anvbin_write(&b2, &n2);
         hash_moves = w2 && n2 == n && memcmp(w2 + 48, d + 48, 32) != 0;
         free(w2);
         free(c);
      }
      printf("%s: %zu bytes, code %u, surfaces %u, samplers %u, inline dwords %u, layout %u, round trip %s, hash %s\n",
             name, n, b.code_len, b.surface_count, b.sampler_count, b.inline_count, b.layout_type,
             same ? "identical" : "DIFFERS", !hdr ? "- (pipeline binary)" : hash_moves ? "follows the payload" :
             "DOES NOT CHANGE");
      if (same && (hash_moves || !hdr))
         ok++;
      else
         bad++;
      free(w);
      free(d);
   }
   printf("test_anvbin (%s): %d ok, %d failed\n", L->version, ok, bad);
   return bad != 0 || ok == 0;
}
