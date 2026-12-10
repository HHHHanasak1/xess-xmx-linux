/* test_synth.c [work folder] - the parts of the heap path and of the driver binary code that need neither IGC, a
 * kernel set nor a device, on input made here (so that CI runs them, where test_heap, test_prologue and test_anvbin
 * are only built):
 *  1. xmx_cmlb_parse: a hand-made CMLB image is accepted, also with each slot at the last place it may have, and
 *     refused with each header field out of range, the values near 2^32 included (a corrupt cache file);
 *     xmx_heap_full_code: its size, and NULL for surfaces and slots it cannot follow;
 *  2. xmx_pack_bindless on a hand-made zebin: the surfaces in argument-index order, the sampler slot, group_count,
 *     the cross-thread image, arguments at the last places of the 256-byte image, 24 surfaces; refusals, each for
 *     its own reason (a stateful argument, a binding table, scratch memory, arguments past the image, 25 surfaces);
 *  3. anvbin, for every layout of layouts.h (both field orders): a payload written from scratch parses back and is
 *     written back identically, every truncation and a byte appended are refused, a classic kernel binary and (where
 *     the layout serves heap mode) a heap kernel binary written from it parse back with the kernel's fields;
 *  4. compile_failed.txt (compile.h), in a folder made under the work folder (default: the current one): a marker
 *     that lists only kernels of the descriptor heap mode is set aside and put back with its lines and its time; any
 *     other line keeps it where it is;
 *  5. xmx_spv_scan on SPIR-V modules whose last instruction is cut short: nothing is taken from them, and nothing
 *     is read past them (seen under the address sanitizer, with which tests/build.sh builds this test).
 * Prints one line per part; exit status 1 if a check failed. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../src/anvbin.h"
#include "../src/cmk.h"
#include "../src/compile.h"
#include "../src/placeholder.h"
#include "../src/prologue.h"

static int fails;
#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

static void
w32(uint8_t *p, uint32_t v)
{
   memcpy(p, &v, 4);
}

/* ---- 1. CMLB images ---- */
#define CODE_BYTES 48
static void
cmlb_make(uint8_t *img)   /* XMX_CMLB_HEADER + CODE_BYTES: 3 surfaces, a sampler, group_count, 128 bytes of data */
{
   memset(img, 0, XMX_CMLB_HEADER + CODE_BYTES);
   memcpy(img, "CMLB", 4);
   w32(img + XMX_H_CODE_SIZE, CODE_BYTES);
   w32(img + XMX_H_GRF, 128);
   w32(img + XMX_H_LWS, 2);
   w32(img + XMX_H_LWS + 4, 1);
   w32(img + XMX_H_LWS + 8, 1);
   w32(img + XMX_H_CROSS_SIZE, 128);
   w32(img + XMX_H_PER_THREAD, 64);
   w32(img + XMX_B_CROSS, 2);
   w32(img + XMX_B_NSURF, 3);
   for (uint32_t k = 0; k < 3; k++) {
      w32(img + XMX_B_SLOT + 4 * k, 24 + 8 * k);
      w32(img + XMX_B_KIND + 4 * k, k == 1 ? XMX_SURF_BUFFER : XMX_SURF_IMAGE);
   }
   w32(img + XMX_B_SAMPLER, 48);
   w32(img + XMX_B_GC, 12);
   w32(img + XMX_B_FLAGS, XMX_CML_NO_LOAD_PAYLOAD);
   for (unsigned i = 0; i < CODE_BYTES; i++)
      img[XMX_CMLB_HEADER + i] = (uint8_t)(0x60 + i);
}

