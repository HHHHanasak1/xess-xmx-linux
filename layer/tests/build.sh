#!/bin/bash
# tests/build.sh [out dir] - build the test shaders and the unit tests of the layer, then run them (Linux, needs gcc and
# glslangValidator).
set -eu
T="$(cd "$(dirname "$0")" && pwd)"
O="${1:-$T/out}"
mkdir -p "$O"
CC=(gcc -std=c11 -O1 -g -Wall -Wextra -Werror -Wno-format-truncation)   # every test is built with these
spv() { # <name> <defines...>
  local n=$1; shift
  glslangValidator -V --target-env vulkan1.1 -S comp "$@" "$T/ph.comp" -o "$O/$n.spv" >/dev/null
}
spv kernel_vec     -DWX=1 -DWY=1 -DWZ=23 -DA=0x55667788u -DB=0x11223344u
spv kernel_scalar  -DWX=1 -DWY=1 -DWZ=23 -DA=0x55667788u -DB=0x11223344u -DSCALAR
spv canary         -DWX=1 -DWY=1 -DWZ=19 -DA=0x00414e43u -DB=0x7fa15952u
spv canary_bad     -DWX=1 -DWY=1 -DWZ=19 -DA=0x00414e43u -DB=0x00000000u
spv canary_legacy  -DWX=1 -DWY=1 -DWZ=17 -DA=0u -DB=0u
spv legacy         -DWX=3 -DWY=2 -DWZ=11 -DA=0u -DB=0u
spv plain          -DWX=8 -DWY=8 -DWZ=1 -DA=0u -DB=0u -DPLAIN
spv other          -DWX=8 -DWY=8 -DWZ=1 -DA=0u -DB=0u
"${CC[@]}" -o "$O/test_placeholder" "$T/test_placeholder.c" "$T/../src/placeholder.c"
"$O/test_placeholder" "$O"
# XMX_LAYER_FSR (src/fsr.c): the rule for a 1x1 shading rate, what the SPIR-V of a stage says (glslang's modules below),
# the copy of a graphics pipeline create info and the command buffer state against a model of the driver. It needs
# the Vulkan headers: VULKAN_HEADERS as for build.sh, else the system's.
INC=(); [ -n "${VULKAN_HEADERS:-}" ] && INC+=(-I"$VULKAN_HEADERS/include")
for s in prim.vert plain.vert xfb.geom rate.frag; do
  glslangValidator -V --target-env vulkan1.1 "$T/fsr_$s" -o "$O/fsr_${s/./_}.spv" >/dev/null
done
"${CC[@]}" "${INC[@]}" -o "$O/test_fsr" "$T/test_fsr.c" "$T/../src/fsr.c"
"$O/test_fsr" "$O"
# XMX_LAYER_FILL (src/fill.c): what a vkCmdFillBuffer becomes against the command's rules, the fill shader's index
# arithmetic and its shape in the SPIR-V build.sh makes of src/fill.comp, the switch, the line of counters
glslangValidator -V --target-env vulkan1.1 -S comp "$T/../src/fill.comp" -o "$O/fill.spv" >/dev/null
"${CC[@]}" "${INC[@]}" -o "$O/test_fill" "$T/test_fill.c" "$T/../src/fill.c"
"$O/test_fill" "$O"
# XMX_LAYER_SUBMIT_BARRIER (src/submit.c): the switch, the versions and the kernel driver the mode is for, the barrier's
# shape, which command buffers of a call are left out against the rule written a second time, the line of counters
"${CC[@]}" "${INC[@]}" -o "$O/test_submit" "$T/test_submit.c" "$T/../src/submit.c"
"$O/test_submit" "$O"
# XMX_LAYER_PACE (src/pace.c) against a model of a driver and of an application that presents as vkd3d-proton does, in
# real time (17 s): presents at even intervals stay on the caller's thread, frame generation's move to the layer's
# thread in their order and go out apart, with the structures they came with, and pass through again afterwards
"${CC[@]}" "${INC[@]}" -o "$O/test_pace" "$T/test_pace.c" "$T/../src/pace.c" -lpthread
"$O/test_pace" "$O"
# the same model with a GPU that stalls for 2.6 s and with a lost device (7 s): no present call waits for good
"${CC[@]}" "${INC[@]}" -o "$O/test_pace_stall" "$T/test_pace_stall.c" "$T/../src/pace.c" -lpthread
"$O/test_pace_stall" "$O"
# the rule that turns the pacing on and off (src/pace.c included), fed with made-up ready times: frame generation's
# images, images that pacing evens out (the hold against flapping), frame generation turned off, A/B stretches, a long
# gap between two images; the release's bookkeeping by hand (frame latency, acquire) and the GPU figures from made-up
# fdinfo files
"${CC[@]}" "${INC[@]}" -o "$O/test_pace_rule" "$T/test_pace_rule.c" -lpthread
"$O/test_pace_rule"
# the release (src/pace.c included) against a model of vkd3d-proton's swap chain and of a display, in real time (40 s):
# a Present at its frame latency and an acquire never wait for an image the layer holds made, no release where the
# game does not wait, the A/B stretches, a swap chain made anew and one destroyed while images are held
"${CC[@]}" "${INC[@]}" -o "$O/test_pace_release" "$T/test_pace_release.c" -lpthread
"$O/test_pace_release" "$O"
"${CC[@]}" -o "$O/test_cmk" "$T/test_cmk.c" "$T/../src/cmk.c"
# the offline kernel set (zebins with the cmk_pack.py image of each), if present
CMK_SET="${CMK_SET:-$HOME/decouple-exp/out/nlpi}"
if [ -d "$CMK_SET" ]; then "$O/test_cmk" "$CMK_SET"; else echo "test_cmk: skipped, no $CMK_SET"; fi
"${CC[@]}" -o "$O/test_compile" "$T/test_compile.c" "$T/../src/compile.c" "$T/../src/cmk.c" \
  "$T/../src/placeholder.c"
