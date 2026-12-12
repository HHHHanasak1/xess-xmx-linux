/* prologue.c - see prologue.h. The instruction sequence is the one of tools/prologue_asm.py (prologue_lines); the
 * encodings come from prologue_table.inc, one table per instruction set. */
#include "prologue.h"

#include <stdlib.h>
#include <string.h>

struct pro_table {
   uint8_t clr[2][16];        /* r2 / r3 = 0 */
   uint8_t imm[32][16];       /* dword i of r2..r3 = immediate (at imm_off) */
   unsigned imm_off;
   uint8_t gc[32 * 3][16];    /* [slot * 3 + i]: dword slot of r2..r3 = num_workgroups[i] */
   uint8_t tid[16];
   uint8_t r1clr[16];
   uint8_t and41[16], shr42[16], and42[16], shr43[16];
   unsigned and41_off, shr42_off, and42_off, shr43_off;
   uint8_t lid[3][16];
};

#include "prologue_table.inc"

static int
log2_exact(uint32_t v)
{
   if (!v || (v & (v - 1)))
      return -1;
   int s = 0;
   while (v >>= 1)
      s++;
   return s;
}

static void
put(uint8_t **p, const uint8_t enc[16])
{
   memcpy(*p, enc, 16);
   *p += 16;
}

static void
put_imm(uint8_t **p, const uint8_t enc[16], unsigned off, uint32_t v)
{
   memcpy(*p, enc, 16);
   (*p)[off] = v;
   (*p)[off + 1] = v >> 8;
   (*p)[off + 2] = v >> 16;
   (*p)[off + 3] = v >> 24;
   *p += 16;
}

uint8_t *
xmx_prologue(const struct xmx_cml *k, enum xmx_isa isa, size_t *n)
{
   if ((unsigned)isa >= XMX_ISA_COUNT)
      return NULL;
   const struct pro_table *T = &pro_tables[isa];
   const uint8_t *h = k->hdr;
   const uint32_t lx = xmx_rd32(h + XMX_H_LWS), ly = xmx_rd32(h + XMX_H_LWS + 4);
   const uint32_t cross = xmx_rd32(h + XMX_H_CROSS_SIZE);
   const int sx = log2_exact(lx), sxy = log2_exact(lx * ly);
   if (sx < 0 || sxy < 0 || log2_exact(ly) < 0 || cross > 128)
      return NULL;
   unsigned nreg = (cross + 63) / 64;
   if (nreg < 1)
      nreg = 1;
   if (k->gc_off != XMX_NO_GC && (k->gc_off % 4 || k->gc_off / 4 + 2 >= nreg * 16))
      return NULL;
   uint8_t *buf = malloc(16 * (2 + 32 + 3 + 9)), *p = buf;
   if (!buf)
      return NULL;
   for (unsigned r = 0; r < nreg; r++)
      put(&p, T->clr[r]);
   for (unsigned i = 0; i < nreg * 16; i++) {
      const uint32_t v = 4 * i < 128 ? xmx_rd32(h + XMX_H_CROSS + 4 * i) : 0;
      if (v && 4 * i < cross)
         put_imm(&p, T->imm[i], T->imm_off, v);
   }
   if (k->gc_off != XMX_NO_GC)
      for (unsigned i = 0; i < 3; i++)
         put(&p, T->gc[(k->gc_off / 4 + i) * 3 + i]);
   put(&p, T->tid);
   put(&p, T->r1clr);
   put_imm(&p, T->and41, T->and41_off, lx - 1);
   put_imm(&p, T->shr42, T->shr42_off, (uint32_t)sx);
   put_imm(&p, T->and42, T->and42_off, ly - 1);
   put_imm(&p, T->shr43, T->shr43_off, (uint32_t)sxy);
   for (unsigned i = 0; i < 3; i++)
      put(&p, T->lid[i]);
   *n = p - buf;
   return buf;
}

uint8_t *
xmx_full_code(const struct xmx_cml *k, enum xmx_isa isa, size_t *n)
{
   size_t pn;
   uint8_t *pro = xmx_prologue(k, isa, &pn);
   if (!pro)
      return NULL;
   uint8_t *c = malloc(pn + k->code_size);
   if (c) {
      memcpy(c, pro, pn);
      memcpy(c + pn, k->code, k->code_size);
      *n = pn + k->code_size;
   }
   free(pro);
   return c;
}

/* ---- heap mode (tools/prologue_asm.py, heap_prologue_lines) ---- */
struct hpro_table {
   uint8_t clr[4][16];            /* r2..r5 = 0 */
   uint8_t imm[64][16];           /* dword i of r2..r5 = immediate */
   unsigned imm_off;
   uint8_t shl[64][16];           /* r24.0 = push dword w (r20..r23) << immediate */
   unsigned shl_off;
   uint8_t base[4][16];           /* r25.j = r1.3 (the heap's surface offset) + immediate */
   unsigned base_off;
   uint8_t put2[64 * 4][16];      /* [slot * 4 + j]: dword slot of r2..r5 = r24.0 + r25.j */
   uint8_t gc[64 * 3][16];        /* [slot * 3 + i]: dword slot of r2..r5 = num_workgroups[i] (r1.i) */
   uint8_t load[8][16];           /* r20.. = the first 1, 2, 3, 4, 8, 16, 32 or 64 push dwords */
   uint8_t addr[16], wait[16], tid[16], r1clr[16];
   uint8_t and41[16], shr42[16], and42[16], shr43[16];
   unsigned and41_off, shr42_off, and42_off, shr43_off;
   uint8_t lid[3][16];
};