static void
test_cmlb(void)
{
   uint8_t img[XMX_CMLB_HEADER + CODE_BYTES];
   struct xmx_cml k;
   cmlb_make(img);
   CHECK(xmx_cmlb_parse(img, sizeof(img), &k), "the hand-made CMLB image is refused");
   CHECK(!xmx_cmlb_parse(img, sizeof(img) - 1, &k), "a CMLB image one byte short is accepted");
   static const struct { const char *what; unsigned off; uint32_t v; } bad[] = {
      { "surface slot past the cross-thread data", XMX_B_SLOT, 128 },
      { "surface slot not a dword", XMX_B_SLOT, 26 },
      { "surface slot 0xfffffffc (slot + 4 wraps)", XMX_B_SLOT, 0xfffffffcu },
      { "surface kind 3", XMX_B_KIND, 3 },
      { "sampler slot past the cross-thread data", XMX_B_SAMPLER, 128 },
      { "sampler slot not a dword", XMX_B_SAMPLER, 50 },
      { "sampler slot 0xfffffffc (slot + 4 wraps)", XMX_B_SAMPLER, 0xfffffffcu },
      { "group_count past the cross-thread data", XMX_B_GC, 120 },
      { "group_count at 0xfffffff4 (offset + 12 wraps)", XMX_B_GC, 0xfffffff4u },
      { "25 surfaces", XMX_B_NSURF, 25 },
      { "cross-thread data of 260 bytes", XMX_H_CROSS_SIZE, 260 },
      { "work-group size 0", XMX_H_LWS, 0 },
      { "work-group size 2048", XMX_H_LWS + 8, 2048 },
      { "per-thread data of 8192 bytes", XMX_H_PER_THREAD, 8192 },
      { "another code size", XMX_H_CODE_SIZE, CODE_BYTES + 16 },
   };
   for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
      cmlb_make(img);
      w32(img + bad[i].off, bad[i].v);
      CHECK(!xmx_cmlb_parse(img, sizeof(img), &k), "CMLB image accepted with: %s", bad[i].what);
   }
   /* the last place each slot may have in the 128 bytes of cross-thread data is still accepted */
   static const struct { const char *what; unsigned off; uint32_t v; } last[] = {
      { "surface slot in the last dword", XMX_B_SLOT, 124 },
      { "sampler slot in the last dword", XMX_B_SAMPLER, 124 },
      { "group_count in the last three dwords", XMX_B_GC, 116 },
      { "no sampler", XMX_B_SAMPLER, XMX_NO_GC },
      { "no group_count", XMX_B_GC, XMX_NO_GC },
      { "24 surfaces", XMX_B_NSURF, 24 },   /* (the 21 more get a kind below; their slots are 0) */
   };
   for (unsigned i = 0; i < sizeof(last) / sizeof(last[0]); i++) {
      cmlb_make(img);
      w32(img + last[i].off, last[i].v);
      if (last[i].off == XMX_B_NSURF)
         for (uint32_t s = 3; s < 24; s++)
            w32(img + XMX_B_KIND + 4 * s, XMX_SURF_BUFFER);
      CHECK(xmx_cmlb_parse(img, sizeof(img), &k), "CMLB image refused with: %s", last[i].what);
   }
   /* the heap prologue of the valid image: 16-byte instructions in front of the code */
   cmlb_make(img);
   xmx_cmlb_parse(img, sizeof(img), &k);
   struct xmx_heap_surf surf[3] = { { 1, 7, 256 }, { 2, 7, 320 }, { 3, 7, 256 } };
   size_t n = 0;
   uint8_t *code = xmx_heap_full_code(&k, surf, 0x40001000u, XMX_ISA_XE3, &n);
   /* 27 instructions: address + load, 2 bases (the constants 256 and 320), 2 registers cleared, 1 cross-thread dword
    * that is not zero, group_count x3, the sampler, thread id + r1 + 4 for the local ids + 3 to store them, the wait,
    * 2 per surface */
   CHECK(code && n == CODE_BYTES + 27 * 16 && !memcmp(code + n - CODE_BYTES, k.code, CODE_BYTES),
         "heap prologue + code: %zu bytes, expected %d", n, CODE_BYTES + 27 * 16);
   free(code);
   code = xmx_heap_full_code(&k, surf, 0x40001000u, XMX_ISA_XE2, &n);
   CHECK(code && n == CODE_BYTES + 27 * 16, "Xe2 heap prologue + code: %zu bytes", n);
   free(code);
   surf[0].dword = 64;
   CHECK(!xmx_heap_full_code(&k, surf, 0, XMX_ISA_XE3, &n), "a table index past the 64 push dwords gets a prologue");
   surf[0].dword = 1;
   surf[1].shift = 32;
   CHECK(!xmx_heap_full_code(&k, surf, 0, XMX_ISA_XE3, &n), "a shift of 32 gets a prologue");
   surf[1].shift = 7;
   CHECK(!xmx_heap_full_code(&k, surf, 0, XMX_ISA_COUNT, &n), "an unknown instruction set gets a prologue");
   /* the slots the prologue indexes its tables with are checked by the prologue itself, not only by the parser (k
    * points into img: the fields are changed behind the parser's back) */
   w32(img + XMX_B_SLOT + 4, 252);
   CHECK(!xmx_heap_full_code(&k, surf, 0, XMX_ISA_XE3, &n), "a surface slot past the registers gets a prologue");
   w32(img + XMX_B_SLOT + 4, 32);
   w32(img + XMX_B_SAMPLER, 0xfffffffcu);
   CHECK(!xmx_heap_full_code(&k, surf, 0, XMX_ISA_XE3, &n), "a sampler slot of 0xfffffffc gets a prologue");
   w32(img + XMX_B_SAMPLER, 128);   /* the first dword after the two registers of 128 bytes of cross-thread data */
   CHECK(!xmx_heap_full_code(&k, surf, 0, XMX_ISA_XE3, &n), "a sampler slot past the registers gets a prologue");
   w32(img + XMX_B_SAMPLER, 124);   /* their last dword */
   code = xmx_heap_full_code(&k, surf, 0, XMX_ISA_XE3, &n);
   CHECK(code && n == CODE_BYTES + 27 * 16, "a sampler slot in the last dword of the registers gets no prologue");
   free(code);
   w32(img + XMX_B_SAMPLER, 48);
   k.gc_off = 124;
   CHECK(!xmx_heap_full_code(&k, surf, 0, XMX_ISA_XE3, &n), "group_count in the last dword gets a prologue");
   printf("test_synth: CMLB images checked\n");
}

/* ---- 2. the bindless packer on a hand-made zebin ---- */
static const char ze_base[] =
   "---\n"
   "version:         '1.50'\n"
   "kernels:\n"
   "  - name:            k\n"
   "    execution_env:\n"
   "      grf_count:       128\n"
   "      simd_size:       1\n"
   "    payload_arguments:\n"
   "      - arg_type:        local_size\n"
   "        offset:          0\n"
   "        size:            12\n"
   "      - arg_type:        group_count\n"
   "        offset:          12\n"
   "        size:            12\n"
   "      - arg_type:        arg_bypointer\n"
   "        offset:          24\n"
   "        size:            8\n"
   "        arg_index:       1\n"
   "        addrmode:        bindless\n"
   "        addrspace:       global\n"
   "        access_type:     readwrite\n"
   "      - arg_type:        arg_bypointer\n"
   "        offset:          32\n"
   "        size:            8\n"
   "        arg_index:       0\n"
   "        addrmode:        bindless\n"
   "        addrspace:       image\n"
   "        access_type:     readwrite\n"
   "        image_type:      image_2d\n"
   "      - arg_type:        arg_bypointer\n"
   "        offset:          40\n"
   "        size:            8\n"
   "        arg_index:       2\n"
   "        addrmode:        bindless\n"
   "        addrspace:       sampler\n"
   "@EXTRA@"
   "    per_thread_payload_arguments:\n"
   "      - arg_type:        local_id\n"
   "        offset:          0\n"
   "        size:            6\n"
   "...\n";