# the generation in the cache file names: a change of the compile script's comments keeps it, one of its code does not
rm -rf "$O/gen-scripts"
"$O/test_compile" gen "$T/../../tools/cm-compile.sh" "$O/gen-scripts"
# a helper that hangs: killed after ANV_CM_COMPILE_TIMEOUT with its child, the kernel marked failed
"${CC[@]}" -o "$O/test_compile_timeout" \
  "$T/test_compile_timeout.c" "$T/../src/compile.c" "$T/../src/cmk.c"
"$O/test_compile_timeout" "$O"
# compile jobs: failing compiles at most XMX_LAYER_COMPILE_JOBS at a time; only the needed kernel marked failed
"${CC[@]}" -o "$O/test_compile_parallel" \
  "$T/test_compile_parallel.c" "$T/../src/compile.c" "$T/../src/cmk.c" -lpthread
"$O/test_compile_parallel" fail "$O"
# end to end with ocloc: needs a kernel folder (dyn_N.spv/.opt + map.txt), the -noLoadPayload reference set and an IGC
KSET="${KSET:-$HOME/decouple-exp/kernels/igdext_kernels}"
if [ -d "$KSET" ] && [ -d "$CMK_SET" ] && [ -n "${XMX_IGC_DIR:-}" ]; then
  K="$O/kset"; rm -rf "$K" "$O/cache"; mkdir -p "$K"
  cp "$KSET"/dyn_[0-9].spv "$KSET"/dyn_[0-9].opt "$KSET"/map.txt "$K/"
  OLD="$O/old-cm-compile.sh"   # the script without CM_NO_LOAD_PAYLOAD (before this change)
  sed '/CM_NO_LOAD_PAYLOAD:-/,/^  fi$/c\  "$OCLOC" compile -spirv_input -file "$SPV" -device "$DEV" -out_dir "$W" -output k -options "-vc-codegen $fl" > "$W/ocloc.log" 2>&1' \
    "$T/../../tools/cm-compile.sh" > "$OLD"
  ANV_CM_HELPER="$T/../../tools/cm-compile.sh" CM_DEVICE=ptl XDG_CACHE_HOME="$O/cache" CM_LOG="$O/compile.log" \
    "$O/test_compile" "$K" "$CMK_SET" "$OLD"
  # Xe2 (B580 id, no CM_DEVICE: the script's own target choice): every kernel at 128 GRF, its own cache files
  rm -rf "$O/cache"
  TEST_GEN=xe2 ANV_CM_HELPER="$T/../../tools/cm-compile.sh" XDG_CACHE_HOME="$O/cache" CM_LOG="$O/compile.log" \
    "$O/test_compile" "$K" "$CMK_SET" "$OLD"
  # the whole folder under its hash names, one after another (1) and with the compile jobs (8): the same cache files
  H="$O/hset"; rm -rf "$H" "$O/cache1" "$O/cache8"; mkdir -p "$H"
  while read -r i h; do [ -f "$KSET/dyn_$i.spv" ] && cp "$KSET/dyn_$i.spv" "$H/$h.spv" && cp "$KSET/dyn_$i.opt" "$H/$h.opt"; done \
    < "$KSET/map.txt"
  for j in 1 8; do
    XMX_LAYER_COMPILE_JOBS=$j ANV_CM_HELPER="$T/../../tools/cm-compile.sh" CM_DEVICE=ptl XDG_CACHE_HOME="$O/cache$j" \
      CM_LOG="$O/compile.log" "$O/test_compile_parallel" run "$H"
  done
  diff -r "$O/cache1/xess-xmx/kernels" "$O/cache8/xess-xmx/kernels" && echo "test_compile_parallel: same cache files"
