#!/usr/bin/env python3
"""make-release.py <version> [out dir]
Builds release/xess-xmx-linux-<version>.zip from the working tree: the binaries (igdext64.dll, the drivers
lib/mesa-<version>/libvulkan_intel.so, the default's name in lib/active, and lib/libvulkan_intel.so built from
icd/xmx-icd.c, which loads one of them),
lib/bundled/ (tools/build-deps.sh), the Vulkan layer for an unpatched driver (layer/), the scripts,
tools, patches and docs. Shell and Python scripts get the executable bit. A version ending in -debug is the debug
archive: the debug builds of igdext64.dll, dx11bridge/libxess_dx11.dll and the FSR DLLs, the layer with the developer
tools (layer/build.sh with XMX_LAYER_TOOLS=1) and tools/xell-probe.sh; any other version takes the release builds
(docs/dev/building.md, "Packaging a Release Archive").
Kernels are not included (they are compiled on the user's machine). Refuses to run if a binary is missing."""
import os, sys, zipfile

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
version = sys.argv[1]
outdir = sys.argv[2] if len(sys.argv) > 2 else os.path.join(root, "release")
name = "xess-xmx-linux-%s" % version
files = ["igdext64.dll", "ControlLib.dll", "ffxfg/amd_fidelityfx_framegeneration_dx12.dll", "ffxfg/amd_fidelityfx_upscaler_dx12.dll", "ffxfg/dxgi.dll",
         "ffxfg/LICENSE.FidelityFX-SDK.txt", "dx11bridge/libxess_dx11.dll", "vkwrap/vulkan-1.dll",
         "lib/libvulkan_intel.so", "install.sh", "uninstall.sh", "enable.sh", "disable.sh",
         "xmx-launch.sh", "xmx-stock.sh", "README.md", "LICENSE", "THIRD_PARTY.md"]
# what a user's install needs; developer tools (gen_placeholders.py, check_placeholders.py, build-deps.sh, split_patch.py,
# fsr-trace.py) stay in the repository, xell-probe.sh goes into the debug archive only (below)
tools = ["cm-compile.sh", "cmk_pack.py", "get-igc.sh", "get-xess.sh", "get-ffx.sh", "proton-hook.py", "fsr-fg.sh",
         "steam-libraries.sh", "session-check.sh", "rebuild-driver.sh", "switch-driver.sh"]
files += ["tools/" + t for t in tools]
for dp, dn, fn in os.walk(os.path.join(root, "patches")):
    dn.sort()
    files += [os.path.relpath(os.path.join(dp, p), root).replace(os.sep, "/") for p in sorted(fn) if p.endswith(".patch")]
# one driver per Mesa version in lib/mesa-<version>/; lib/active names the default (tools/switch-driver.sh), and
# lib/libvulkan_intel.so, the forwarding ICD (icd/xmx-icd.c), loads it
libdir = os.path.join(root, "lib")
drivers = ["lib/%s/libvulkan_intel.so" % d for d in sorted(os.listdir(libdir))
           if d.startswith("mesa-") and os.path.isfile(os.path.join(libdir, d, "libvulkan_intel.so"))]
if not drivers or not os.path.isfile(os.path.join(libdir, "active")):
    sys.exit("lib/mesa-<version>/libvulkan_intel.so and lib/active are needed")
active = "lib/mesa-%s/libvulkan_intel.so" % open(os.path.join(libdir, "active")).read().strip()
if active not in drivers:
    sys.exit("lib/active names no driver in lib/")
if b"xess-xmx: using the Mesa" not in open(os.path.join(libdir, "libvulkan_intel.so"), "rb").read():
    sys.exit("lib/libvulkan_intel.so must be the ICD built from icd/xmx-icd.c")
# the drivers that go with the layer: lib/mesa-perf-<version>/ (the performance series, patches/mesa-26.3-perf/: Xe3's
# session default) and lib/mesa-stock-<version>/ (unpatched: Xe2's default, and the way back from the series). An
# artifact copied into the wrong folder would change what a session runs without a word (and the layer's fixed shading
# rate is on by default for any driver in lib/, as they carry patches/mesa-26.3/0010), so every driver is checked: its
# driconf defaults compiled in, as the package's recipes build it (a system's driver reads drirc.d), the XMX patches'
# ANV_CM_KERNEL_DIR in the patched drivers only, the series' mark "xess-xmx-perf" in lib/mesa-perf-<version>/ only
perf = [d for d in drivers if d.startswith("lib/mesa-perf-")]
if not perf:
    sys.exit("lib/mesa-perf-<version>/libvulkan_intel.so is needed (CI artifact libvulkan_intel-perf-<version>)")