/* an ELF64 with .text.k (code), .ze_info (ze_base with `from` replaced by `to`, if given) and the section names */
static uint8_t *
zebin_make(const char *from, const char *to, const char *extra, size_t *n)
{
   static const char names[] = "\0.text.k\0.ze_info\0.shstrtab";
   static char info[16384];
   size_t il = 0;
   for (const char *s = ze_base; *s;) {
      if (!strncmp(s, "@EXTRA@", 7)) {
         il += (size_t)snprintf(info + il, sizeof(info) - il, "%s", extra ? extra : "");
         s += 7;
      } else if (from && !strncmp(s, from, strlen(from))) {
         il += (size_t)snprintf(info + il, sizeof(info) - il, "%s", to);
         s += strlen(from);
         from = NULL;
      } else {
         info[il++] = *s++;
      }
   }
   const size_t code_off = 64, info_off = code_off + CODE_BYTES, str_off = info_off + il,
                sh_off = (str_off + sizeof(names) + 7) & ~(size_t)7;
   *n = sh_off + 4 * 64;
   uint8_t *z = calloc(1, *n);
   memcpy(z, "\x7f" "ELF", 4);
   const uint64_t shoff = sh_off;
   memcpy(z + 0x28, &shoff, 8);
   const uint16_t shentsize = 64, shnum = 4, shstrndx = 3;
   memcpy(z + 0x3a, &shentsize, 2);
   memcpy(z + 0x3c, &shnum, 2);
   memcpy(z + 0x3e, &shstrndx, 2);
   for (unsigned i = 0; i < CODE_BYTES; i++)
      z[code_off + i] = (uint8_t)(0xa0 + i);
   memcpy(z + info_off, info, il);
   memcpy(z + str_off, names, sizeof(names));
   const struct { uint32_t name; uint64_t off, size; } sec[4] = {
      { 0, 0, 0 }, { 1, code_off, CODE_BYTES }, { 9, info_off, il }, { 18, str_off, sizeof(names) } };
   for (unsigned k = 0; k < 4; k++) {
      uint8_t *h = z + sh_off + 64 * k;
      memcpy(h, &sec[k].name, 4);
      memcpy(h + 24, &sec[k].off, 8);
      memcpy(h + 32, &sec[k].size, 8);
   }
   return z;
}

