#!/usr/bin/env python3
"""prologue_asm.py - the layer's kernel prologue as IGA assembly text, and IGA through its C API.

A kernel compiled with -noLoadPayload expects its payload in registers instead of loading it: the cross-thread data
in r2 (r3 when it is larger than 64 bytes) and the local ids in r1.0-2:uw. An unpatched ANV starts the thread with
r0 (thread id in r0.2[7:0]) and, with inline data, num_workgroups in r1.0-2. The prologue builds the payload from
those (64-byte GRF, Xe2 and Xe3): the cross-thread data image of the .cmk header as immediates, group_count copied
from the inline data, then the local ids from the thread id. r4 is scratch. Tested on an Xe3 device in E3/E3b of the
decoupling work. Mesa 26.3 starts a compute thread the same way on Xe2 (brw_cs_thread_payload: r0, then the inline
data, for every generation from 12.5 on); the encodings are assembled per platform (--gen).

Used by gen_prologue_table.py (the C table of the layer) and by the layer's tests (reference prologues).
Needs libiga64 of the IGC bundle: IGC=<bundle>/igc (the folder that holds igc/local/lib).
"""
import ctypes as C
import os
import struct
import sys

# IGA platform ids, as iga_platforms_list of libiga64 reports them (0x2000000 "xe2"/"lnl", 0x3000000 "xe3"/"ptl")
IGA_XE2 = (2 << 24) | 0
IGA_XE3 = (3 << 24) | 0
PLATFORMS = {'xe2': IGA_XE2, 'xe3': IGA_XE3}


class CtxOpts(C.Structure):
    _fields_ = [('cb', C.c_size_t), ('gen', C.c_int)]


class AsmOpts(C.Structure):
    _fields_ = [('cb', C.c_uint32), ('enabled_warnings', C.c_uint32), ('encoder_opts', C.c_uint32),
                ('syntax_opts', C.c_uint32), ('r0', C.c_uint32), ('r1', C.c_uint32),
                ('sbid_count', C.c_uint32), ('swsb_encode_mode', C.c_uint32)]


class Diag(C.Structure):
    _fields_ = [('line', C.c_uint32), ('column', C.c_uint32), ('offset', C.c_uint32), ('extent', C.c_uint32),
                ('message', C.c_char_p)]


_lib = None


def lib():
    global _lib
    if _lib is None:
        igc = os.environ.get('IGC', os.path.expanduser('~/decouple-exp/igc/igc'))
        _lib = C.CDLL(f'{igc}/igc/local/lib/libiga64.so.2')
    return _lib


def assemble(text, gen=IGA_XE3):
    """IGA text -> bytes; no auto-compaction, SWSB as written (every instruction is 16 bytes)."""
    L = lib()
    ctx = C.c_void_p()
    st = L.iga_context_create(C.byref(CtxOpts(C.sizeof(CtxOpts), gen)), C.byref(ctx))
    assert st == 0, f'iga_context_create {st}'
    o = AsmOpts(C.sizeof(AsmOpts), 0x5, 0, 0, 0, 0, 16, 0)
    out = C.c_void_p()
    n = C.c_uint32()
    st = L.iga_context_assemble(ctx, C.byref(o), text.encode(), C.byref(out), C.byref(n))
    if st != 0:
        ds = C.POINTER(Diag)()
        dn = C.c_uint32()
        L.iga_context_get_errors(ctx, C.byref(ds), C.byref(dn))
        msg = '; '.join(ds[i].message.decode() for i in range(dn.value))
        L.iga_context_release(ctx)
        raise SystemExit(f'iga_context_assemble failed ({st}): {msg}')
    code = C.string_at(out, n.value)
    L.iga_context_release(ctx)
    return code


class DisOpts(C.Structure):
    _fields_ = [('cb', C.c_size_t), ('formatting_opts', C.c_uint32), ('base_pc_offset', C.c_uint32),
                ('decoder_opts', C.c_uint32)]


def disassemble(code, gen=IGA_XE3):
    """bytes -> IGA text, with IGA's decoding of send messages in the comments (for the generators' checks)"""
    L = lib()
    ctx = C.c_void_p()
    st = L.iga_context_create(C.byref(CtxOpts(C.sizeof(CtxOpts), gen)), C.byref(ctx))
    assert st == 0, f'iga_context_create {st}'
    out = C.c_char_p()
    st = L.iga_context_disassemble(ctx, C.byref(DisOpts(C.sizeof(DisOpts), 0, 0, 0)), code, len(code), None, None,
                                   C.byref(out))
    text = out.value.decode() if st == 0 else ''
    L.iga_context_release(ctx)
    assert st == 0, f'iga_context_disassemble {st}'
    return text


def log2(v):
    assert v & (v - 1) == 0, f'{v} is not a power of two'
    return v.bit_length() - 1


def ins(s):
    return f'(W)     {s} {{A@1}}'


# the instruction forms, each with its variable fields as parameters
def clr(r):                   # rR = 0
    return ins(f'mov (16|M0)              r{r}.0<1>:ud    0x0:ud')