for d in drivers:
    so = open(os.path.join(root, d), "rb").read()
    unpatched = d.startswith(("lib/mesa-perf-", "lib/mesa-stock-"))
    if b"vkd3d|DXVK" not in so or b"/drirc.d" in so:
        sys.exit("%s: not a build of the package's recipes (no driconf defaults compiled in; CI artifacts "
                 "libvulkan_intel*)" % d)
    if (b"ANV_CM_KERNEL_DIR" in so) == unpatched:
        sys.exit("%s: %s" % (d, "a build with the XMX patches, which belongs in lib/mesa-<version>/" if unpatched else
                             "a build without the XMX patches (lib/mesa-stock-<version>/, lib/mesa-perf-<version>/)"))
    if (b"xess-xmx-perf" in so) != (d in perf):
        sys.exit("%s: %s" % (d, "not a build with patches/mesa-26.3-perf/" if d in perf else
                             "a build with patches/mesa-26.3-perf/, which belongs in lib/mesa-perf-<version>/"))
for d in perf:
    if d.replace("lib/mesa-perf-", "lib/mesa-stock-") not in drivers:
        sys.exit("%s needs the unpatched driver of the same version next to it (%s)"
                 % (d, d.replace("lib/mesa-perf-", "lib/mesa-stock-")))
if active.startswith(("lib/mesa-perf-", "lib/mesa-stock-")):
    sys.exit("lib/active must name a patched driver (the two others need the layer)")
# the DLLs in ffxfg/ carry AMD's file names; only this project's own builds (ffxfg/) may be packed, never AMD's files
for dll, mark in (("ffxfg/amd_fidelityfx_framegeneration_dx12.dll", b"ffx_xefg start"),
                  ("ffxfg/amd_fidelityfx_upscaler_dx12.dll", b"ffx_xess start"), ("ffxfg/dxgi.dll", b"dxgi_xefg.log")):
    p = os.path.join(root, dll)
    if os.path.isfile(p) and mark not in open(p, "rb").read():
        sys.exit("%s is not this project's build (ffxfg/build.bat)" % dll)
# dx11bridge/libxess_dx11.dll carries Intel's file name; only this project's build (dx11bridge/build.bat) may be packed
p = os.path.join(root, "dx11bridge/libxess_dx11.dll")
if os.path.isfile(p) and b"[xess-dx11]" not in open(p, "rb").read():
    sys.exit("dx11bridge/libxess_dx11.dll is not this project's build (dx11bridge/build.bat)")
p = os.path.join(root, "vkwrap/vulkan-1.dll")
if os.path.isfile(p) and b"xess-xmx vkwrap" not in open(p, "rb").read():
    sys.exit("vkwrap/vulkan-1.dll is not this project's build (vkwrap/build.bat)")
# igdext64.dll carries the file name of Intel's library, and Proton ships one of that name (install.sh replaces it in
# the prefixes); only this project's shim may be packed. Its trace file names it, in the release and the debug build
p = os.path.join(root, "igdext64.dll")
if os.path.isfile(p) and b"C:\\igdext_trace.log" not in open(p, "rb").read():
    sys.exit("igdext64.dll is not this project's build (CI artifact igdext64, shim/build.bat)")
# The debug archive (a version ending in -debug, docs/dev/building.md): the debug builds of the DLLs that have one, and
# the developer tools that need them. A debug build names developer switches that the release build leaves out (the
# name checked here), so neither archive can get the other's build.
debug = version.endswith("-debug")
if debug:
    files += ["tools/xell-probe.sh"]   # IGDEXT_XELL_PROBE: the debug build of igdext64.dll
for dll, mark, release_build, debug_build in (
        ("igdext64.dll", b"IGDEXT_XELL_PROBE", "CI artifact igdext64", "CI artifact igdext64-debug"),
        ("dx11bridge/libxess_dx11.dll", b"XESS_DX11_DUMP", "CI artifact ffx-xess", "CI artifact libxess_dx11-debug"),
        ("ffxfg/amd_fidelityfx_framegeneration_dx12.dll", b"FFX_XEFG_TRACE", "CI artifact ffx-xess", "FFXFG_DEBUG=1 ffxfg/build.bat"),
        ("ffxfg/amd_fidelityfx_upscaler_dx12.dll", b"FFX_XESS_JITTER", "CI artifact ffx-xess", "FFXFG_DEBUG=1 ffxfg/build.bat")):
    p = os.path.join(root, dll)
    if os.path.isfile(p) and (mark in open(p, "rb").read()) != debug:
        sys.exit("%s: the developer switches belong in the debug archive's build only (<version>-debug: %s; any other "
                 "version: %s)" % (dll, debug_build, release_build))