static void
test_pack(void)
{
   const uint64_t lws[3] = { 2, 1, 1 };
   char err[300] = "";
   size_t zn, mn = 0;
   uint8_t *z = zebin_make(NULL, NULL, NULL, &zn);
   uint8_t *img = xmx_pack_bindless(z, zn, lws, 64, &mn, err, sizeof(err));
   struct xmx_cml k;
   CHECK(img && xmx_cmlb_parse(img, mn, &k), "the hand-made bindless zebin is not packed: %s", err);
   if (img) {
      CHECK(xmx_rd32(img + XMX_B_NSURF) == 2 && xmx_rd32(img + XMX_B_SLOT) == 32 &&
            xmx_rd32(img + XMX_B_KIND) == XMX_SURF_IMAGE && xmx_rd32(img + XMX_B_SLOT + 4) == 24 &&
            xmx_rd32(img + XMX_B_KIND + 4) == XMX_SURF_BUFFER,
            "surfaces: %u, slots %u (kind %u) and %u (kind %u); expected the image argument 0 at 32, the buffer "
            "argument 1 at 24", xmx_rd32(img + XMX_B_NSURF), xmx_rd32(img + XMX_B_SLOT), xmx_rd32(img + XMX_B_KIND),
            xmx_rd32(img + XMX_B_SLOT + 4), xmx_rd32(img + XMX_B_KIND + 4));
      CHECK(xmx_rd32(img + XMX_B_SAMPLER) == 40 && (xmx_rd32(img + XMX_H_BARRIERS) & 0x80000000u),
            "sampler slot %u", xmx_rd32(img + XMX_B_SAMPLER));
      CHECK(xmx_rd32(img + XMX_B_GC) == 12 && k.gc_off == 12, "group_count at %u", xmx_rd32(img + XMX_B_GC));
      CHECK(xmx_rd32(img + XMX_H_CROSS_SIZE) == 64 && xmx_rd32(img + XMX_H_GRF) == 128 &&
            xmx_rd32(img + XMX_H_CODE_SIZE) == CODE_BYTES && xmx_rd32(img + XMX_B_CROSS) == 2 &&
            xmx_rd32(img + XMX_B_CROSS + 4) == 1 && xmx_rd32(img + XMX_B_CROSS + 12) == 1,
            "header: cross %u bytes, %u GRF, code %u, local size %u", xmx_rd32(img + XMX_H_CROSS_SIZE),
            xmx_rd32(img + XMX_H_GRF), xmx_rd32(img + XMX_H_CODE_SIZE), xmx_rd32(img + XMX_B_CROSS));
   }
   free(img);
   free(z);
   /* more surfaces after the two: 22 make 24, the most a kernel may have, 23 one too many */
   static char many[2][8192];
   for (unsigned m = 0; m < 2; m++) {
      many[m][0] = 0;
      for (unsigned a = 3; a < 25 + m; a++)
         snprintf(many[m] + strlen(many[m]), sizeof(many[m]) - strlen(many[m]),
                  "      - arg_type:        arg_bypointer\n        offset:          %u\n        size:            8\n"
                  "        arg_index:       %u\n        addrmode:        bindless\n        addrspace:       image\n",
                  48 + 8 * (a - 3), a);
   }
#define WORK_DIM(off, size) "      - arg_type:        work_dimensions\n        offset:          " #off "\n" \
                            "        size:            " #size "\n"
#define HANDLE(off) "      - arg_type:        arg_bypointer\n        offset:          " #off "\n" \
                    "        size:            8\n        arg_index:       3\n" \
                    "        addrmode:        bindless\n        addrspace:       image\n"
   /* what is still packed: an argument at the last place the 256-byte image has for it (text added after the
    * arguments, the dword of the image to look at and its value, the number of surfaces) */
   const struct { const char *what, *extra; unsigned at; uint32_t v, nsurf; } last[] = {
      { "work_dimensions in the last dword of the image", WORK_DIM(252, 4), 252, 1, 2 },
      { "a handle in the last 8 bytes of the image", HANDLE(248), 248, 0, 3 },
      { "24 surfaces", many[0], 0, 2, 24 },
   };
   for (unsigned i = 0; i < sizeof(last) / sizeof(last[0]); i++) {
      z = zebin_make(NULL, NULL, last[i].extra, &zn);
      img = xmx_pack_bindless(z, zn, lws, 64, &mn, err, sizeof(err));
      CHECK(img && xmx_cmlb_parse(img, mn, &k) && xmx_rd32(img + XMX_B_NSURF) == last[i].nsurf &&
            xmx_rd32(img + XMX_B_CROSS + last[i].at) == last[i].v,
            "a bindless zebin with %s is not packed as expected: %s", last[i].what, img ? "its image differs" : err);
      free(img);
      free(z);
   }
   /* what must be refused, and why: (text to replace, its replacement, text added after the arguments, a part of the
    * packer's reason) */
   const struct { const char *what, *from, *to, *extra, *why; } bad[] = {
      { "a stateful argument", "addrmode:        bindless", "addrmode:        stateful", NULL, "not bindless" },
      { "an argument without an address mode", "        addrmode:        bindless\n", "", NULL, "without addrmode" },
      { "a bindless handle of 2 bytes", "offset:          24\n        size:            8",
        "offset:          24\n        size:            2", NULL, "2 bytes at 24" },
      { "a binding table", NULL, NULL,
        "    binding_table_indices:\n      - bti_value:       1\n        arg_index:       0\n", "stateful surfaces" },
      { "scratch memory", NULL, NULL, "    per_thread_memory_buffers:\n      - type:            scratch\n", "scratch" },
      /* a dword is written for work_dimensions whatever size the entry gives: these three end inside the image */
      { "work_dimensions of 3 bytes at 253", NULL, NULL, WORK_DIM(253, 3), "at 253 out of range" },
      { "work_dimensions in the last two bytes of the image", NULL, NULL, WORK_DIM(254, 2), "at 254 out of range" },
      { "work_dimensions in the last byte of the image", NULL, NULL, WORK_DIM(255, 1), "at 255 out of range" },
      { "work_dimensions past the image", NULL, NULL, WORK_DIM(256, 4), "at 256 out of range" },
      { "a handle past the image", NULL, NULL, HANDLE(252), "at 252 out of range" },
      { "25 surfaces", NULL, NULL, many[1], "more than 24 surfaces" },
   };
   for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
      z = zebin_make(bad[i].from, bad[i].to, bad[i].extra, &zn);
      err[0] = 0;
      img = xmx_pack_bindless(z, zn, lws, 64, &mn, err, sizeof(err));
      CHECK(!img && strstr(err, bad[i].why), "a bindless zebin with %s: %s%s (expected a refusal with \"%s\")",
            bad[i].what, img ? "packed" : "refused: ", img ? "" : err, bad[i].why);
      free(img);
      free(z);
   }
#undef WORK_DIM
#undef HANDLE
   /* a zebin cut short anywhere is refused or packed, never read past its end (seen under a sanitizer) */
   z = zebin_make(NULL, NULL, NULL, &zn);
   for (size_t t = 0; t < zn; t += 7) {
      uint8_t *c = malloc(t ? t : 1);
      memcpy(c, z, t);
      free(xmx_pack_bindless(c, t, lws, 64, &mn, err, sizeof(err)));
      free(c);
   }
   free(z);
   printf("test_synth: bindless packer checked\n");
}

/* ---- 3. the driver's serialized shader, written from scratch in each layout ---- */
static uint8_t kcode[64], khdr[XMX_CML_HEADER];