else
  echo "test_compile: skipped (KSET, CMK_SET or XMX_IGC_DIR missing)"
fi
# prologue: the C tables against the assembler, for every kernel of the set and each platform (needs IGC for libiga64)
"${CC[@]}" -o "$O/test_prologue" "$T/test_prologue.c" \
  "$T/../src/prologue.c" "$T/../src/cmk.c"
pro_check() { # <set root with N/k_*.bin> <platform> <label>: prologue of every kernel, C table vs assembler
  local root=$1 plat=$2 P="$O/pro-$3" same=0 diff=0 none=0 n=0 d i z
  rm -rf "$P"; mkdir -p "$P"
  for d in "$root"/*/; do
    i=$(basename "$d"); z=$(ls "$d"k_*.bin 2>/dev/null | head -1); [ -n "$z" ] && [ -f "$KSET/dyn_$i.opt" ] || continue
    n=$((n + 1))
    "$O/test_prologue" cml "$z" "$KSET/dyn_$i.opt" "$P/$i.cml" || { none=$((none + 1)); continue; }
    if ! "$O/test_prologue" pro "$P/$i.cml" "$P/$i.c.bin" "$plat"; then none=$((none + 1)); continue; fi
    python3 "$T/../tools/prologue_asm.py" --gen "$plat" "$P/$i.cml" "$P/$i.py.bin"
    if cmp -s "$P/$i.c.bin" "$P/$i.py.bin"; then same=$((same + 1)); else diff=$((diff + 1)); fi
  done
  echo "test_prologue ($3, $plat): $n kernels, $same identical to the assembler, $diff different, $none without a prologue"
  [ "$diff" = 0 ] && [ "$none" = 0 ] && [ "$n" -gt 0 ]
}
if [ -d "$KSET" ] && [ -d "$CMK_SET" ] && [ -n "${IGC:-}" ]; then
  pro_check "$CMK_SET" xe3 ptl-set
  pro_check "$CMK_SET" xe2 ptl-set
else
  echo "test_prologue: skipped (KSET, CMK_SET or IGC missing)"
fi
# Xe2: the whole kernel folder compiled as the layer does on a B580 (CM_MAX_GRF=128, -noLoadPayload): each kernel at
# 128 GRF with no scratch, then the Xe2 prologue of each against the assembler. XE2_SET=0 skips it (one ocloc run per
# kernel).
if [ "${XE2_SET:-1}" != 0 ] && [ -d "$KSET" ] && [ -n "${XMX_IGC_DIR:-}" ] && [ -n "${IGC:-}" ]; then
  X="$O/xe2set"; rm -rf "$X"; mkdir -p "$X"
  ok=0; bad=0; n=0
  for s in "$KSET"/dyn_*.spv; do
    i=${s##*/dyn_}; i=${i%.spv}; [ -f "$KSET/dyn_$i.opt" ] || continue
    n=$((n + 1)); mkdir -p "$X/$i"
    if CM_OUT_DIR="$X/$i" CM_NO_LOAD_PAYLOAD=1 CM_MAX_GRF=128 CM_PCI_ID=0xe20b CM_LOG="$O/compile.log" \
         /bin/sh "$T/../../tools/cm-compile.sh" "$s" "$KSET/dyn_$i.opt" "$X/$i/ignored.cmk" &&
       z=$(ls "$X/$i"/k_*.bin 2>/dev/null | head -1) && [ -n "$z" ] &&
       grep -a -q -E 'grf_count:[[:space:]]+128$' "$z" && ! grep -a -q per_thread_memory_buffers "$z" &&
       ! grep -q -e '-doubleGRF' -e 'register-file-size=256' "$X/$i/info"; then
      ok=$((ok + 1))
    else
      bad=$((bad + 1)); echo "   xe2 compile: dyn_$i not at 128 GRF without scratch"
    fi
  done
  echo "xe2 compile: $n kernels, $ok at 128 GRF without scratch, $bad not"
  [ "$bad" = 0 ] && [ "$n" -gt 0 ]
  pro_check "$X" xe2 bmg-set