files += drivers + ["lib/active"]
# lib/bundled/: SPIRV-Tools for systems that lack it, with its license (tools/build-deps.sh)
bundled = ["lib/bundled/" + f for f in ("libSPIRV-Tools.so", "LICENSE.SPIRV-Tools", "SOURCES.txt")]
files += bundled
# layer/: VK_LAYER_XESS_xmx for an ANV without the XMX patches (perf mode, stock mode, xmx-stock.sh). The release is
# packed in a fresh clone, so
# libVkLayer_xess_xmx.so is the CI artifact "xmx-layer" (job "layer", layer/build.sh) copied into layer/, for the debug
# archive (<version>-debug) "xmx-layer-debug" (XMX_LAYER_TOOLS=1, the developer tools built in); the manifest
# is the repository's layer/VkLayer_xess_xmx.json (library_path ./libVkLayer_xess_xmx.so, next to it). At run time it
# needs tools/cm-compile.sh and the compiler bundle (igc/), which the package has anyway. BLAKE3 is compiled into it
# (its licences ship). layer/gpu-ids.txt: the GPUs the layer serves, which install.sh reads to choose the session's
# driver
layer = ["layer/libVkLayer_xess_xmx.so", "layer/VkLayer_xess_xmx.json", "layer/gpu-ids.txt",
         "layer/third_party/blake3/LICENSE_A2", "layer/third_party/blake3/LICENSE_CC0"]
so = os.path.join(root, layer[0])
if os.path.isfile(so):
    d = open(so, "rb").read()
    if not d.startswith(b"\x7fELF") or b"xmx_NegotiateLoaderLayerInterfaceVersion" not in d:
        sys.exit("layer/libVkLayer_xess_xmx.so is not the layer (layer/build.sh)")
    if (b"drawprof: recording" in d) != debug:
        sys.exit("layer/libVkLayer_xess_xmx.so: the developer tools belong in the debug archive's layer only "
                 "(<version>-debug: CI artifact xmx-layer-debug; any other version: xmx-layer)")
files += layer
for dp, dn, fn in os.walk(os.path.join(root, "docs")):   # docs/ and docs/dev/
    dn.sort()
    files += [os.path.relpath(os.path.join(dp, d), root).replace(os.sep, "/") for d in sorted(fn) if d.endswith(".md")]
# what the documents point to and what has to go with the binaries: the layer's page (docs/launch-options.md links to
# it); the licence and the third-party notice of dxvk-igdext, which igdext64.dll is built from; Mesa's licence
# statement and the MIT text it names, for the drivers in lib/mesa-*/ (patches/mesa-license/: docs/license.rst and
# licenses/MIT of the release tarballs, the same in 26.1.2 and 26.3.2)
# patches/mesa-26.3-perf/README.md: what each patch of the performance series does and the switch that turns it off
# (docs/drivers.md links to it)
files += ["layer/README.md", "shim/LICENSE.md", "shim/dxvk-igdext_third-party-programs.md",
          "patches/mesa-license/license.rst", "patches/mesa-license/licenses/MIT", "patches/mesa-26.3-perf/README.md"]
missing = [f for f in files if not os.path.isfile(os.path.join(root, f))]
if missing:
    sys.exit("missing: " + ", ".join(missing))
os.makedirs(outdir, exist_ok=True)
out = os.path.join(outdir, name + ".zip")
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
    # (install.sh creates kernels/, the folder ANV_CM_KERNEL_DIR names, itself)
    for f in files:
        zi = zipfile.ZipInfo("%s/%s" % (name, f))
        zi.compress_type = zipfile.ZIP_DEFLATED
        zi.create_system = 3              # Unix: unzip applies the permission bits only then
        zi.external_attr = (0o100755 if f.endswith((".sh", ".py")) else 0o100644) << 16
        with open(os.path.join(root, f), "rb") as fh:
            z.writestr(zi, fh.read())
print(out, os.path.getsize(out), "bytes,", len(files), "files")