static void
template_make(const struct anv_layout *L, struct anvbin *b)
{
   static uint8_t code[96], stats[256];
   memset(b, 0, sizeof(*b));
   b->L = L;
   b->stage = STAGE_COMPUTE;
   for (unsigned i = 0; i < sizeof(code); i++)
      code[i] = (uint8_t)(i * 3 + 1);
   b->code = code;
   b->code_len = sizeof(code);
   for (unsigned i = 0; i < L->pd_size; i++)
      b->prog_data[i] = (uint8_t)(i * 7 + 5);
   w32(b->prog_data + L->stage, STAGE_COMPUTE);
   if (L->num_relocs >= 0)
      w32(b->prog_data + L->num_relocs, 0);
   b->num_stats = 1;
   b->stats = stats;
   for (unsigned i = 0; i < sizeof(b->blake3s); i++)
      b->blake3s[i] = (uint8_t)(255 - i);
   b->layout_type = L->layout_type_direct;
   b->surface_count = 33;
   for (uint32_t k = 0; k < 33; k++) {   /* the layer's set: binding k = descriptor k */
      uint8_t *e = b->surf + k * SIZEOF_BINDING;
      const uint32_t off = k * 64;
      memcpy(e + BINDING_OFF_index, &k, 4);
      memcpy(e + BINDING_OFF_binding, &k, 4);
      memcpy(e + BINDING_OFF_set_offset, &off, 4);
   }
   b->sampler_count = 1;
   w32(b->samp + BINDING_OFF_binding, 32);
   b->inline_count = 3;
   memcpy(b->inline_dwords, L->inl_num_wg, 3);
   b->used_surface_sets = b->used_sampler_sets = 1;
}

static bool
round_trip(const struct anv_layout *L, const struct anvbin *b, struct anvbin *back, uint8_t **bytes, size_t *n)
{
   char err[200];
   *bytes = anvbin_write(b, n);
   if (!*bytes || !anvbin_parse(L, *bytes, *n, 0, 0, 0, back, err, sizeof(err)))
      return false;
   size_t n2;
   uint8_t *again = anvbin_write(back, &n2);
   const bool same = again && n2 == *n && !memcmp(again, *bytes, n2);
   free(again);
   return same;
}

static void
test_anvbin_layout(const struct anv_layout *L)
{
   static struct anvbin t, back, kb, kback;
   char err[200] = "", info[300];
   uint8_t *bytes = NULL, *kbytes = NULL;
   size_t n = 0, kn = 0;
   template_make(L, &t);
   CHECK(round_trip(L, &t, &back, &bytes, &n), "%s: a payload written from scratch does not parse back", L->version);
   if (!bytes)
      return;
   for (size_t cut = 0; cut < n; cut++) {   /* an exact-size copy: a read past it is seen under a sanitizer */
      uint8_t *c = malloc(cut ? cut : 1);
      memcpy(c, bytes, cut);
      static struct anvbin x;
      if (anvbin_parse(L, c, cut, 0, 0, 0, &x, err, sizeof(err))) {
         CHECK(0, "%s: a payload cut to %zu of %zu bytes is accepted", L->version, cut, n);
         free(c);
         break;
      }
      free(c);
   }
   {
      uint8_t *c = malloc(n + 1);
      memcpy(c, bytes, n);
      c[n] = 0;
      static struct anvbin x;
      CHECK(!anvbin_parse(L, c, n + 1, 0, 0, 0, &x, err, sizeof(err)), "%s: a byte after the payload is accepted",
            L->version);
      free(c);
   }
   /* the classic kernel binary: prologue + code in place of the template's, its surfaces at their binding-table
    * indices, the sampler, num_workgroups inline for group_count */
   const struct xmx_cml k = { khdr, 0, XMX_CML_NO_LOAD_PAYLOAD, kcode, sizeof(kcode) };
   const struct anvbin_kernel kc = { &k, kcode, sizeof(kcode), 0, 32, true, 64 };
   CHECK(anvbin_kernel(&back, &kc, &kb, err, sizeof(err)), "%s: no classic kernel binary: %s", L->version, err);
   CHECK(round_trip(L, &kb, &kback, &kbytes, &kn), "%s: the classic kernel binary does not parse back", L->version);
   uint32_t grf = 0, lx = 0;
   memcpy(&grf, kback.prog_data + L->grf_used, 4);
   memcpy(&lx, kback.prog_data + L->local_size, 4);
   CHECK(kback.code_len == sizeof(kcode) && !memcmp(kback.code, kcode, sizeof(kcode)) && kback.surface_count == 4 &&
         kback.sampler_count == 1 && kback.inline_count == 3 && !memcmp(kback.inline_dwords, L->inl_num_wg, 3) &&
         grf == 128 && lx == 2 * 32 && kback.num_relocs == 0,
         "%s: classic kernel binary: code %u bytes, %u surfaces, %u samplers, %u inline dwords, %u GRF, local size %u",
         L->version, kback.code_len, kback.surface_count, kback.sampler_count, kback.inline_count, grf, lx);
   free(kbytes);
   /* a template of another binding mode is refused */
   back.layout_type++;
   CHECK(!anvbin_kernel(&back, &kc, &kb, err, sizeof(err)), "%s: a kernel binary from a template of binding mode %u",
         L->version, back.layout_type);
   back.layout_type--;
   /* heap mode: the heap template's bind map as ANV writes it (binding mode of a heap pipeline, the push data address
    * and the heap's surface offset inline, the client push data as push range 0) */
   struct anvbin h = back;
   uint8_t so = 0;
   h.layout_type = L->layout_type_heap;
   h.surface_count = h.sampler_count = 0;
   h.inline_count = 6;
   memcpy(h.inline_dwords, (uint8_t[]){ 255, 254, L->inl_num_wg[0], L->inl_num_wg[1], L->inl_num_wg[2], 76 }, 6);
   memset(h.push_ranges, 0, sizeof(h.push_ranges));
   h.push_ranges[4] = 253;
   h.push_ranges[7] = 8;
   const bool heap = anvbin_heap_template(&h, &so, info, sizeof(info));
   CHECK(heap == (L->dyn_state_base != 0), "%s: heap template %s (%s)", L->version, heap ? "taken" : "refused", info);
   if (heap) {
      CHECK(so == 76, "%s: surfaces offset inline id %u", L->version, so);
      CHECK(anvbin_kernel_heap(&h, &kc, so, &kb, err, sizeof(err)), "%s: no heap kernel binary: %s", L->version, err);
      CHECK(round_trip(L, &kb, &kback, &kbytes, &kn), "%s: the heap kernel binary does not parse back", L->version);
      const uint8_t want[6] = { L->inl_num_wg[0], L->inl_num_wg[1], L->inl_num_wg[2], 76, 255, 254 };
      CHECK(kback.code_len == sizeof(kcode) && kback.surface_count == 0 && kback.sampler_count == 0 &&
            kback.inline_count == 6 && !memcmp(kback.inline_dwords, want, 6) &&
            kback.layout_type == L->layout_type_heap,
            "%s: heap kernel binary: code %u bytes, %u surfaces, %u inline dwords, binding mode %u", L->version,
            kback.code_len, kback.surface_count, kback.inline_count, kback.layout_type);
      free(kbytes);
      /* a bind map the heap prologue cannot use: no push data address, or the push data not from its start */
      struct anvbin h2 = h;
      h2.inline_dwords[0] = L->inl_num_wg[0];
      CHECK(!anvbin_heap_template(&h2, &so, info, sizeof(info)), "%s: a heap template without the push data address",
            L->version);
      h2 = h;
      h2.push_ranges[6] = 1;
      CHECK(!anvbin_heap_template(&h2, &so, info, sizeof(info)), "%s: a heap template whose push range starts at 32",
            L->version);
      CHECK(!anvbin_heap_template(&back, &so, info, sizeof(info)), "%s: the classic template as a heap template",
            L->version);
   }
   free(bytes);
}