def imm(slot, v):             # dword `slot` of r2..r3 = v
    return ins(f'mov (1|M0)               r{2 + slot // 16}.{slot % 16}<1>:ud    0x{v:x}:ud')


def gc(slot, i):              # dword `slot` of r2..r3 = num_workgroups[i] (inline data, r1.i)
    return ins(f'mov (1|M0)               r{2 + slot // 16}.{slot % 16}<1>:ud    r1.{i}<0;1,0>:ud')


def tid():                    # r4.0 = thread id in the group
    return ins('and (1|M0)               r4.0<1>:ud    r0.2<0;1,0>:ud    0xff:ud')


def r1clr():
    return ins('mov (16|M0)              r1.0<1>:ud    0x0:ud')


def and41(m):
    return ins(f'and (1|M0)               r4.1<1>:ud    r4.0<0;1,0>:ud    0x{m:x}:ud')


def shr42(s):
    return ins(f'shr (1|M0)               r4.2<1>:ud    r4.0<0;1,0>:ud    0x{s:x}:ud')


def and42(m):
    return ins(f'and (1|M0)               r4.2<1>:ud    r4.2<0;1,0>:ud    0x{m:x}:ud')


def shr43(s):
    return ins(f'shr (1|M0)               r4.3<1>:ud    r4.0<0;1,0>:ud    0x{s:x}:ud')


def lid(i):                   # r1.i:uw = local id i
    return ins(f'mov (1|M0)               r1.{i}<1>:uw    r4.{i + 1}<0;1,0>:ud')


