/* prologue.h - the code the layer gives the driver: prologue (payload into registers, see tools/prologue_asm.py) +
 * the kernel compiled with -noLoadPayload. 64-byte GRF encodings, one table per instruction set (Xe3, Xe2). */
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "cmk.h"

/* the instruction set of the prologue (prologue_table.inc has one table each) */
enum xmx_isa {
   XMX_ISA_XE3,
   XMX_ISA_XE2,
   XMX_ISA_COUNT,
};

/* prologue of a kernel: malloc'd, *n bytes (a multiple of 16); NULL if the kernel cannot get one (work-group size
 * not a power of two in x/y, cross-thread data larger than two registers, unknown isa). */
uint8_t *xmx_prologue(const struct xmx_cml *k, enum xmx_isa isa, size_t *n);

/* prologue + kernel code, malloc'd */
uint8_t *xmx_full_code(const struct xmx_cml *k, enum xmx_isa isa, size_t *n);

/* Heap mode (a CMLB kernel, vkd3d-proton's VK_EXT_descriptor_heap): surface k's bindless handle is
 * (push data dword `dword` << `shift`) + the heap's surface offset (inline dword 3) + `constant`. The bind map puts
 * num_workgroups into inline dwords 0-2, the heap's surface offset into 3 and the push data address into 4-5 (see
 * anvbin_kernel_heap). sampler_handle: the SAMPLER_STATE pointer for the kernel's sampler argument, if it has one.
 * The prologue loads only the push data dwords up to the highest `dword` (the smallest transposed load that holds
 * them) and waits for them only after the cross-thread data and the local ids; at most 4 distinct constants (NULL
 * otherwise). */
struct xmx_heap_surf {
   uint32_t dword, shift, constant;
};
uint8_t *xmx_heap_full_code(const struct xmx_cml *k, const struct xmx_heap_surf *surf, uint32_t sampler_handle,
                            enum xmx_isa isa, size_t *n);