/* ---- 4. compile_failed.txt: the marker of failed kernels, set aside while a game runs on the classic heap ---- */
#define H1 "0123456789abcdef"
#define H2 "fedcba9876543210"
#define TEXT(s) (s), sizeof(s) - 1

static void
put(const char *path, const char *data, size_t n, time_t mtime)   /* data NULL: no such file; mtime 0: now */
{
   unlink(path);
   if (!data)
      return;
   FILE *f = fopen(path, "wb");
   if (!f || fwrite(data, 1, n, f) != n || fclose(f) != 0) {
      printf("FAIL: cannot write %s\n", path);
      exit(1);
   }
   if (mtime) {
      const struct timespec ts[2] = { { 0, UTIME_OMIT }, { mtime, 0 } };
      utimensat(AT_FDCWD, path, ts, 0);
   }
}

static bool
is(const char *path, const char *data, size_t n)   /* the file has exactly these bytes */
{
   char buf[1024];
   FILE *f = fopen(path, "rb");
   if (!f)
      return false;
   const size_t got = fread(buf, 1, sizeof(buf), f);
   fclose(f);
   return got == n && !memcmp(buf, data, n);
}

static bool
gone(const char *path)
{
   return access(path, F_OK) != 0;
}

static time_t
mtime_of(const char *path)
{
   struct stat st;
   return stat(path, &st) == 0 ? st.st_mtime : (time_t)-1;
}

static ino_t
ino_of(const char *path)
{
   struct stat st;
   return stat(path, &st) == 0 ? st.st_ino : 0;
}