def prologue_lines(hdr, gc_off=None):
    """hdr: the CMK2/CML1 header (472 bytes or more). Same program as E3b's gen_prologue2.py."""
    code_size, grf, slm, barriers, lx, ly, lz, cross, per = struct.unpack_from('<9I', hdr, 4)
    cd = hdr[40:40 + 128]
    nreg = (cross + 63) // 64
    assert 1 <= nreg <= 2 or cross == 0
    nreg = max(nreg, 1)
    L = [clr(2 + r) for r in range(nreg)]
    for i in range(nreg * 16):
        v = struct.unpack_from('<I', cd, 4 * i)[0] if 4 * i < 128 else 0
        if v and 4 * i < cross:
            L.append(imm(i, v))
    if gc_off is not None:
        for i in range(3):
            L.append(gc(gc_off // 4 + i, i))
    L += [tid(), r1clr(), and41(lx - 1), shr42(log2(lx)), and42(ly - 1), shr43(log2(lx * ly)), lid(0), lid(1), lid(2)]
    return L


def prologue_bytes(hdr, gc_off=None, gen=IGA_XE3):
    return assemble('\n'.join(prologue_lines(hdr, gc_off)) + '\n', gen)


if __name__ == '__main__':
    # prologue_asm.py [--gen xe2|xe3] <.cmk or .cml> [GC_OFF] <out.bin>: the assembled prologue of that kernel
    # (default platform xe3)
    args = sys.argv[1:]
    gen = IGA_XE3
    if args[:1] == ['--gen']:
        gen = PLATFORMS[args[1]]
        args = args[2:]
    d = open(args[0], 'rb').read()
    g = int(args[1], 0) if len(args) > 2 else None
    if d[:4] == b'CML1':
        gv = struct.unpack_from('<I', d, 472)[0]
        g = None if gv == 0xffffffff else gv
    open(args[-1], 'wb').write(prologue_bytes(d, g, gen))


# ---- the heap-mode prologue (kernels compiled with bindless surfaces, vkd3d-proton's VK_EXT_descriptor_heap) ----
# The inline data (r1) is laid out by the layer: dwords 0-2 num_workgroups, 3 the resource heap's offset from the
# bindless surface state base (ANV's heap.surfaces_offset), 4-5 the address of this dispatch's push data. The
# cross-thread data may fill r2..r5 (bindless handles are 8 bytes each), so the scratch registers are r20 and up:
# r20-r23 the push data (as many dwords as the kernel's tables need), r24 a handle being built, r25 the handles' bases
# (surfaces_offset + a constant), r26 the load address, r28 the thread id work.
HLOAD_SIZES = (1, 2, 3, 4, 8, 16, 32, 64)   # the vector sizes of a transposed LSC load


def hload_size(need):         # the smallest load of at least `need` dwords
    return next(n for n in HLOAD_SIZES if n >= need)


def hclr(r):                  # rR = 0 (r2..r5)
    return ins(f'mov (16|M0)              r{r}.0<1>:ud    0x0:ud')


def himm(slot, v):            # dword `slot` of r2..r5 = v
    return ins(f'mov (1|M0)               r{2 + slot // 16}.{slot % 16}<1>:ud    0x{v:x}:ud')


def hgc(slot, i):             # dword `slot` of r2..r5 = num_workgroups[i] (inline dword i)
    return ins(f'mov (1|M0)               r{2 + slot // 16}.{slot % 16}<1>:ud    r1.{i}<0;1,0>:ud')


def haddr():                  # r26.0:uq = the push data address (inline dwords 4-5)
    return ins('mov (1|M0)               r26.0<1>:uq   r1.2<0;1,0>:uq')


def hload(n):                 # r20.. = the first n dwords of push data (A64 transposed load, d32xNt)
    # LSC message descriptor: load, A64, d32, vector size, transposed, n * 4 bytes into ceil(n / 16) GRFs, 1 address GRF
    desc = 0x02000580 | (max(1, (4 * n + 63) // 64) << 20) | 0x8000 | (HLOAD_SIZES.index(n) << 12)
    return f'(W)     send.ugm (1|M0)          r20      r26  null:0  0x0            0x{desc:08X}           {{A@1,$0}}'


def hwait():
    return '        sync.nop                 null                             {$0.dst}'


def hshl(w, s):               # r24.0 = push dword w << s
    return ins(f'shl (1|M0)               r24.0<1>:ud   r{20 + w // 16}.{w % 16}<0;1,0>:ud   0x{s:x}:ud')


def hbase(j, c):              # r25.j = the heap's surface offset (inline dword 3) + c
    return ins(f'add (1|M0)               r25.{j}<1>:ud   r1.3<0;1,0>:ud   0x{c:x}:ud')


def hput2(slot, j):           # dword `slot` of r2..r5 = r24.0 + r25.j
    return ins(f'add (1|M0)               r{2 + slot // 16}.{slot % 16}<1>:ud    r24.0<0;1,0>:ud   '
               f'r25.{j}<0;1,0>:ud')


def htid():                   # r28.0 = thread id in the group
    return ins('and (1|M0)               r28.0<1>:ud   r0.2<0;1,0>:ud    0xff:ud')


def hand41(m):
    return ins(f'and (1|M0)               r28.1<1>:ud   r28.0<0;1,0>:ud   0x{m:x}:ud')


def hshr42(s):
    return ins(f'shr (1|M0)               r28.2<1>:ud   r28.0<0;1,0>:ud   0x{s:x}:ud')


def hand42(m):
    return ins(f'and (1|M0)               r28.2<1>:ud   r28.2<0;1,0>:ud   0x{m:x}:ud')


def hshr43(s):
    return ins(f'shr (1|M0)               r28.3<1>:ud   r28.0<0;1,0>:ud   0x{s:x}:ud')


def hlid(i):                  # r1.i:uw = local id i
    return ins(f'mov (1|M0)               r1.{i}<1>:uw    r28.{i + 1}<0;1,0>:ud')


def heap_prologue_lines(hdr, surfaces, sampler_handle=None):
    """hdr: a CMLB image (512-byte header). surfaces: [(push dword, shift, constant)] per surface, in surface order;
    the handle of surface k = (push[dword] << shift) + surfaces_offset + constant. Mirrors prologue.c
    (xmx_heap_full_code): the push data load (only the dwords the tables need) goes first and is waited for only after
    the cross-thread data and the local ids are built; the bases surfaces_offset + constant (one per distinct
    constant, at most 4) are added before the local ids overwrite r1, so each handle then takes a shift and an add."""
    code_size, grf, slm, barriers, lx, ly, lz, cross, per = struct.unpack_from('<9I', hdr, 4)
    cd = hdr[40:40 + 256]
    nsurf = struct.unpack_from('<I', hdr, 296)[0]
    slots = struct.unpack_from(f'<{nsurf}I', hdr, 300)
    smp, gc_off = struct.unpack_from('<2I', hdr, 492)
    nreg = max(1, (cross + 63) // 64)
    n = hload_size(1 + max((w for w, _, _ in surfaces), default=0))
    consts = []
    for _, _, c in surfaces:
        if c not in consts:
            consts.append(c)
    assert len(consts) <= 4
    cross_lines = [hclr(2 + r) for r in range(nreg)]
    for i in range(nreg * 16):
        v = struct.unpack_from('<I', cd, 4 * i)[0]
        if v and 4 * i < cross:
            cross_lines.append(himm(i, v))
    if gc_off != 0xffffffff:
        for i in range(3):
            cross_lines.append(hgc(gc_off // 4 + i, i))
    smp_lines = [himm(smp // 4, sampler_handle)] if smp != 0xffffffff and sampler_handle is not None else []
    lid_lines = [htid(), r1clr(), hand41(lx - 1), hshr42(log2(lx)), hand42(ly - 1), hshr43(log2(lx * ly)),
                 hlid(0), hlid(1), hlid(2)]
    L = [haddr(), hload(n)] + [hbase(j, c) for j, c in enumerate(consts)] if nsurf else []
    L += cross_lines + smp_lines + lid_lines
    if nsurf:
        L.append(hwait())
        for k, (w, s, c) in enumerate(surfaces):
            L += [hshl(w, s), hput2(slots[k] // 4, consts.index(c))]
    return L
