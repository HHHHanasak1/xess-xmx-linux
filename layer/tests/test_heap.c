/* test_heap.c [--gen xe2|xe3] <bindless zebin> <stateful zebin> <kernel.opt> <out prefix> - heap mode (CMLB)
 * offline check of one kernel: packs both builds (xmx_pack_bindless, xmx_pack), checks that they have the same
 * surfaces in the same order (the bindless surface k is the stateful one with binding-table index k: one descriptor
 * table each) and writes <out>.cmlb plus <out>.pro, the C-built heap prologue (xmx_heap_full_code) of that platform
 * (default xe3) with test surfaces (test_surfaces: the push dwords dense or spread, so that the load takes various
 * sizes; 2 or 4 distinct constants) and sampler pointer 0x40001000, for tests/heap_check.py to compare with the
 * IGA-assembled one. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/cmk.h"
#include "../src/prologue.h"

static uint8_t *
slurp(const char *p, size_t *n)
{
   FILE *f = fopen(p, "rb");
   if (!f)
      return NULL;
   fseek(f, 0, SEEK_END);
   *n = (size_t)ftell(f);
   fseek(f, 0, SEEK_SET);
   uint8_t *d = malloc(*n + 1);
   if (d && fread(d, 1, *n, f) != *n) {
      free(d);
      d = NULL;
   }
   fclose(f);
   return d;
}

/* The argument indices of a kernel's surfaces in a zebin's .ze_info (one kernel per zebin), in the order the packers
 * give them (by argument index): a stateful build's from its binding table (bti_value / arg_index entries), a
 * bindless build's from its bindless image and buffer arguments. -1 if there are more than 24. */
static int
surface_args(const uint8_t *z, size_t n, int bindless, unsigned *out)
{
   char *t = malloc(n + 1);
   for (size_t i = 0; i < n; i++)
      t[i] = z[i] ? (char)z[i] : '\n';
   t[n] = 0;
   int ns = 0;
   char *p = strstr(t, bindless ? "payload_arguments:" : "binding_table_indices:");
   char *end = p ? strstr(p, bindless ? "per_thread_payload_arguments:" : "\n    per_thread") : NULL;
   if (!end && p)
      end = p + strlen(p);
   for (char *e = p ? strstr(p, bindless ? "- arg_type:" : "- bti_value:") : NULL; e && e < end && ns >= 0;) {
      char *next = strstr(e + 1, bindless ? "- arg_type:" : "- bti_value:");
      if (!next || next > end)
         next = end;
      const char saved = *next;
      *next = 0;
      const char *ai = strstr(e, "arg_index:"), *mode = strstr(e, "addrmode:"), *space = strstr(e, "addrspace:");
      const int surface = !bindless || (mode && space && !strncmp(mode + 9 + strspn(mode + 9, " "), "bindless", 8) &&
                                        strncmp(space + 10 + strspn(space + 10, " "), "sampler", 7));
      if (ai && surface) {
         const unsigned a = (unsigned)strtoul(ai + 10, NULL, 10);
         if (ns == 24)
            ns = -1;
         else {
            int k = ns++;
            while (k > 0 && out[k - 1] > a) {
               out[k] = out[k - 1];
               k--;
            }
            out[k] = a;
         }
      }
      *next = saved;
      e = next < end ? next : NULL;
   }
   free(t);
   return ns;
}