static void
test_marks(const char *work)
{
   char dir[600], mark[700], aside[700];
   snprintf(dir, sizeof(dir), "%s/synth-marks.%d", work, (int)getpid());
   snprintf(mark, sizeof(mark), "%s/" XMX_FAILED_FILE, dir);
   snprintf(aside, sizeof(aside), "%s/" XMX_FAILED_HEAP_FILE, dir);
   if (mkdir(dir, 0755) != 0) {
      printf("FAIL: cannot make %s\n", dir);
      fails++;
      return;
   }
   const time_t t1 = 1767225600, t2 = t1 + 86400;   /* 2026-01-01 and the day after */

   /* nothing there */
   CHECK(xmx_failed_heap_aside(dir) == 0 && xmx_failed_heap_back(dir) == 0 && gone(mark) && gone(aside),
         "no marker: something was set aside, put back or made");

   /* the three kinds of lines as they are written; a failed compile and a kernel of the classic heap keep the marker */
   static const char three[] = "-1 " H1 "\n12 " H2 " layer\n-1 " H2 " heap\n";
   xmx_failed_mark(dir, -1, H1, NULL);
   xmx_failed_mark(dir, 12, H2, "layer");
   xmx_failed_mark(dir, -1, H2, "heap");
   CHECK(is(mark, TEXT(three)), "xmx_failed_mark: other lines than expected");
   CHECK(xmx_failed_heap_aside(dir) == 0 && is(mark, TEXT(three)) && gone(aside),
         "a marker with kernels of the classic heap was set aside");

   /* lines of the heap mode alone, as they are written: set aside and put back with their text and their time */
   static const char two[] = "-1 " H1 " heap\n7 " H2 " heap\n";
   unlink(mark);
   xmx_failed_mark(dir, -1, H1, "heap");
   xmx_failed_mark(dir, 7, H2, "heap");
   CHECK(is(mark, TEXT(two)), "xmx_failed_mark: other heap lines than expected");
   put(mark, TEXT(two), t1);
   CHECK(xmx_failed_heap_aside(dir) == 2, "a marker of two heap lines: not 2 kernels set aside");
   CHECK(gone(mark) && is(aside, TEXT(two)) && mtime_of(aside) == t1, "set aside: the marker is still there, or the "
         "file set aside has other lines or another time");
   CHECK(xmx_failed_heap_aside(dir) == 0 && gone(mark) && is(aside, TEXT(two)), "set aside twice");
   CHECK(xmx_failed_heap_back(dir) == 2, "put back: not 2 kernels");
   CHECK(is(mark, TEXT(two)) && gone(aside) && mtime_of(mark) == t1, "put back: the marker has other lines or another "
         "time, or the file set aside is still there");
   CHECK(xmx_failed_heap_back(dir) == 0 && is(mark, TEXT(two)) && mtime_of(mark) == t1, "put back twice");

   /* any other line keeps the marker where the shim looks */
   static const struct { const char *what, *data; size_t n; } stay[] = {
      { "a failed compile after a heap line", TEXT("-1 " H1 " heap\n-1 " H2 "\n") },
      { "a kernel the layer could not bind on the classic heap", TEXT("-1 " H2 " layer\n-1 " H1 " heap\n") },
      { "a word after heap", TEXT("-1 " H1 " heap x\n") },
      { "another word that starts with heap", TEXT("-1 " H1 " heapx\n") },
      { "a line without an id", TEXT(H1 " heap\n") },
      { "a hash of 15 digits", TEXT("-1 0123456789abcde heap\n") },
      { "a hash of 17 digits", TEXT("-1 " H1 "0 heap\n") },
      { "a hash in capitals", TEXT("-1 0123456789ABCDEF heap\n") },
      { "an id below -1", TEXT("-2 " H1 " heap\n") },
      { "a line that is no kernel's", TEXT("-1 " H1 " heap\nheap\n") },
      { "a line of 100 characters", TEXT("-1 " H2 " heap\n"
                                         "-1 " H1 "                                                                 "
                                         "            heap\n") },
      { "a 0 byte in a line", TEXT("-1 " H1 " heap\0\n") },
      { "a comment that does not start its line", TEXT("-1 " H1 " heap\n # attempts 2\n") },
      { "only a comment", TEXT("# attempts 2\n") },
      { "an empty file", TEXT("") },
   };
   for (unsigned i = 0; i < sizeof(stay) / sizeof(stay[0]); i++) {
      put(mark, stay[i].data, stay[i].n, t1);
      const ino_t file = ino_of(mark);   /* still the same file afterwards: it was not away for a moment either */
      CHECK(xmx_failed_heap_aside(dir) == 0 && is(mark, stay[i].data, stay[i].n) && gone(aside) &&
            mtime_of(mark) == t1 && ino_of(mark) == file, "a marker with %s was set aside or changed", stay[i].what);
   }

   /* the patched driver's comment, empty lines and CR LF do not count */
   static const char mixed[] = "# attempts 2\n\n-1 " H1 " heap\r\n \n";
   put(mark, TEXT(mixed), t1);
   CHECK(xmx_failed_heap_aside(dir) == 1 && gone(mark) && is(aside, TEXT(mixed)), "a heap line between a comment and "
         "empty lines, with CR LF: not set aside as it is");
   CHECK(xmx_failed_heap_back(dir) == 1 && is(mark, TEXT(mixed)) && gone(aside), "... and not put back as it is");

   /* put back into a marker that is there (a kernel of the classic heap was listed meanwhile): appended, and the
    * marker has the time of the newer of the two */
   put(mark, TEXT("-1 " H2 "\n"), t2);
   put(aside, TEXT("-1 " H1 " heap\n"), t1);
   CHECK(xmx_failed_heap_back(dir) == 1 && is(mark, TEXT("-1 " H2 "\n-1 " H1 " heap\n")) && gone(aside) &&
         mtime_of(mark) == t2, "put back into an existing marker (the marker newer)");
   put(mark, TEXT("-1 " H2 "\n"), t1);
   put(aside, TEXT("-1 " H1 " heap"), t2);   /* and no line end at the end of the file set aside */
   CHECK(xmx_failed_heap_back(dir) == 1 && is(mark, TEXT("-1 " H2 "\n-1 " H1 " heap\n")) && gone(aside) &&
         mtime_of(mark) == t2, "put back into an existing marker (the file set aside newer, no line end)");
   xmx_failed_mark(dir, -1, H1, NULL);
   CHECK(is(mark, TEXT("-1 " H2 "\n-1 " H1 " heap\n-1 " H1 "\n")), "a line written after that does not start a line");

   /* set aside again while an older file set aside is there: the newer one replaces it */
   put(aside, TEXT("-1 " H2 " heap\n"), t1);
   put(mark, TEXT("-1 " H1 " heap\n"), t2);
   CHECK(xmx_failed_heap_aside(dir) == 1 && gone(mark) && is(aside, TEXT("-1 " H1 " heap\n")) && mtime_of(aside) == t2,
         "set aside over an older file set aside");

   /* a file set aside that lists no kernel makes no marker */
   put(aside, TEXT("# attempts 2\n\n"), t1);
   CHECK(xmx_failed_heap_back(dir) == 0 && gone(mark) && gone(aside),
         "a file set aside without a kernel made a marker");

   /* a folder that cannot be written to: reported, the marker stays (root writes anywhere: not checked then) */
   if (geteuid() != 0) {
      put(mark, TEXT(two), t1);
      chmod(dir, 0555);
      const int r = xmx_failed_heap_aside(dir);
      chmod(dir, 0755);
      CHECK(r == -EACCES && is(mark, TEXT(two)) && gone(aside), "a folder without write permission: %d", r);
   }
   unlink(mark);
   unlink(aside);
   rmdir(dir);
   printf("test_synth: compile_failed.txt checked\n");
}

