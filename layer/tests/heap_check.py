#!/usr/bin/env python3
"""heap_check.py [--gen xe2|xe3] <out prefix>... - compares the C-built heap prologues (test_heap.c: <prefix>.pro,
built for the same platform, default xe3) with prologue_asm.heap_prologue_lines assembled by IGA for the same CMLB
image and the test surfaces of test_heap.c. Needs IGC."""
import struct
import sys

sys.path.insert(0, __file__.rsplit('/', 2)[0] + '/tools')
import prologue_asm as P

args = sys.argv[1:]
gen, name = P.IGA_XE3, 'xe3'
if args[:1] == ['--gen']:
    name = args[1]
    gen = P.PLATFORMS[name]
    args = args[2:]
bad = 0
for prefix in args:
    cmlb = open(prefix + '.cmlb', 'rb').read()
    nsurf = struct.unpack_from('<I', cmlb, 296)[0]
    kinds = struct.unpack_from(f'<{nsurf}I', cmlb, 396)
    surfaces = [(1 + k if nsurf % 2 else (1 + 3 * k) % 64, 7,
                 (256 if kinds[k] == 1 else 320) + (0x10000 if nsurf % 3 == 0 and k % 2 else 0)) for k in range(nsurf)]
    ref = P.assemble('\n'.join(P.heap_prologue_lines(cmlb, surfaces, 0x40001000)) + '\n', gen)
    got = open(prefix + '.pro', 'rb').read()
    if ref != got:
        bad += 1
        print(f'MISMATCH {prefix}: {len(got)} vs {len(ref)} bytes')
print(f'heap prologues ({name}): {len(args) - bad} identical, {bad} different')
sys.exit(1 if bad or not args else 0)