int
main(int argc, char **argv)
{
   enum xmx_isa isa = XMX_ISA_XE3;
   if (argc == 7 && !strcmp(argv[1], "--gen") && (!strcmp(argv[2], "xe2") || !strcmp(argv[2], "xe3"))) {
      isa = !strcmp(argv[2], "xe2") ? XMX_ISA_XE2 : XMX_ISA_XE3;
      argv += 2;
      argc -= 2;
   }
   if (argc != 5) {
      fprintf(stderr, "usage: test_heap [--gen xe2|xe3] <bindless zebin> <stateful zebin> <kernel.opt> <out prefix>\n");
      return 2;
   }
   size_t bn, sn, on;
   uint8_t *bz = slurp(argv[1], &bn), *sz = slurp(argv[2], &sn), *opt = slurp(argv[3], &on);
   if (!bz || !sz || !opt) {
      fprintf(stderr, "FAIL read\n");
      return 1;
   }
   uint64_t lws[3];
   xmx_opt_lws(opt, on, lws);
   char err[300] = "";
   size_t mn, cn;
   uint32_t gc;
   uint8_t *cmlb = xmx_pack_bindless(bz, bn, lws, 64, &mn, err, sizeof(err));
   if (!cmlb) {
      printf("FAIL pack_bindless: %s\n", err);
      return 1;
   }
   uint8_t *cmk = xmx_pack(sz, sn, lws, 64, &cn, &gc, err, sizeof(err));
   if (!cmk) {
      printf("FAIL pack stateful: %s\n", err);
      return 1;
   }
   struct xmx_cml k;
   if (!xmx_cmlb_parse(cmlb, mn, &k)) {
      printf("FAIL cmlb_parse\n");
      return 1;
   }
   const uint32_t nb = xmx_rd32(cmlb + XMX_B_NSURF), ns = xmx_rd32(cmk + XMX_H_NSURF);
   const uint32_t smp = xmx_rd32(cmlb + XMX_B_SAMPLER);
   const int smp_st = (xmx_rd32(cmk + XMX_H_BARRIERS) & 0x80000000u) != 0;
   if (nb != ns || (smp != XMX_NO_GC) != smp_st || xmx_rd32(cmlb + XMX_B_GC) != gc) {
      printf("FAIL surfaces %u vs %u, sampler %d vs %d, gc %u vs %u\n", nb, ns, smp != XMX_NO_GC, smp_st,
             xmx_rd32(cmlb + XMX_B_GC), gc);
      return 1;
   }
   /* the same arguments in the same order: surface k of both builds is descriptor table k */
   unsigned ab[24], as[24];
   const int nab = surface_args(bz, bn, 1, ab), nas = surface_args(sz, sn, 0, as);
   if (nab != (int)nb || nas != (int)ns || memcmp(ab, as, ns * sizeof(ab[0]))) {
      printf("FAIL surface arguments: %d in the bindless build, %d in the stateful one, or not the same\n", nab, nas);
      return 1;
   }
   /* not required (the tables follow the argument order), reported: binding-table index k + 1, as in XeSS' kernels
    * compiled from -options; kernels with embedded -vc-payload options bring their own */
   unsigned bti_other = 0;
   for (uint32_t s = 0; s < ns; s++)
      bti_other += xmx_rd32(cmk + XMX_H_BTI + 4 * s) != s + 1;
   /* the test surfaces (heap_check.py has the same): surface s at push dword 1 + s, or with an even surface count
    * 1 + 3s mod 64 (so that the load takes sizes from 3 to 64 dwords); constant 256 (image) or 320 (buffer), and
    * with a surface count divisible by 3 another 0x10000 for odd s (4 distinct bases) */
   struct xmx_heap_surf surf[24];
   for (uint32_t s = 0; s < nb; s++)
      surf[s] = (struct xmx_heap_surf){ nb % 2 ? 1 + s : (1 + 3 * s) % 64, 7,
                                        (xmx_rd32(cmlb + XMX_B_KIND + 4 * s) == XMX_SURF_IMAGE ? 256u : 320u) +
                                           (nb % 3 == 0 && s % 2 ? 0x10000u : 0) };
   size_t pn;
   uint8_t *code = xmx_heap_full_code(&k, surf, 0x40001000u, isa, &pn);
   if (!code) {
      printf("FAIL no heap prologue\n");
      return 1;
   }
   char path[600];
   snprintf(path, sizeof(path), "%s.cmlb", argv[4]);
   FILE *f = fopen(path, "wb");
   fwrite(cmlb, 1, mn, f);
   fclose(f);
   snprintf(path, sizeof(path), "%s.pro", argv[4]);
   f = fopen(path, "wb");
   fwrite(code, 1, pn - k.code_size, f);
   fclose(f);
   printf("ok: %u surfaces (", nb);
   for (uint32_t s = 0; s < nb; s++)
      printf("%s%c@%u", s ? " " : "", xmx_rd32(cmlb + XMX_B_KIND + 4 * s) == XMX_SURF_IMAGE ? 'i' : 'b',
             xmx_rd32(cmlb + XMX_B_SLOT + 4 * s));
   printf("), sampler %s, cross %u bytes, gc %s, code %u -> prologue %zu bytes%s\n",
          smp == XMX_NO_GC ? "none" : "yes", xmx_rd32(cmlb + XMX_H_CROSS_SIZE), gc == XMX_NO_GC ? "no" : "yes",
          k.code_size, pn - k.code_size, bti_other ? ", stateful binding-table indices of their own" : "");
   return 0;
}
