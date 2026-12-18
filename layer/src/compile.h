/* compile.h - the layer's kernels: cache, run-time compile, packing (the patched driver's anv_cm_kernel_path and
 * anv_cm_compile, for kernels compiled with -noLoadPayload into the layer's CML1 format). */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct xmx_dev_info {
   uint32_t pci_id;      /* VkPhysicalDeviceProperties::deviceID */
   uint32_t grf_bytes;   /* 64 on Xe2 and later, 32 on Xe-HPG / Xe-LPG */
   uint32_t max_grf;     /* 0: as the kernel's options ask (up to 256 GRF; XMX_LAYER_FORCE_GRF=256 on Xe3, a layer
                          * with the developer tools); 128: every kernel compiled for 128 GRF (Xe2 and Xe3, gens.h) */
   const char *gen;      /* generation name (gens.h), part of the cache file name; NULL = "any" */
   bool bindless;        /* compiled with bindless surfaces (CM_BINDLESS=1) into CMLB images, for vkd3d-proton's
                          * VK_EXT_descriptor_heap mode; their cache files are separate ("-bl") */
};

/* Cache file of a kernel: <XDG_CACHE_HOME or ~/.cache>/xess-xmx/kernels/<hash>_<pci>_<gen>[-g128]_<toolchain>.cml;
 * the toolchain value (xmx_toolchain_gen) is mixed with max_grf as well, so that 128- and 256-GRF images never share
 * a file. False (dir and path empty) if neither XDG_CACHE_HOME nor HOME is an absolute path: no cache, and no
 * compiles. */
bool xmx_cache_path(const struct xmx_dev_info *dev, const char *hash, char *dir, size_t dirlen, char *path,
                    size_t pathlen);

/* The CML1 image of a kernel, compiled from <sdir>/<name>.spv + .opt on a cache miss (name: the hash, or dyn_<id> of
 * an older shim with id >= 0). malloc'd image in *img; false if it cannot be had - then <sdir>/compile_failed.txt
 * gets the line "<id> <hash>" as with the driver ("<id> <hash> heap" for a bindless compile, see below), and the
 * kernel is not tried again in this process. A miss of a kernel
 * named by its hash (id < 0) also queues every other kernel of sdir without a cache file for background compiles
 * (XMX_LAYER_COMPILE_JOBS at a time, the calling thread included; see compile.c). Thread-safe. */
bool xmx_kernel_get(const struct xmx_dev_info *dev, const char *sdir, int id, const char *name, const char *hash,
                    uint8_t **img, size_t *n);

/* ---- compile_failed.txt, the marker of a kernel folder sdir: while it exists, the shim keeps XeSS off XMX ----
 * One line per kernel, "<id> <hash>" (id -1 for a kernel named by its hash), then a word that says what failed:
 * none - its compile (the patched driver's retry compiles it again); "layer" - the layer could not bind it on
 * vkd3d-proton's classic heap (the retry keeps the line); "heap" - the layer could not bind it, or compile it
 * bindless, in vkd3d-proton's VK_EXT_descriptor_heap mode. A "heap" line says nothing about the classic heap or about
 * the patched driver, but the shim only looks whether the file exists. So a marker in which every kernel is a "heap"
 * line is set aside as XMX_FAILED_HEAP_FILE while the game runs on the classic heap, and is put back when it runs in
 * heap mode again, where it still holds. Thread-safe; two processes of one prefix are not serialized (compile.c). */
#define XMX_FAILED_FILE "compile_failed.txt"
#define XMX_FAILED_HEAP_FILE "compile_failed_heap.txt"

/* appends "<id> <hash>[ <word>]" to the marker (word: NULL, "layer" or "heap") */
void xmx_failed_mark(const char *sdir, int id, const char *hash, const char *word);

/* A device on the classic heap: a marker of "heap" lines alone is renamed to XMX_FAILED_HEAP_FILE. Returns the number
 * of kernels set aside; 0 if there is no marker or it lists a kernel of another kind (it stays as it is); -errno if
 * it could not be renamed. */
int xmx_failed_heap_aside(const char *sdir);

/* Heap mode: the lines of a marker that was set aside go back into the marker (which keeps the time of its newest
 * failure, for the shim's and the driver's comparisons), and the file set aside is removed. Returns the number of
 * kernels it listed, 0 if nothing was set aside. */
unsigned xmx_failed_heap_back(const char *sdir);

/* Generation of the toolchain (IGC/ocloc file names, the compile script's code, the layer's packer version,
 * CM_DEVICE), for this process's compile script; xmx_toolchain_gen_for: for the script at that path (NULL: none). */
uint32_t xmx_toolchain_gen(void);
uint32_t xmx_toolchain_gen_for(const char *helper_script);
/* FNV-1a step over a script's code: blank lines and comment lines (the first character other than a space or a tab is
 * '#') are left out, every other line goes in with a '\n' (also the last one if it has none), then the number of bytes
 * that went in. So a change of a comment keeps the cached kernels. tools/session-check.sh computes the same, to find
 * the cache files of older generations; the patched driver (patches/0001, anv_cm_toolchain_gen) still hashes its
 * scripts byte for byte. A comment at the end of a line of code counts as code. */
uint32_t xmx_script_hash(uint32_t h, const uint8_t *s, size_t n);

/* Appends a line to the compile log (CM_LOG, else ~/.cache/xess-xmx/compile.log), as the driver does. */
void xmx_compile_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* mkdir -p */
void xmx_mkdirs(const char *path);