#include "heap_prologue_table.inc"

uint8_t *
xmx_heap_full_code(const struct xmx_cml *k, const struct xmx_heap_surf *surf, uint32_t sampler_handle,
                   enum xmx_isa isa, size_t *n)
{
   if ((unsigned)isa >= XMX_ISA_COUNT)
      return NULL;
   const struct hpro_table *T = &hpro_tables[isa];
   const uint8_t *h = k->hdr;
   const uint32_t lx = xmx_rd32(h + XMX_H_LWS), ly = xmx_rd32(h + XMX_H_LWS + 4);
   const uint32_t cross = xmx_rd32(h + XMX_H_CROSS_SIZE), nsurf = xmx_rd32(h + XMX_B_NSURF);
   const uint32_t smp = xmx_rd32(h + XMX_B_SAMPLER);
   const int sx = log2_exact(lx), sxy = log2_exact(lx * ly);
   if (sx < 0 || sxy < 0 || log2_exact(ly) < 0 || cross > XMX_CMLB_CROSS || nsurf > 24)
      return NULL;
   unsigned nreg = (cross + 63) / 64;
   if (nreg < 1)
      nreg = 1;
   if (k->gc_off != XMX_NO_GC && (k->gc_off % 4 || k->gc_off / 4 + 2 >= nreg * 16))
      return NULL;
   for (uint32_t s = 0; s < nsurf; s++)
      if (surf[s].dword >= 64 || surf[s].shift > 31 || xmx_rd32(h + XMX_B_SLOT + 4 * s) / 4 >= nreg * 16)
         return NULL;
   if (smp != XMX_NO_GC && (smp % 4 || smp / 4 >= nreg * 16))   /* indexes T->imm below, as the slots do put2 */
      return NULL;
   /* the push data load: the fewest dwords that hold every table's index */
   static const unsigned sizes[8] = { 1, 2, 3, 4, 8, 16, 32, 64 };
   unsigned need = 1, li = 0;
   for (uint32_t s = 0; s < nsurf; s++)
      if (surf[s].dword + 1 > need)
         need = surf[s].dword + 1;
   while (sizes[li] < need)
      li++;
   /* the handles' bases surfaces_offset + constant, one per distinct constant (vkd3d-proton: images, raw buffers) */
   uint32_t consts[4];
   unsigned nc = 0, ci[24];
   for (uint32_t s = 0; s < nsurf; s++) {
      unsigned j = 0;
      while (j < nc && consts[j] != surf[s].constant)
         j++;
      if (j == nc) {
         if (nc == 4)
            return NULL;
         consts[nc++] = surf[s].constant;
      }
      ci[s] = j;
   }
   const size_t max = 16 * (2 + 4 + 4 + 64 + 3 + 1 + 9 + 1 + 2 * nsurf);
   uint8_t *buf = malloc(max + k->code_size), *p = buf;
   if (!buf)
      return NULL;
   if (nsurf) {
      /* the load first: its latency is spent on the cross-thread data and the local ids. r1.3 is read here, before
       * the local ids overwrite r1 */
      put(&p, T->addr);
      put(&p, T->load[li]);
      for (unsigned j = 0; j < nc; j++)
         put_imm(&p, T->base[j], T->base_off, consts[j]);
   }
   for (unsigned r = 0; r < nreg; r++)
      put(&p, T->clr[r]);
   for (unsigned i = 0; i < nreg * 16; i++) {
      const uint32_t v = xmx_rd32(h + XMX_B_CROSS + 4 * i);
      if (v && 4 * i < cross)
         put_imm(&p, T->imm[i], T->imm_off, v);
   }
   if (k->gc_off != XMX_NO_GC)
      for (unsigned i = 0; i < 3; i++)
         put(&p, T->gc[(k->gc_off / 4 + i) * 3 + i]);
   if (smp != XMX_NO_GC)
      put_imm(&p, T->imm[smp / 4], T->imm_off, sampler_handle);
   put(&p, T->tid);
   put(&p, T->r1clr);
   put_imm(&p, T->and41, T->and41_off, lx - 1);
   put_imm(&p, T->shr42, T->shr42_off, (uint32_t)sx);
   put_imm(&p, T->and42, T->and42_off, ly - 1);
   put_imm(&p, T->shr43, T->shr43_off, (uint32_t)sxy);
   for (unsigned i = 0; i < 3; i++)
      put(&p, T->lid[i]);
   if (nsurf) {
      /* the push data has arrived: each handle is (push dword << shift) + its base */
      put(&p, T->wait);
      for (uint32_t s = 0; s < nsurf; s++) {
         put_imm(&p, T->shl[surf[s].dword], T->shl_off, surf[s].shift);
         put(&p, T->put2[xmx_rd32(h + XMX_B_SLOT + 4 * s) / 4 * 4 + ci[s]]);
      }
   }
   memcpy(p, k->code, k->code_size);
   *n = (size_t)(p - buf) + k->code_size;
   return buf;
}