else
  echo "xe2 compile: skipped (XE2_SET=0, or KSET, XMX_IGC_DIR or IGC missing)"
fi
# heap mode (vkd3d-proton's VK_EXT_descriptor_heap): every kernel of the folder compiled with bindless surfaces as the
# layer compiles it there (CM_BINDLESS=1, -noLoadPayload, 128 GRF), packed into its CMLB image, which must have the
# stateful build's surfaces in the same order (test_heap), and its heap prologue against the assembler (heap_check.py):
# for Xe3 (ptl, against the -noLoadPayload set) and, after the Xe2 compile above, Battlemage (B580 id) and Lunar Lake
# (an LNL id), both against the B580 stateful build. HEAP_SET=0 skips it (one ocloc run per kernel and target).
"${CC[@]}" -o "$O/test_heap" "$T/test_heap.c" "$T/../src/cmk.c" "$T/../src/prologue.c"
heap_set() { # <label> <stateful set: N/k_*.bin> <isa> <cm-compile.sh variables...>
  local label=$1 st=$2 isa=$3 H="$O/heap-$1" n=0 ok=0 j=0 s i r; shift 3
  rm -rf "$H"; mkdir -p "$H"
  for s in "$KSET"/dyn_*.spv; do
    i=${s##*/dyn_}; i=${i%.spv}
    [ -f "$KSET/dyn_$i.opt" ] && ls "$st/$i"/k_*.bin >/dev/null 2>&1 || continue
    n=$((n + 1)); mkdir -p "$H/$i"
    (
      z=$(ls "$st/$i"/k_*.bin | head -1)
      if env "$@" CM_OUT_DIR="$H/$i" CM_NO_LOAD_PAYLOAD=1 CM_BINDLESS=1 CM_MAX_GRF=128 CM_LOG="$O/compile.log" \
           /bin/sh "$T/../../tools/cm-compile.sh" "$s" "$KSET/dyn_$i.opt" "$H/$i/ignored.cmk" &&
         b=$(ls "$H/$i"/k_*.bin 2>/dev/null | head -1) && [ -n "$b" ] && grep -q -e '-bindless' "$H/$i/info" &&
         "$O/test_heap" --gen "$isa" "$b" "$z" "$KSET/dyn_$i.opt" "$H/$i/k" > "$H/$i/test.txt" 2>&1; then
        echo ok > "$H/$i/result"
      else
        echo "dyn_$i: $(tail -1 "$H/$i/test.txt" 2>/dev/null)" > "$H/$i/result"
      fi
    ) &
    j=$((j + 1)); [ "$j" -lt "$(nproc)" ] || { wait -n || true; j=$((j - 1)); }
  done
  wait
  local packed=()
  for r in "$H"/*/result; do
    if [ "$(cat "$r")" = ok ]; then ok=$((ok + 1)); packed+=("${r%/result}/k"); else echo "   heap ($label): $(cat "$r")"; fi
  done
  echo "test_heap ($label): $n kernels, $ok packed bindless with the stateful build's surfaces, $((n - ok)) not"
  [ "$n" -gt 0 ] && python3 "$T/heap_check.py" --gen "$isa" "${packed[@]}" && [ "$ok" = "$n" ]
}
if [ "${HEAP_SET:-1}" != 0 ] && [ -d "$KSET" ] && [ -d "$CMK_SET" ] && [ -n "${XMX_IGC_DIR:-}" ] && [ -n "${IGC:-}" ]; then
  heap_set ptl "$CMK_SET" xe3 CM_DEVICE=ptl
  if [ -d "$O/xe2set" ]; then
    heap_set bmg "$O/xe2set" xe2 CM_PCI_ID=0xe20b
    heap_set lnl "$O/xe2set" xe2 CM_PCI_ID=0x64a0
  fi
else
  echo "test_heap: skipped (HEAP_SET=0, or KSET, CMK_SET, XMX_IGC_DIR or IGC missing)"
fi
# the driver's serialized shaders: round trip of exported blobs (TEMPLATES: a folder of *.blob from a Mesa 26.1.2 device)
B3="$T/../third_party/blake3"
B3SRC=("$B3/blake3.c" "$B3/blake3_dispatch.c" "$B3/blake3_portable.c")
B3DEF=(-DBLAKE3_NO_SSE2 -DBLAKE3_NO_SSE41 -DBLAKE3_NO_AVX2 -DBLAKE3_NO_AVX512 -DBLAKE3_USE_NEON=0)
"${CC[@]}" "${B3DEF[@]}" -o "$O/test_anvbin" "$T/test_anvbin.c" \
  "$T/../src/anvbin.c" "${B3SRC[@]}"
# which build of a Mesa version wrote a template (Mesa as released, this project's patched driver): made-up binaries
# of every version and build, then the template as real drivers exported it (fixtures/*.hex, see fixtures/README.md)
"$O/test_anvbin" --builds
"$O/test_anvbin" -f "$T"/fixtures/*.hex
if [ -n "${TEMPLATES:-}" ] && ls "$TEMPLATES"/*.blob >/dev/null 2>&1; then
  "$O/test_anvbin" "$TEMPLATES"/*.blob
else
  echo "test_anvbin: skipped (TEMPLATES not set)"
fi
# exports of other versions (`probe export`: <name>.so shader objects, <name>.pb pipeline binaries), one folder per
# Mesa version: EXPORTS="26.3=<dir> 27.0=<dir>"
if [ -n "${EXPORTS:-}" ]; then
  for e in $EXPORTS; do
    "$O/test_anvbin" -v "Mesa ${e%%=*}." "${e#*=}"/*.so "${e#*=}"/*.pb
  done
else
  echo "test_anvbin: exports skipped (EXPORTS not set)"
fi
# the heap images, the bindless packer, the heap prologue, the driver binaries of every layout, the marker of failed
# kernels and the placeholder scan, on input the test makes itself: no IGC, kernel set, export or device needed, so
# this part also runs in CI. Under the address and undefined-behaviour sanitizers where the compiler has them and a
# program built with them runs: the test hands the code cut and out-of-range input. The sanitizers add false
# warnings (GCC's manual advises against -Werror with them), so warnings are no errors in that build: the test's
# own are checked in the line before it, the layer's sources in the tests above
SAN=("-fsanitize=address,undefined" -fno-sanitize-recover=undefined -Wno-error)
echo "int main(void) { return 0; }" | "${CC[@]}" "${SAN[@]}" -x c - -o "$O/san_probe" 2>/dev/null &&
  "$O/san_probe" || SAN=()
"${CC[@]}" -fsyntax-only "$T/test_synth.c"
"${CC[@]}" ${SAN[@]+"${SAN[@]}"} "${B3DEF[@]}" -o "$O/test_synth" "$T/test_synth.c" "$T/../src/cmk.c" \
  "$T/../src/prologue.c" "$T/../src/anvbin.c" "$T/../src/compile.c" "$T/../src/placeholder.c" "${B3SRC[@]}" -lpthread
"$O/test_synth" "$O"
# the map whose lookups take no lock (src/map.h, struct xlmap): against a model, then lookups on six threads while
# another thread adds and removes keys; with the sanitizers above, and with the thread sanitizer where it runs
"${CC[@]}" -o "$O/test_map" "$T/test_map.c" "$T/../src/map.c" -lpthread
"$O/test_map" 1
if [ ${#SAN[@]} -gt 0 ]; then
  "${CC[@]}" "${SAN[@]}" -o "$O/test_map_san" "$T/test_map.c" "$T/../src/map.c" -lpthread
  "$O/test_map_san" 1
fi
TSAN=(-fsanitize=thread -Wno-error)
if echo "int main(void) { return 0; }" | "${CC[@]}" "${TSAN[@]}" -x c - -o "$O/tsan_probe" 2>/dev/null &&
   "$O/tsan_probe"; then
  "${CC[@]}" "${TSAN[@]}" -o "$O/test_map_tsan" "$T/test_map.c" "$T/../src/map.c" -lpthread
  TSAN_OPTIONS=halt_on_error=1 "$O/test_map_tsan" 1
else
  echo "test_map: the thread sanitizer is not available here, skipped"
fi