/* ---- 5. the placeholder scan on SPIR-V modules whose last instruction is cut short ---- */
static void
test_spv(void)
{
   enum { TYPE_INT = 21, TYPE_FLOAT = 22, CONSTANT = 43, CONSTANT_COMPOSITE = 44, SPEC_CONSTANT = 50,
          SPEC_CONSTANT_COMPOSITE = 51, DECORATE = 71 };
   /* a header, "OpDecorate %2 BuiltIn WorkgroupSize" and "%1 = OpTypeInt 32 0", then the instruction under test: its
    * word count says 1, 2 or 3 words and the module ends with them, where the scan wants 3 (a type), 3 or more (a
    * constant) or 6 (a composite) */
   static const uint32_t head[] = { 0x07230203u, 0x00010300u, 0, 16, 0,
                                    (4u << 16) | DECORATE, 2, 11, 25, (4u << 16) | TYPE_INT, 1, 32, 0 };
   static const struct { const char *what; uint32_t op, wc, a0, a1; } cut[] = {
      { "OpTypeInt of 1 word", TYPE_INT, 1, 0, 0 },
      { "OpTypeInt of 2 words", TYPE_INT, 2, 3, 0 },
      { "OpTypeFloat of 2 words", TYPE_FLOAT, 2, 3, 0 },
      { "OpConstant of 1 word", CONSTANT, 1, 0, 0 },
      { "OpConstant of 2 words", CONSTANT, 2, 1, 0 },
      { "OpConstant of 3 words (no value)", CONSTANT, 3, 1, 4 },
      { "OpSpecConstant of 2 words", SPEC_CONSTANT, 2, 1, 0 },
      { "OpConstantComposite of 1 word", CONSTANT_COMPOSITE, 1, 0, 0 },
      { "OpConstantComposite of 2 words", CONSTANT_COMPOSITE, 2, 5, 0 },
      { "OpConstantComposite of 3 words (the WorkgroupSize id, no components)", CONSTANT_COMPOSITE, 3, 5, 2 },
      { "OpSpecConstantComposite of 3 words", SPEC_CONSTANT_COMPOSITE, 3, 5, 2 },
   };
   const size_t hn = sizeof(head) / sizeof(head[0]);
   for (unsigned i = 0; i < sizeof(cut) / sizeof(cut[0]); i++) {
      const size_t n = hn + cut[i].wc;
      uint32_t *w = malloc(n * 4);   /* of the module's size: a read past it is seen under the address sanitizer */
      memcpy(w, head, sizeof(head));
      w[hn] = (cut[i].wc << 16) | cut[i].op;
      if (cut[i].wc > 1)
         w[hn + 1] = cut[i].a0;
      if (cut[i].wc > 2)
         w[hn + 2] = cut[i].a1;
      struct xmx_spv_info info;
      CHECK(xmx_spv_scan(w, n, &info) && !info.nconsts && !info.has_magic && !info.wg[0] && !info.wg[1] && !info.wg[2],
            "a module that ends with an %s: not scanned, or something was taken from it", cut[i].what);
      free(w);
   }
   /* the same instructions in full are still taken: a 32-bit constant, and the work-group size from a composite */
   static const uint32_t full[] = { 0x07230203u, 0x00010300u, 0, 16, 0,
                                    (4u << 16) | DECORATE, 2, 11, 25, (4u << 16) | TYPE_INT, 1, 32, 0,
                                    (4u << 16) | CONSTANT, 1, 3, 7, (4u << 16) | CONSTANT, 1, 4, XMX_MAGIC,
                                    (6u << 16) | CONSTANT_COMPOSITE, 6, 2, 3, 3, 4 };
   struct xmx_spv_info info;
   CHECK(xmx_spv_scan(full, sizeof(full) / sizeof(full[0]), &info) && info.nconsts == 2 && info.consts[0] == 7 &&
         info.has_magic && info.wg[0] == 7 && info.wg[1] == 7 && info.wg[2] == XMX_MAGIC,
         "a module with whole instructions: %u constants, magic %d, work-group size %u %u %u", info.nconsts,
         info.has_magic, info.wg[0], info.wg[1], info.wg[2]);
   printf("test_synth: SPIR-V modules cut short checked\n");
}

int
main(int argc, char **argv)
{
   setvbuf(stdout, NULL, _IOLBF, 0);   /* the lines so far are there when a sanitizer stops the test */
   test_cmlb();
   test_pack();
   test_marks(argc > 1 ? argv[1] : ".");
   test_spv();
   /* the kernel of the binaries: 3 surfaces at binding-table indices 1..3, a sampler, group_count, 2x1x1 at 128 GRF */
   memcpy(khdr, "CML1", 4);
   w32(khdr + XMX_H_GRF, 128);
   w32(khdr + XMX_H_LWS, 2);
   w32(khdr + XMX_H_LWS + 4, 1);
   w32(khdr + XMX_H_LWS + 8, 1);
   w32(khdr + XMX_H_NSURF, 3);
   w32(khdr + XMX_H_BARRIERS, 0x80000000u);
   for (uint32_t k = 0; k < 3; k++) {
      w32(khdr + XMX_H_BTI + 4 * k, k + 1);
      w32(khdr + XMX_H_TABLE_IDX + 4 * k, k);
   }
   for (unsigned i = 0; i < sizeof(kcode); i++)
      kcode[i] = (uint8_t)(0x40 + i);
   unsigned nl = 0;
   for (; nl < sizeof(anv_layouts) / sizeof(anv_layouts[0]); nl++)
      test_anvbin_layout(&anv_layouts[nl]);
   printf("test_synth: driver binaries checked in %u layouts\n", nl);
   if (fails)
      printf("test_synth: %d check(s) FAILED\n", fails);
   else
      printf("test_synth: all passed\n");
   return fails != 0;
}
