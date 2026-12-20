# Building from Source

The release archive contains prebuilt Windows and Linux binaries compiled from this repository. Intel C-for-Metal (CM, Intel's GPU kernel language) kernels are not in the repository or the release archive; the driver or layer compiles them on the user's machine at runtime from the SPIR-V inside each game's XeSS libraries (see [how-it-works.md](how-it-works.md)).

GitHub Actions (`.github/workflows/build.yml`) builds every binary on every push and pull request (one that only touches `docs/` or Markdown files runs nothing) and keeps them as workflow artifacts (the drivers for 30 days, each with a build record of its own, `build-record-<name>`: Meson's resolved options and log and the container's package versions). To build a release archive, download the artifacts for the release commit and run `tools/make-release.py`.

## Repository Layout

```text
install.sh, uninstall.sh      system-wide install / removal
enable.sh, disable.sh         per-prefix install / removal; xmx-launch.sh: Steam launch wrapper
patches/                      Mesa 26.1.2 ANV: 0001 kernel injection and run-time compilation, 0002 debug tools,
                              0003 Large GRF (Xe-HPG, Xe2), 0005 sampler descriptor tables (FSR 4 on XMX);
                              patches/mesa-26.3/: the same for Mesa 26.3, plus what the unpatched driver carries
                              too: 0006 and 0008, Jay crash fixes (cooperative matrix and dot product shaders), 0007,
                              an upstream Jay fix for a GPU hang, 0009, five RE Engine games left on Jay, and 0010,
                              a Jay fix for a GPU hang (threads without a render target write end with SENDC);
                              patches/mesa-license/: Mesa's license statement and
                              MIT text, which the release archive carries for the drivers; patches/mesa-26.3-perf/:
                              this project's performance series for Mesa 26.3.2, Xe3's session driver (its README.md)
layer/, xmx-stock.sh          VK_LAYER_XESS_xmx: the XMX kernels on an ANV without the XMX patches (the session default on Xe3,
                              with the performance series, and on Xe2; xmx-stock.sh: the system's own, per game) and XeSS's
                              Vulkan path (Xe3: every driver of the package; Xe2: the drivers without the XMX patches)
shim/                         igdext64.dll source: dxvk-igdext plus this project's code in src/dll/
shim/test/                    the shim's stand-alone tests: vkd3d-proton's swap chain under XeSS-FG (src/dll/FgLatency.h)
                              and the low latency's wait against a simulated game (src/dll/AutoPace.h)
common/lowlat_check.h         the check of the low latency's wait, shared by the shim and the frame generation DLL
common/unread_env.h           the log line that names a set variable of a DLL's prefix the DLL does not read (shim, D3D11 bridge)
controllib/                   ControlLib.dll source: the frame generation override (XESS_FG)
ffxfg/                        source of amd_fidelityfx_upscaler_dx12.dll (FSR upscaling on XeSS SR),
                              amd_fidelityfx_framegeneration_dx12.dll (FSR frame generation on XeSS-FG) and
                              dxgi.dll (XeSS-FG for a game without FSR frame generation, FSR_FG=inject, and
                              for any DX12 game from optical flow, OFLOW_FG=1); ffx_common.h: the log and settings
                              code of the first two; ffx_xefg.h: what the frame generation DLL's source files
                              (ffx_xefg*.cpp) share, and which file holds what; get-headers.sh fetches the AMD /
                              Intel headers they are built against, build-ffxsdk.bat the FidelityFX SDK 1.1.4
                              optical flow libraries
dx11bridge/                   libxess_dx11.dll source: XeSS for D3D11 games on the D3D12 XeSS
vkwrap/                       vulkan-1.dll source: XeSS's Intel Vulkan interfaces for Vulkan games
icd/xmx-icd.c                 lib/libvulkan_intel.so: loads the driver that MESA names, or the default
tools/cm-compile.sh           run-time compiler helper called by the driver and the layer
tools/get-igc.sh              fetches IGC 2.10.10 + ocloc 25.18 into igc/
tools/get-xess.sh             fetches Intel's XeSS SDK libraries into xess/ (XESS=auto, XESS=latest)
tools/get-ffx.sh              fetches AMD's FidelityFX loader and providers into ffx/ (FSR / FSR_FG with FSR 3.1.0-3.1.3)
tools/proton-hook.py          the launch options (XESS, XESS_LL, XESS_ASYNC, XESS_LATENCY_FRAMES, XESS_HEAP, XESS_LOG, FSR,
                              FSR_FG, OFLOW_FG, ...) and, in every game, VKD3D_DISABLE_EXTENSIONS and ANV_QUEUE_OVERRIDE, run by
                              Proton through user_settings.py (tools/tests/hook-sandbox.py tests it)
tools/fsr-fg.sh               FSR on XeSS for one game, for Protons without the hook
tools/steam-libraries.sh      every Steam library (libraryfolders.vdf), for the scripts
tools/rebuild-driver.sh       rebuilds a patched driver against the system's libraries (the Mesa version given, else the system's)
tools/switch-driver.sh        sets the default among the package's patched drivers (lib/active; per game: MESA)
tools/session-check.sh        the driver check run before each session
tools/cmk_pack.py             zebin -> .cmk packer (the driver has a C port; cm-compile.sh uses this one for older drivers)
tools/xell-probe.sh           XeLL driver-mode probe, in the debug archive only (debugging.md)
tools/fsr-trace.py            reads the frame time line a debug build of the frame generation DLL writes (FFX_XEFG_TRACE=1)
tools/gen_placeholders.py     placeholder templates for run-time kernels; tools/check_placeholders.py consistency check
tools/split_patch.py          writes patches 0001 / 0002 from the marked source tree
tools/build-deps.sh           builds the bundled SPIRV-Tools (lib/bundled/)
tools/make-release.py         builds the release archive and the debug archive (the developer scripts stay out of both)
tools/tests/install-sandbox.sh  test: the install scripts in a sandbox (CI job install-scripts)
tools/tests/release-sandbox.py  test: make-release.py on a made-up tree (CI job install-scripts)
docs/                         user guides (install, drivers, games, frame generation, launch options, performance, troubleshooting)
docs/dev/                     developer documents (how it works, building, debugging, the descriptor heap design)
.clang-format                 in each source directory: how its code is written, for clang-format ("Code Style" below)
.github/workflows/build.yml   CI: builds the shim, ControlLib.dll, the FSR DLLs, the D3D11/Vulkan DLLs, the ICD,
                              both patched drivers, the unpatched driver, the one with the performance series, the bundled
                              SPIRV-Tools (lib/bundled) and the layer (and compiles the layer's three device tests), runs the
                              shim's and the layer's unit tests, checks the scripts and runs the install scripts, the Proton
                              hook and the release script in sandboxes
```

The release archive holds the binaries (`igdext64.dll`, `ControlLib.dll`, the three DLLs in `ffxfg/`, `dx11bridge/libxess_dx11.dll`, `vkwrap/vulkan-1.dll`, the patched drivers in `lib/mesa-<version>/`, the unpatched driver in `lib/mesa-stock-26.3.2/`, the driver with the performance series in `lib/mesa-perf-26.3.2/`, the ICD `lib/libvulkan_intel.so`, `lib/bundled/`, and the layer `layer/libVkLayer_xess_xmx.so` with `layer/VkLayer_xess_xmx.json`) and the scripts. It contains no Intel kernels; they are compiled on the user's machine from the SPIR-V inside the game's XeSS libraries.

| Artifact / Binary | Source Directory | Toolchain | Purpose |
|---|---|---|---|
| `igdext64.dll` | `shim/` | Windows, MSVC (Visual Studio 2022 Build Tools), CMake + Ninja | D3D12 Intel extension shim (`_INTC_D3D12_*`) and XeLL / XeFG hooks |
| `ControlLib.dll` | `controllib/` | Windows, MSVC (`cl`) | Intel Graphics Control Library stand-in for `XESS_FG` multiplier overrides |
| `amd_fidelityfx_upscaler_dx12.dll` | `ffxfg/` | Windows, MSVC (`cl`) | FSR 3.1+ upscaling translated to XeSS super resolution |
| `amd_fidelityfx_framegeneration_dx12.dll` | `ffxfg/` | Windows, MSVC (`cl`, `dxc`), CMake | FSR 3.1+ frame generation and `OFLOW_FG=1` optical flow on XeSS-FG |
| `dxgi.dll` | `ffxfg/` | Windows, MSVC (`cl`) | DXGI factory wrapper for `FSR_FG=inject` and `OFLOW_FG=1` |
| `libxess_dx11.dll` | `dx11bridge/` | Windows, MSVC (`cl`, `fxc`, `rc`) | XeSS D3D11 API bridge running on D3D12 XeSS |
| `vulkan-1.dll` | `vkwrap/` | Windows, MSVC (`cl`, `ml64`), Python 3 | Vulkan loader wrapper providing Intel private interfaces for Vulkan XeSS |
| `lib/libvulkan_intel.so` | `icd/xmx-icd.c` | Linux, `gcc` | Forwarding Vulkan ICD (installable client driver) that loads the selected Mesa driver |
| `lib/mesa-<ver>/libvulkan_intel.so` | `patches/` + Mesa tarball | Linux (Arch container), `meson` + `ninja` | Patched (`26.1.2`, `26.3.2`), unpatched (`stock-26.3.2`), and with the performance series (`perf-26.3.2`: `patches/mesa-26.3/0006` to `0010` and the series `patches/mesa-26.3-perf/0001` to `0026`) Mesa ANV drivers |
| `lib/bundled/*` | `tools/build-deps.sh` | Linux (Debian 12 container), CMake | Bundled `libSPIRV-Tools.so` (glibc >= 2.36) for systems that lack it |
| `layer/libVkLayer_xess_xmx.so` | `layer/` | Linux, `gcc`, `glslangValidator`, Python 3 | `VK_LAYER_XESS_xmx` Vulkan layer for ANV without the XMX patches (perf and stock mode, `xmx-stock.sh`) and Vulkan XeSS |

---

## Building Windows Components

All Windows DLLs build with the Visual Studio 2022 Build Tools (Desktop development with C++ workload, including the Windows 10/11 SDK for `fxc.exe`, `dxc.exe`, and `rc.exe`). Every DLL links statically against the MSVC runtime (`/MT` or `MultiThreaded`) so it does not depend on the Visual C++ redistributable inside a game's Proton prefix.

### 1. The D3D12 Shim (`igdext64.dll`) and `ControlLib.dll`

Build `igdext64.dll` using the batch script on Windows:

```bat
shim\build.bat
```

Or run CMake and Ninja from any shell with the MSVC x64 environment loaded:

```bat
cmake -S shim -B shim/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build shim/build
```

This writes `shim/build/igdext64.dll`. The DLL links against the static MSVC runtime and imports only `kernel32` and `advapi32`. A dynamically linked build crashed in `DllMain` in a prefix with an older `msvcp140.dll` (Resident Evil 4), causing XeSS to fall back to DP4a (dot-product instructions). `shim/toolchain-mingw64.cmake` is kept from upstream `dxvk-igdext` for MinGW cross-compilation, but is not used for releases.

The debug archive's `igdext64.dll` is the same source built with `IGDEXT_DEBUG`. It also reads the developer switches of [debugging.md](debugging.md#igdext_debug-build-only-switches-the-debug-packages-igdext64dll): the XeLL driver-mode probe (`IGDEXT_XELL_PROBE`, `IGDEXT_XELL_TELEMETRY`, `IGDEXT_FAMILY`), the capability overrides (`IGDEXT_OPTIONS1`, `IGDEXT_OPTIONS2`, `IGDEXT_OPTIONS2_FG`, `IGDEXT_GTGEN`, `IGDEXT_GTNAME`, `IGDEXT_EUS`, `IGDEXT_SKIP_SELFTEST`), and, with `IGDEXT_TRACE=1`, dumps the kernels to `C:\igdext_dump`. The regular build leaves that code out and does not hold the names of those switches; its trace names any `IGDEXT_*` variable that is set but that it does not read. Both builds export the same functions. `set IGDEXT_DEBUG=1` before `shim\build.bat` builds `shim\build-debug\igdext64.dll`, as does:

```bat
cmake -S shim -B shim/build-debug -G Ninja -DCMAKE_BUILD_TYPE=Release -DIGDEXT_DEBUG=ON
cmake --build shim/build-debug
```

#### The Shim's Stand-Alone Tests (`shim/test/`)

```bat
shim\test\build.bat
```

This builds and runs two console programs that need no GPU and no game; a failed check ends the script with exit code 1. CI runs them in the job `shim`.

* `fglat_test.exe` tests `shim/src/dll/FgLatency.h`, the images and the frame latency of vkd3d-proton's swap chain under XeSS frame generation: the numbers, the two switches and what they mean while they are not set (for every value `fglat::kAutomatic` can have), who decides in every combination, the log's lines, and the two environment variables at an initialization call (nested, from four threads at once), read back by copies of vkd3d-proton's own reads.
* `pace_test.exe` runs the low latency's wait (`shim/src/dll/AutoPace.h`) and its check (`common/lowlat_check.h`) against a simulated game. It carries the wait's arithmetic as it was before `AutoPace.h` (copied from `XellHook.cpp`) and checks that the header gives the same wait for every frame and the same log lines where nothing starts a frame early; then the cases the header is for: a wait that costs frame time, a margin, the ceiling of the cuts, a scene that gets heavier. Its output is in `shim/test/build/pace_test.txt`.

`pace_test.cpp` has nothing of Windows in it and builds on Linux too (`g++ -std=c++17 -O2 shim/test/pace_test.cpp -o pace_test`). To compare two versions of `common/lowlat_check.h`, build it with `-DPACE_TEST_BEFORE -I<folder of the header>` for each: that program runs only that older arithmetic against that header and prints every wait, and the two outputs have to be the same file as long as the check's new members keep their defaults.

#### Regenerating and Checking the DXBC Placeholder Templates

The two DXBC (DirectX Bytecode) compute shader templates in `shim/src/dll/placeholders.inc` (`kPlaceholderKernel` with `numthreads(1, 1, 23)` and `kPlaceholderCanary` with `numthreads(1, 1, 19)`) are generated using `fxc.exe` from the Windows SDK rather than written by hand. Under WSL, pass the path to the Windows `fxc.exe` as the second argument (paths are converted with `wslpath`):

```bash
python tools/gen_placeholders.py shim/src/dll/placeholders.inc                     # kernel and self-test templates
python tools/check_placeholders.py patches/0001-anv-cm-kernel-injection.patch      # verify they match the driver
python tools/check_placeholders.py patches/mesa-26.3/0001-anv-cm-kernel-injection.patch
```

`tools/check_placeholders.py` checks that the template shapes, magic value (`0x584d5843`), self-test canary constants (`0x00414e43` and `0x7fa15952`), byte offsets (`kPlaceholderKernelHashAt` and `kPlaceholderCanaryHashAt`), and custom DXBC MD5 checksums (`shim/src/dll/DxbcChecksum.h`) match the driver patches. It also checks the copies of those constants that the layer and `vulkan-1.dll` keep in their own sources, `layer/src/placeholder.h` and `vkwrap/vkwrap.c` (the magic value, the two work-group sizes, the self-test values and, for the layer, the older shim's self-test size), and that `vkwrap.c` has the layer's set number for XeSS's descriptor push (`XMX_VK_PUSH_SET` in `layer/src/layer.c`).

#### Building `ControlLib.dll`

Build `ControlLib.dll` (`controllib/ControlLib.c`, the stand-in for Intel's Control Library that `XESS_FG` needs):

```bat
controllib\build.bat
```

This runs `cl /nologo /O2 /W3 /MT /LD ControlLib.c /Fobuild\ /Fe:build\ControlLib.dll /link dxgi.lib dxguid.lib` and outputs `controllib/build/ControlLib.dll`.

### 2. The FSR DLLs (`ffxfg/amd_fidelityfx_upscaler_dx12.dll`, `ffxfg/amd_fidelityfx_framegeneration_dx12.dll`, `ffxfg/dxgi.dll`)

Building the DLLs in `ffxfg/` ([../frame-generation.md](../frame-generation.md)) requires two prerequisites that are not tracked in git:

1. **Public headers (`ffxfg/inc/`):** Run `ffxfg/get-headers.sh` in a Bash shell (requires `curl` and `sha256sum`). It downloads headers from AMD FidelityFX SDK `v2.4.0` (FSR headers) and Intel XeSS SDK (commit `de0fb9c1c510661c571164e1418ceca8101dab69`, the commit after `v3.0.2` that put the XeLL headers under the MIT license) into `ffxfg/inc/` and checks each file by SHA-256:

   ```bash
   bash ffxfg/get-headers.sh
   ```

2. **FidelityFX SDK 1.1.4 optical flow static libraries (`ffxfg/ffxsdk/`):** `ffxfg/build-ffxsdk.bat` clones `GPUOpen-LibrariesAndSDKs/FidelityFX-SDK` at tag `v1.1.4`, checks that `HEAD` matches commit `c6efa6bf7f2027b3ec94f28578bb5965eabb9e55`, and builds `ffx_opticalflow_x64.lib` and `ffx_backend_dx12_x64.lib` with static MSVC runtime (`MultiThreaded`). `ffxfg/build.bat` runs `build-ffxsdk.bat` automatically if the `.lib` files are missing.

Then, on Windows with the Visual Studio 2022 Build Tools:

```bat
ffxfg\build.bat
```

`ffxfg\build.bat` compiles `oflow_expand.hlsl` and `oflow_down.hlsl` to headers (`oflow_expand_cs.h`, `oflow_down_cs.h`) using `dxc -T cs_6_0`, compiles `ffx_oflow.cpp` and the `ffx_xefg*.cpp` files (`ffx_xefg.h` says what each one holds; a build with `FFXFG_DEBUG=1` adds `ffx_trace.cpp`) into `ffxfg\build\amd_fidelityfx_framegeneration_dx12.dll`, compiles `ffx_xess.cpp` into `ffxfg\build\amd_fidelityfx_upscaler_dx12.dll`, and compiles `dxgi_xefg.cpp` into `ffxfg\build\dxgi.dll`. The package keeps them in `ffxfg/`.

To include the debug switches (`FFX_XEFG_CAMERA`, `FFX_XEFG_JITTER`, `FFX_XEFG_RENDERTIME`, `FFX_XEFG_RENDERSCALE`, `FFX_XEFG_DUMP`, `FFX_XEFG_ORDER`, `FFX_XEFG_TRACE` with `FFX_XEFG_TRACE_SUBS` and `FFX_XEFG_TRACE_STACKS` (`FFX_XEFG_TRACE_STACK_AT`, `FFX_XEFG_TRACE_STACK_TID`), `FFX_XESS_JITTER`, and the measuring aids `FFX_XEFG_SLEEP`, `FFX_XEFG_OWNWAIT`, `FFX_XEFG_PACE`, `FFX_XEFG_AB` / `FFX_XEFG_AB_OLD`, `FFX_XEFG_HOLD`, `FFX_XEFG_LATTARGET`, `FFX_XEFG_LATQUEUE`, `FFX_XEFG_VALIDITY`, `FFX_XEFG_MVNDC`, `FFX_XEFG_HDR10_AB`; see [debugging.md](debugging.md)), set `FFXFG_DEBUG=1` in the environment before running `build.bat`:

```bat
set FFXFG_DEBUG=1
ffxfg\build.bat
```

### 3. XeSS for D3D11 (`dx11bridge/libxess_dx11.dll`) and Vulkan (`vkwrap/vulkan-1.dll`)

`libxess_dx11.dll` needs the XeSS headers fetched by `bash ffxfg/get-headers.sh` ([../games.md](../games.md#xess-in-a-d3d11-game)); `vulkan-1.dll` needs none of them (its test program does). On Windows with the same Build Tools (and Python for `gen.py`, which writes 259 forwarding stubs in `stubs.asm`, `names.h`, and `vulkan-1.def` from the 262 exports in `vkwrap/exports.txt`, the export list of Proton's `vulkan-1.dll`, while `vkwrap.c` implements `vkGetInstanceProcAddr`, `vkGetDeviceProcAddr`, and `vkCreateDevice` itself):

```bat
bash ffxfg/get-headers.sh
rem -> dx11bridge\build\libxess_dx11.dll
dx11bridge\build.bat
mkdir vkwrap\build
python vkwrap\gen.py vkwrap\exports.txt vkwrap\build
rem -> vkwrap\build\vulkan-1.dll
vkwrap\build.bat
```

* `dx11bridge\build.bat` compiles `depth_copy.hlsl` with `fxc /T cs_5_0` into `build\depth_copy_cs.h`, compiles `version.rc` (FileVersion `2.0.2.68`, so DXVK does not hide the Intel GPU), and links `xess_dx11.cpp` into `dx11bridge\build\libxess_dx11.dll`. With `DX11BRIDGE_DEBUG=1` set, it builds the debug archive's `libxess_dx11.dll` into `dx11bridge\build-debug\` instead: compiled with `DX11BRIDGE_DEBUG`, it also reads `XESS_DX11_DUMP` ([debugging.md](debugging.md)). The regular build leaves the dump out, and with `XESS_DX11_TRACE=1` it names any other `XESS_DX11_*` variable that is set as not read.
* `vkwrap\build.bat` assembles `build\stubs.asm` with `ml64` and compiles `vkwrap.c` into `vkwrap\build\vulkan-1.dll`.

The package keeps these DLLs in `dx11bridge/` and `vkwrap/`.

#### Building the D3D11 and Vulkan Tests

Build the test programs on Windows with the same Build Tools:

```bat
dx11bridge\test\build.bat
set VULKAN_HEADERS=C:\path\to\Vulkan-Headers
vkwrap\test\build.bat
```

* `dx11bridge\test\build.bat` builds `sharetest.exe` (a texture and a fence shared by a D3D11 and a D3D12 device) and `bridgetest.exe` (the D3D11 bridge with `D24_UNORM_S8_UINT` depth, checking output color and preserved D3D11 compute state).
* `vkwrap\test\build.bat` (with `VULKAN_HEADERS` set to a Khronos `Vulkan-Headers` checkout) builds `vktest.exe` (XeSS's Vulkan path through `vulkan-1.dll` and `VK_LAYER_XESS_xmx`, checking output color).

Run each `.exe` under Proton with the corresponding DLL (`libxess_dx11.dll` or `vulkan-1.dll`, plus `libxess.dll`) next to it. Each test writes `<name>.txt` (`sharetest.txt`, `bridgetest.txt`, `vktest.txt`) next to itself.

---

## Building the Vulkan Layer (`layer/libVkLayer_xess_xmx.so`)

Build the layer on Linux with `gcc`, `glslangValidator` (`glslang-tools`), and `python3` against Khronos `Vulkan-Headers` 1.4.350 (CI pins tag `vulkan-sdk-1.4.350.1`, commit `8864cdc896bbc2a9b6eb36b3218fc9ef57908d77`, because a distribution's system headers may lack `VK_KHR_pipeline_binary` or `VK_EXT_descriptor_heap`):

```bash
VULKAN_HEADERS=<Vulkan-Headers checkout> layer/build.sh out   # -> out/libVkLayer_xess_xmx.so, out/VkLayer_xess_xmx.json
XMX_LAYER_TOOLS=1 VULKAN_HEADERS=<Vulkan-Headers checkout> layer/build.sh out-debug   # the debug archive's layer
VULKAN_HEADERS=<Vulkan-Headers checkout> layer/tests/build.sh   # unit tests
```

If you omit the output directory argument (`layer/build.sh`), it defaults to `layer/out`. `layer/build.sh` generates `gpu_ids.inc` from `layer/gpu-ids.txt` (`layer/tools/gen_gpu_ids.sh`; the GPUs the layer serves, the list `install.sh` reads as well), compiles `layer/src/template.comp`, `layer/src/template_heap.comp` and `layer/src/fill.comp` (the shader of `XMX_LAYER_FILL`) into SPIR-V C arrays (`template_spv.h`, `template_heap_spv.h`, `fill_spv.h`), generates `submit_cmds.inc` from the Vulkan headers it is given (`layer/tools/gen_submit_cmds.py`: a pass-through function for every `vkCmd*` command, for `XMX_LAYER_SUBMIT_BARRIER`; the script stops the build if the headers have a command that takes a command buffer first without being named `vkCmd*`), compiles the layer sources with the portable BLAKE3 implementation in `layer/third_party/blake3/`, and copies `layer/VkLayer_xess_xmx.json`. With `XMX_LAYER_TOOLS=1` it also builds in the developer tools (`XMX_LAYER_PROF`, `XMX_LAYER_FORCE_GRF`, `XMX_LAYER_DRAWPROF`, `XMX_LAYER_MEMSTATS`, `XMX_LAYER_HEAP_LOG` and `XMX_LAYER_HEAP_DUMP`: `layer/src/prof.c`, `drawprof.c`, `memstats.c`, `heaplog.c`; [debugging.md](debugging.md#3-gpu-profiling-with-the-vulkan-layer)). Without it, those files are not compiled, their functions are constant stubs (`layer/src/tools.h`), and the layer ignores their variables and logs one line when one of them is set. CI builds both: the artifact `xmx-layer` without the tools and `xmx-layer-debug` with them. For a release archive, copy `xmx-layer`'s `libVkLayer_xess_xmx.so` into `layer/` alongside the repository's `layer/VkLayer_xess_xmx.json`; the debug archive takes `xmx-layer-debug`'s ([Packaging a Release Archive](#packaging-a-release-archive-toolsmake-releasepy)).

### Layer Unit Tests and Probing a New Mesa Version

`layer/tests/build.sh` compiles and runs unit tests for SPIR-V placeholder detection (`test_placeholder`), the fixed fragment shading rate of `XMX_LAYER_FSR` (`test_fsr`: the switch's values and what it means unset for vkd3d-proton and for other engines, the drivers it acts on unset (`driverInfo` strings, and the package's drivers told by their folders in made-up packages), the rule for a rate that is certain to be 1x1 against every combination, the copy of pipeline create infos, and the command buffer state on random command sequences against a model of the driver; it includes the Vulkan headers, so give the script `VULKAN_HEADERS` like `layer/build.sh` where the system's are too old), the buffer fills of `XMX_LAYER_FILL` (`test_fill`: which fills become a dispatch of how many groups against the command's rules, the fill shader's index arithmetic for every word count up to 20000, and the shader's SPIR-V against the constants the layer uses), the pacing of `XMX_LAYER_PACE` (`test_pace`: against a model of a driver and of an application that presents as vkd3d-proton does, in real time for 17 s, it checks that presents at even intervals stay on the caller's thread, that frame generation's move to the layer's thread in their order and go out apart, each with the present ids, present fence, present mode and present timing it came with, and that they pass through again afterwards; `test_pace_rule`: the rule that turns it on and off, fed with made-up ready times, comes on at its 8th check and stops flapping where pacing evens the images out), the barrier command buffer of `XMX_LAYER_SUBMIT_BARRIER` (`test_submit`: the switch, the Mesa and kernel versions the mode is for, the kernel driver read from a sysfs tree of the test's own, the barrier's shape against every single-bit change of its masks, and which command buffers of a call are left out against the rule written a second time, for every call of up to four submit infos with up to three command buffers each), the C zebin-to-`CMK2`/`CML1` packer against `tools/cmk_pack.py` (`test_cmk`), `-noLoadPayload` compilation via `tools/cm-compile.sh` (`test_compile`, once as an Xe3 and once as an Xe2 device with `TEST_GEN=xe2`, where every kernel must come out at 128 GRF; `test_compile gen`, which needs no IGC: a change of the script's comments keeps the generation in the cache file names, a change of its code does not), a compile script that hangs (`test_compile_timeout`: killed after `ANV_CM_COMPILE_TIMEOUT`, the kernel marked failed), the compile jobs (`test_compile_parallel`: at most `XMX_LAYER_COMPILE_JOBS` at a time, the same cache files with 1 and with 8 jobs), the C prologue tables of both platforms against the IGA assembler (`test_prologue`), a compile of the whole `KSET` folder as the layer does it on a B580 (`CM_MAX_GRF=128`, each kernel at 128 GRF without scratch, then its Xe2 prologue against the assembler; `XE2_SET=0` skips it), the bindless builds of vkd3d-proton's `VK_EXT_descriptor_heap` mode (`test_heap`: every `KSET` kernel compiled with `CM_BINDLESS=1` for Panther Lake, Battlemage and Lunar Lake, packed into its `CMLB` image with the same surface arguments in the same order as the stateful build, and its heap prologue against the assembler, `heap_check.py`; `HEAP_SET=0` skips it), ANV binary serialization round-tripping (`test_anvbin`: 26.1.2 shader objects from `TEMPLATES`, and the `probe export` output of other versions from `EXPORTS`, one folder per version, e.g. `EXPORTS="26.3=/tmp/exp263 27.0=/tmp/expmain"`), and which build of a Mesa version wrote a template (`test_anvbin --builds`: made-up binaries of every version and of each of its builds, Mesa as released, this project's patched driver and a build with the performance series, each of which only its own layout may take; `test_anvbin -f`: the template as real drivers of the three builds exported it, `layer/tests/fixtures/`, whose README says how to make one). `test_synth` needs none of these inputs. On input it makes itself (a `CMLB` image, a small bindless zebin, a driver binary written from scratch in every layout of `layouts.h`, marker files, SPIR-V modules cut short) it checks the `CMLB` parser and the heap prologue against out-of-range header fields and at the last values they accept, the bindless packer and what it refuses, for each layout that a binary parses back and is written back identically, that every truncation is refused and that the classic and the heap kernel binary carry the kernel's fields, how `compile_failed.txt` is set aside and put back when it lists only kernels of the descriptor heap mode, and that the placeholder scan reads nothing past a module; it is built with the address and undefined-behaviour sanitizers where the compiler has them. `test_map` runs the map whose lookups take no lock (`struct xlmap`, `layer/src/map.h`) against a model and on six threads while another adds and removes keys, also under those sanitizers and the thread sanitizer. Tests that need the compiler bundle (`XMX_IGC_DIR` for `ocloc`, `IGC` for the assembler in it), offline kernel sets (`CMK_SET`, `KSET`), or exported template blobs (`TEMPLATES`, `EXPORTS`) are skipped automatically when those are absent; CI runs all the others, `test_synth` included.Tests that need the compiler bundle (`XMX_IGC_DIR` for `ocloc`, `IGC` for the assembler in it), offline kernel sets (`CMK_SET`, `KSET`), or exported template blobs (`TEMPLATES`, `EXPORTS`) are skipped automatically when those are absent; CI runs all the others, `test_synth` included.

`layer/tests/build-fsrtest.sh <out dir>` builds `fsrtest` (`layer/tests/fsrtest.c`, with `VULKAN_HEADERS` as above), the device test of `XMX_LAYER_FSR`. It is not run by `build.sh` or CI, because it needs a GPU with `VK_KHR_fragment_shading_rate`: it draws full-screen passes at 1x1, 2x2 and other rates (also with primitive rates, a rate attachment, a pipeline with a static rate in between, and a secondary command buffer), counts the fragment shader invocations of each, and exits with 0 if every count is the expected one. Run it without the layer, with `XMX_LAYER_FSR=app` and with `XMX_LAYER_FSR=fixed`; the three tables have to be the same ([how-it-works.md](how-it-works.md#fixed-fragment-shading-rate-xmx_layer_fsr)). `FSRTEST_DRYRUN=1` only records the commands, for a driver that cannot execute them (the no-op DRM shim).

`layer/tests/build-filltest.sh <out dir>` builds `filltest` (`layer/tests/filltest.c`, with `VULKAN_HEADERS` as above), the device test and benchmark of `XMX_LAYER_FILL` ([how-it-works.md](how-it-works.md#buffer-fills-as-compute-dispatches-xmx_layer_fill)). It is not run by `build.sh` or CI either, because it needs a Vulkan driver: any one with `bufferDeviceAddress` for the test (lavapipe will do; there the layer needs `XMX_LAYER_FILL_ANY_DRIVER=1`, a switch for this test only, because the mode is otherwise for ANV alone), an Intel GPU for the numbers. Run with the layer enabled, `filltest` runs its cases twice, with `XMX_LAYER_FILL=off` and with `cs`, compares the two tables (the bytes of every buffer, what the dispatches and draws around a fill computed), reads in the layer's log (`FILLTEST_OUT=<folder>`, default the current one) that the layer replaced exactly the fills its rules allow, and ends with `RESULT filltest PASS|FAIL cases=<n> differences=<n> layer=<absent|off|refused|cs> fills=<n> replaced=<n> expected=<n>` (exit 0 on `PASS`). Without the layer the two tables are the driver's (`layer=absent`); the cases named `model: ...` record by hand what the layer records for a fill, so they tell whether the driver does what the layer relies on. `filltest bench` prints the GPU time and the wall time one fill adds to a batch, for the driver's fill and the layer's (`RESULT fillcmp <scenario> fill_<bytes> driver_us=<us> cs_us=<us> ...`, medians of `FILLTEST_RUNS`, default 40; scenarios: between small compute dispatches with vkd3d-proton's barriers, and between render passes). `filltest frames` records frames with presents, for the command profile of the debug layer. `FILLTEST_ONLY=<groups>` picks groups of cases, `FILLTEST_DEVICE=<n>` the physical device, `FILLTEST_ENGINE=<name>` the Vulkan engine name the test gives (none by default; as `vkd3d`, `filltest cases` without `XMX_LAYER_FILL` shows the mode's default for vkd3d-proton), and `FILLTEST_RECORD_ONLY=1` only records and submits, for a driver that cannot execute (the no-op DRM shim).

`layer/tests/build-submittest.sh <out dir>` builds `submittest` (`layer/tests/submittest.c`, with `VULKAN_HEADERS` as above), the device test of `XMX_LAYER_SUBMIT_BARRIER` ([how-it-works.md](how-it-works.md#vkd3d-protons-barrier-command-buffer-xmx_layer_submit_barrier)). It is not run by `build.sh` or CI either, because it needs a Vulkan 1.3 driver: lavapipe will do for the test (there the layer needs `XMX_LAYER_SUBMIT_BARRIER_ANY_DRIVER=1`, a switch for this test only, because the mode is otherwise for ANV on the xe kernel driver alone), an Intel GPU on xe for what the mode is about. Run with the layer enabled, `submittest` runs its cases in child processes with `XMX_LAYER_SUBMIT_BARRIER=keep`, with `drop`, and some of them with `drop` under an engine name that is not `vkd3d`; it compares the tables of the first two (every command buffer of a submission ran, in order, and the host and the next submission read what it wrote), reads in the layer's log (`SUBMITTEST_OUT=<folder>`, default the current one) that the layer took exactly the command buffers for barrier command buffers, and left out exactly the submitted ones, that the rules allow, and that it stayed out of the other application, and ends with `RESULT submittest PASS|FAIL cases=<n> differences=<n> layer=<absent|keep|refused|drop> submissions=<n> left_out=<n> allowed=<n> taken=<n> allowed=<n>` (exit 0 on `PASS`). Without the layer every run tests the driver alone (`layer=absent`). `submittest bench` prints the time of a submission with `keep` and with `drop`, and what a recorded command costs with the layer's watchers (`RESULT submitbench ...`). `SUBMITTEST_ONLY=<groups>` picks groups of cases (`shape`, `place`, `look`, `life`, `cross`, `threads`), `SUBMITTEST_FAMILIES=<mask>` the queue families (default all: on ANV with xe the render, the compute and the copy queue), `SUBMITTEST_DEVICE=<n>` the physical device, `SUBMITTEST_MARK=1` prints a mark around every case (with `INTEL_DEBUG=submit` the kernel executions of a case can then be counted: two per submission with `keep`, one with `drop`), and `SUBMITTEST_RECORD_ONLY=1` only records and submits, for a driver that cannot execute (the no-op DRM shim).

ANV's serialized compute shader format (`layer/src/anvbin.c`) differs between Mesa minor versions. `layer/src/layouts.h` holds one offset table (`struct anv_layout`) per supported version (`Mesa 26.1.`, `Mesa 26.3.`, and `Mesa 27.0.`), including `pd_size_patched` (`656` on 26.1.2, `664` on 26.3.0) for this project's patched drivers, and where the fields of a push range are (`pr_*`), for the 12-byte push range of a build with the performance series (`anv_layout_perf`, 26.3 only). In 26.1 and 26.3 the payload is the stage, the code, `brw_cs_prog_data` (which counts the relocations), and the relocations. Since Mesa !45002 (main, 27.0) it is the stage, the 928-byte `intel_shader_info`, the code, a relocation count of its own, and the relocations (`info_first` in the table). The rest of the payload (statistics, push descriptor info, bind map) comes in the same order in all three, but some of its entries differ in size, which the table holds as well: a statistics entry is 72 bytes on 26.1 and 80 from 26.3 on, an embedded sampler entry 56 bytes on 27.0, and a push range 12 bytes with the performance series. The 26.1 and 26.3 offsets were measured on exported binaries from the variant shaders in `layer/tests/variants` rather than taken from Mesa's headers. The 27.0 ones come from Mesa main's `anv_shader_serialize` and `intel_shader_info`, checked against the same exports:

```bash
VULKAN_HEADERS=<Vulkan-Headers checkout> bash layer/tests/build-probe.sh /tmp/probe-out
bash layer/tests/variants/build.sh /tmp/variants
mkdir -p /tmp/exported && /tmp/probe-out/probe export /tmp/exported /tmp/variants/*.spv
python3 layer/tests/layout_probe.py /tmp/exported
python3 layer/tests/layout_bytes.py /tmp/exported <pd_size> 0 <pd_size>
```

`layout_probe.py` and `layout_bytes.py` assume the 26.x order (`prog_data` after the code) and do not work on 27.0 exports.

If you change the prologue instruction sequence in `layer/tools/prologue_asm.py`, regenerate `layer/src/prologue_table.inc` (and, for the heap-mode prologue, `layer/src/heap_prologue_table.inc`) using `libiga64.so.2` from the IGC bundle:

```bash
IGC=<package>/igc python3 layer/tools/gen_prologue_table.py layer/src/prologue_table.inc
IGC=<package>/igc python3 layer/tools/gen_heap_prologue_table.py layer/src/heap_prologue_table.inc
```

---

## Building the Driver (`libvulkan_intel.so`) and Bundled Dependencies

### 1. The Forwarding ICD (`lib/libvulkan_intel.so`)

The package carries four drivers, each in `lib/mesa-<version>/libvulkan_intel.so`: the patched `26.1.2` and `26.3.2`, `stock-26.3.2` and `perf-26.3.2`. `lib/libvulkan_intel.so`—the file that the session's `VK_DRIVER_FILES` (`run/intel_icd.json`) points to—is a small forwarding ICD built from `icd/xmx-icd.c`. It loads the driver selected by `MESA`, or else the version named in `lib/active`, or else any driver in `lib/mesa-*/` that loads, and forwards the three Vulkan ICD entry points:

```bash
gcc -O2 -shared -fPIC -fvisibility=hidden -o lib/libvulkan_intel.so icd/xmx-icd.c -ldl -lpthread
```

### 2. Bundled Dependencies (`lib/bundled/`)

`tools/build-deps.sh` builds the library the release archive bundles in `lib/bundled/` for distributions that lack it: `libSPIRV-Tools.so` (tag `vulkan-sdk-1.4.350.1`, commit `0539c81f69a3daeb706fd3477dca61435b475156`, with `SPIRV-Headers` commit `ad9184e76a66b1001c29db9b0a3e87f646c64de0`). Build it in a Debian 12 (`bookworm`, glibc 2.36) container so it runs on any distribution with glibc >= 2.36 (the drivers themselves require glibc >= 2.38):

```bash
docker run --rm -v "$PWD":/src -w /src debian:bookworm tools/build-deps.sh lib/bundled
```

Releases up to 20261207 bundled `libdisplay-info.so.3` as well. The drivers of release 20261207 did not link it: the CI container has no libdisplay-info, and Mesa then builds without it. The drivers are now built with `-Ddisplay-info=disabled`, so that a build system that has the library cannot change that. Mesa uses libdisplay-info only to read the EDID of a `VK_KHR_display` output (HDR metadata, the display's name and size), which games under gamescope or a desktop compositor do not present to.

### 3. Rebuilding a Patched Driver (`tools/rebuild-driver.sh`)

`tools/rebuild-driver.sh [version]` automates the entire build of a patched Mesa ANV against your system's libraries, for the Mesa version you give it, else for your system's (for example after a SteamOS update). On Debian 13 and Ubuntu 24.04, where `libwayland-client` is older than 1.24, give the version, `tools/rebuild-driver.sh 26.3.2`: their own Mesa is older than the patch series, so without a version the script stops ([../drivers.md](../drivers.md)):
1. Downloads the release tarball from `archive.mesa3d.org` and checks its SHA-256 (`26.1.2`: `bac2bca9121897a2b8162e79636b50ac998fca799c8e6cf914edd85962babdf0`, `26.3.2`: `a517285df253e605b5f5cb3ed600c2b2d44540e32ce46aa118d244bec89b103d`; for another version, pass `XMX_MESA_SHA256=<sha256>`).
2. Applies the patches (`patches/mesa-26.3/` for 26.3, `patches/` otherwise). If the patches do not apply cleanly to the new version, nothing is changed and the script exits.
3. Builds `libvulkan_intel.so` (caching the source and build tree under `${XMX_MESA_DIR:-~/.cache/xess-xmx/mesa-src}/<version>`), checks it with `tools/session-check.sh --dry-run`, installs it to `lib/mesa-<version>/libvulkan_intel.so`, and makes it the default patched driver (`lib/active`) via `tools/switch-driver.sh`.

The script rebuilds a patched driver only; the drivers of perf and stock mode are built as in [Building Mesa ANV by Hand](#4-building-mesa-anv-by-hand). In perf and stock mode (the defaults on Xe3 and Xe2) the session's `MESA` picks the driver, not `lib/active`, so the rebuilt driver is used only after `XMX_DRIVER=patched ./install.sh` and a new login.

SteamOS has no compiler toolchain, so run it inside an Arch Linux distrobox container with the Mesa build dependencies installed:

```bash
distrobox enter <box> -- /path/to/package/tools/rebuild-driver.sh             # the system's Mesa version
distrobox enter <box> -- /path/to/package/tools/rebuild-driver.sh 26.3.2      # or a given one
```

### 4. Building Mesa ANV by Hand

There are two series with the XMX patches: `patches/` for Mesa `26.1.2` and `patches/mesa-26.3/` for Mesa `26.3.2` (first contributed in [#19](https://github.com/HHHHanasak1/xess-xmx-linux/issues/19) for rc1), and next to them the performance series ([below](#patchesmesa-263-perf-2632-the-driver-of-perf-mode)); other versions require rebasing. Both build from the release tarballs on `archive.mesa3d.org` rather than git tags, because upstream deleted the `mesa-26.3.0-rc1` tag and its commit when `staging/26.3` was re-branched.

To build patched Mesa `26.1.2` by hand (for `26.3.2`, use `mesa-26.3.2.tar.xz` with its SHA-256 from [the section above](#3-rebuilding-a-patched-driver-toolsrebuild-driversh) and `../patches/mesa-26.3/0*.patch` with the same Meson options; the unpatched `lib/mesa-stock-26.3.2/` driver is the same `26.3.2` tarball built with the same Meson options and only `../patches/mesa-26.3/0006-anv-cmat-vars-before-jay.patch`, `0007-jay-avoid-lowering-helper-predication.patch`, `0008-brw-systolic-vectorize-leftover-matrices.patch`, `0009-anv-re-engine-games-keep-jay.patch` and `0010-jay-sendc-for-the-closing-null-rt-write.patch`; `lib/mesa-perf-26.3.2/` is that driver with `../patches/mesa-26.3-perf/0*.patch` (`0001` to `0026`) applied after `0010`, [below](#patchesmesa-263-perf-2632-the-driver-of-perf-mode)):

```bash
curl -sfLO https://archive.mesa3d.org/mesa-26.1.2.tar.xz
echo "bac2bca9121897a2b8162e79636b50ac998fca799c8e6cf914edd85962babdf0  mesa-26.1.2.tar.xz" | sha256sum -c -
mkdir mesa && tar -xJf mesa-26.1.2.tar.xz -C mesa --strip-components=1
cd mesa && git init -q && git add -A && git commit -qm "mesa 26.1.2"
git am ../patches/0001-anv-cm-kernel-injection.patch          # the feature
git am ../patches/0002-anv-cm-debug-tools.patch               # optional: ANV_CM_VIEW/GCAP/CAPTURE/... (see debugging.md)
git am ../patches/0003-anv-cm-xe2-large-grf.patch             # Xe-HPG, Xe2: needed; Xe3: only its skip of empty dispatches (applies with or without 0002)
git am ../patches/0005-anv-cm-sampler-descriptor-table.patch  # kernels whose sampler is a descriptor table (FSR 4 on XMX)
meson setup build -Dprefix=/usr -Dsysconfdir=/etc -Dxmlconfig=disabled -Dbuildtype=release -Dvulkan-drivers=intel -Dgallium-drivers= \
  -Dglx=disabled -Dgbm=disabled -Degl=disabled -Dgles1=disabled -Dgles2=disabled -Dopengl=false -Dllvm=enabled \
  -Dintel-rt=enabled -Dvideo-codecs= -Dvulkan-layers= -Dtools= -Ddisplay-info=disabled \
  '-Dcpp_link_args=-Wl,-rpath,$ORIGIN/../deps'
ninja -C build src/intel/vulkan/libvulkan_intel.so
```

Five of the Meson options are easy to get wrong:

* `'-Dcpp_link_args=-Wl,-rpath,$ORIGIN/../deps'` (use single quotes so the shell keeps `$ORIGIN`): lets the driver find `libSPIRV-Tools.so` in the package's `lib/deps/` inside the Steam Linux Runtime container, where `tools/session-check.sh` places it. Without this, the driver loads on the host but can fail inside the game's container. Check that `readelf -d libvulkan_intel.so | grep RUNPATH` shows `$ORIGIN/../deps`.
* `-Dxmlconfig=disabled`: Mesa then compiles its `driconf` defaults (the per-engine and per-game options of `src/util/00-mesa-defaults.conf` and, from Mesa 26.2 on, `src/intel/vulkan/00-anv-defaults.conf`) into the driver. Without this option the driver reads them at run time from `<prefix>/share/drirc.d`, which holds the files of the *system's* Mesa: on SteamOS (Mesa 26.1.2) a 26.3.1 driver then ran without the options Mesa added in 26.2 and 26.3 (`anv_promote_cbv_to_push_buffers` and `anv_enable_fully_covered` for vkd3d-proton, the workarounds for newer games), and with Meson's default `/usr/local` prefix it found no file at all (a game with ray tracing on can then hang the GPU within a minute, as Wuthering Waves did). Check that `grep -aq 'vkd3d|DXVK' libvulkan_intel.so` succeeds and that `grep -aq -e '/drirc\.d' -e DRIRC_CONFIGDIR libvulkan_intel.so` fails. A driver built this way reads no `drirc` file (not the system's, not `/etc/drirc` or `~/.drirc`, not a folder named by `DRIRC_CONFIGDIR`); an option set in the environment still wins over its built-in entry (`anv_disable_jay=false %command%`, [../launch-options.md](../launch-options.md#mesas-per-game-defaults)). The built-in table keeps only the `driver` and `device` attributes of a `<device>` section (`src/util/driconf_static.py`). The 26.1.2 and 26.3.2 files use no other. Mesa main has a section that `device_version_regexp` limits to Xe2 and newer (an option for CONTROL Resonant); a Mesa 27 driver built this way would apply it on Xe-HPG too.
* `-Dprefix=/usr -Dsysconfdir=/etc`: kept as before; they no longer decide where `driconf` comes from.
* `-Ddisplay-info=disabled`: without it, a build system that has libdisplay-info gives a driver that needs `libdisplay-info.so.3`. The Steam Linux Runtime container lacks that library and the package does not carry it, so such a driver loads in games only where the host has the library for `tools/session-check.sh` to copy. Check that `objdump -p libvulkan_intel.so | grep NEEDED` does not list it.
* `-Dintel-rt=enabled`: without it, the driver exposes no Vulkan ray tracing extensions and games hide their ray tracing options.

---

## What the Mesa Patches Change

### `0001-anv-cm-kernel-injection.patch` (26.1.2 and 26.3.2)

Most of the code lives in three new files under `src/intel/vulkan` that are byte-for-byte identical between both patch series; upstream files only get small hooks:

* `anv_cm.c` / `anv_cm.h` (all generations): the environment block (`struct anv_cm_env`), recognition of the shim's placeholder shaders (workgroup size, stored magic value `0x584D5843`, and the 64-bit kernel hash next to it, plus the legacy ID placeholders of older shims), the kernel cache `~/.cache/xess-xmx/kernels`, runtime compilation (with background prefetch workers and timeouts) and its retry logic (`anv_cm_retry_failed`), the C zebin-to-`CMK2` packer (`anv_cm_pack`), and filling `brw_cs_prog_data` from the `.cmk` header instead of compiling the NIR. Hooked in `anv_shader_compile.c` and `anv_device.c`.
* `genX_cm.c` (per hardware generation, in `anv_per_hw_ver_files`): the per-dispatch binding table built from the vkd3d-proton descriptor heap (using the static sampler of the pipeline layout, or null surfaces when the heap is not bound) and the NEO-style walker indirect payload (cross-thread data, per-thread packed local IDs). Hooked in `genX_cmd_buffer.c`, `genX_shader.c`, and `genX_cmd_compute.c`.
* `anv_private.h`: defines `anv_cm_bind_state` and the `ANV_CM_*` macros for the few internal names that differ between Mesa 26.1 and 26.3, so `anv_cm.c`, `anv_cm.h`, and `genX_cm.c` need no `#if` on the Mesa version.
* `vk_pipeline.c` / `vk_shader.h`: adds a `no_cache` flag so placeholders are never stored in a Vulkan pipeline cache.
* `brw_compiler.h`, `anv_private.h`, `anv_shader.c`: adds the CM fields to `brw_cs_prog_data` and `anv_shader`.

In the `patches/mesa-26.3/` series, `0001` also initializes `device->general_state_pool` on the direct-descriptor path (where Mesa 26.3 stopped creating it, and pins it in `i915/anv_batch_chain.c`), and calls `anv_cm_kernel_replace` in `anv_shader_compile` before the Jay/brw compiler branch.

### `0002-anv-cm-debug-tools.patch` (26.1.2 and 26.3.2)

Adds the developer debug switches (`ANV_CM_PC`, `ANV_CM_VIEW`, `ANV_CM_GCAP`, `ANV_CM_CAPTURE`, `ANV_CM_ONLY`, `ANV_CM_SKIP`, `ANV_CM_SYNC`, `ANV_CM_MAXGROUPS`, `ANV_CM_PREEMPT`, `ANV_CM_CAP_DIR`, and `<blake3>.cmk` shader replacement) documented in [debugging.md](debugging.md).

`0001` and `0002` are generated from a single Mesa source tree where the debug-only code sits between `/* XMX-DEBUG-BEGIN */` and `/* XMX-DEBUG-END */` lines:

```bash
python3 tools/split_patch.py <mesa tree> <base> <out dir>
```

`<base>` is the git revision of the unpacked tarball in that tree (the first commit of the recipe above; the tag `base` in a tree of `tools/rebuild-driver.sh`). Every change from it goes into the two patches, so the tree must hold the changes of `0001` and `0002` only, none of the other patches. `tools/split_patch.py` writes `0001` with those blocks stripped and `0002` with them included (untracked files under `src/` such as `anv_cm.c` are picked up automatically), then restores the marked working tree. CI checks that `anv_cm.c`, `anv_cm.h`, and `genX_cm.c` are identical across both patch series and that no debug symbols end up in `0001`.

### `0003-anv-cm-xe2-large-grf.patch` (26.1.2 and 26.3.2)

Contributed in [#16](https://github.com/HHHHanasak1/xess-xmx-linux/issues/16) for Xe2, and extended to Xe-HPG in [#31](https://github.com/HHHHanasak1/xess-xmx-linux/issues/31), [#32](https://github.com/HHHHanasak1/xess-xmx-linux/issues/32), and [#39](https://github.com/HHHHanasak1/xess-xmx-linux/issues/39). Switches `STATE_COMPUTE_MODE` Large GRF Mode on around 256-GRF CM kernels on Xe-HPG and Xe2, and switches it off before non-CM compute walkers, Mesa's own BLORP compute work (`blorp_exec_on_compute`), ray tracing (`cmd_buffer_trace_rays`), internal simple shaders (`genX_simple_shader.c`), device-generated commands (`genX_cmd_dgc.c` on 26.3), at the end of command buffers, and before executing secondary command buffers (see [how-it-works.md](how-it-works.md)). It also drops direct CM dispatches with a zero workgroup count in any dimension, which the Vulkan specification makes a no-op, on every generation. Applies cleanly with or without `0002`.

*(There is no `0004` patch any more. It fixed a Mesa bug, a crash at startup in `jay_opt_propagate_forwards`: Mesa's `drirc` enabled `anv_emulate_divergent_barriers`, a lowering that only works with `brw`, for some games while Jay compiled them (Resident Evil Requiem and its demo, Pragmata, Monster Hunter Stories 3). Mesa 26.3's `drirc` now pairs `anv_emulate_divergent_barriers` with `anv_disable_jay` for those games, so the patch was dropped with 26.3.0. On SteamOS the 26.3.1 drivers of releases up to 20261207 never saw that pair: they read the system's 26.1.2 `drirc`, which has no ANV entries for these games, and compiled them with Jay (on Xe2 and Xe3) and without the workaround. The 26.3.2 drivers now carry Mesa 26.3.2's own entries (`-Dxmlconfig=disabled`, [Building Mesa ANV by Hand](#4-building-mesa-anv-by-hand)): the seven RE Engine executables Mesa lists (`re9.exe`, `re9demo.exe`, `PRAGMATA.exe`, `PRAGMATA_SKETCHBOOK.exe`, the two of Monster Hunter Stories 3, `DD2.exe`) would be compiled with `brw` and the emulated barriers, as a system's own Mesa 26.3.2 compiles them. Mesa's file calls each entry a "Temporary workaround until we can shim XeSS and unhide the vendor id": these games pick a shader that Intel hardware cannot run as written when they see no Intel GPU. The package shims XeSS and shows the vendor id, so `0009` (below) leaves five of the entries out; the two of Monster Hunter Stories 3 stay. `anv_disable_jay=false anv_emulate_divergent_barriers=false %command%` returns one of these two to Jay without the workaround ([../launch-options.md](../launch-options.md#mesas-per-game-defaults)).)*

### `0005-anv-cm-sampler-descriptor-table.patch` (26.1.2 and 26.3.2)

Handles CM kernels whose sampler is passed in a D3D12 descriptor table rather than as a static sampler, as used by the FSR 4 on XMX plugin ([../games.md](../games.md)). vkd3d-proton puts one push-constant dword per descriptor table at the end of the push constants, and that sampler table is the last root parameter, so the surface tables end one dword earlier; the sampler state is copied from vkd3d-proton's sampler heap at dispatch time. XeSS uses static samplers and does not take this path.

### `0006-anv-cmat-vars-before-jay.patch` (26.3.2, also in the unpatched driver)

Fixes an upstream Mesa 26.3 bug (not part of the XMX feature). Cooperative matrix lowering (`brw_nir_lower_cmat`) leaves `function_temp` variables behind (in a compute shader of Cyberpunk 2077, dead stores into `ivec8` vectors) and runs no variable-to-SSA or dead-variable pass afterward. When those derefs reach Jay, `jay_emit_instr` hits `UNREACHABLE("All derefs should've been lowered")`. In a release build (`__builtin_unreachable`), execution jumps into whatever function the compiler placed next (`jay_emit_fb_write` when built with GCC 15; GCC 16 happened not to crash), crashing the game while compiling the shader. Patch `0006` runs `nir_lower_vars_to_ssa`, `nir_opt_dead_write_vars`, `nir_remove_dead_variables`, and `nir_opt_dce` right after `brw_nir_lower_cmat`.

### `0007-jay-avoid-lowering-helper-predication.patch` (26.3.2, also in the unpatched driver)

Fixes an upstream Mesa 26.3.1 GPU hang (not part of the XMX feature). With Jay, some fragment shaders hang the render engine: the game freezes, the kernel log shows `Engine reset: engine_class=rcs` and `Timedout job ... in <game>`, and the game then reports `E_OUTOFMEMORY` from `CommandList->Close()` while its memory use keeps growing. In Wuthering Waves this happens about 15 s after a loading screen ends in some areas, in every run. 26.3.1 carries upstream's "jay: Lower demote to terminate unless the shader uses derivatives" (`64141f32c75`, main `d445f7168f2`) without the commit that follows it in the same merge request, "jay: Avoid lowering helper predication in more cases" (main `b3b7c5e4974`); `0007` is that commit, backported to 26.3.1. A git bisect from 26.3.0 to 26.3.1 ended at `64141f32c75`, and on main the hang is gone from `b3b7c5e4974` on (its parent still hangs). Adapted to 26.3: `setup_exit_block()` in `jay_lower_helpers.c` keeps the 26.3.1 code, whose first branch is the case main now asserts, and `jay_alloc_def()` takes no bit size argument on 26.3. `0006`, `0007` and `0008` are independent of each other and of the XMX patches. Drop `0007` once a 26.3.x release includes the fix; `0010` may then need a rebase, because its hunk in `jay_emit_eot()` changes the null render target write that `0007` adds.

### `0008-brw-systolic-vectorize-leftover-matrices.patch` (26.3.2, also in the unpatched driver)

Fixes an upstream Mesa bug (26.2 and later, not part of the XMX feature) with the same symptom as `0006` and another cause. On Xe2 and Xe3, `brw_nir_opt_systolic_vectorize` turns chains of 4x8-bit integer dot products (XeSS's DP4a network through vkd3d-proton) into DPAS matrix products. It builds the accumulator matrix, then the A matrix, then the B matrix, each in a `function_temp` variable, and can give up after the first ones are built; their stores stay in the shader, and when no chain of the shader is vectorized nothing lowers them. They reach Jay's `UNREACHABLE("All derefs should've been lowered")`: an assertion in a build with assertions, undefined behaviour in a release build. A driver built with GCC 15.2 dies with `SIGSEGV` while Wuthering Waves compiles one of XeSS's DP4a kernels; the release's GCC 16.2.1 build happens to carry on (and generates the same code as with the fix). `0006` does not cover it: its cleanup runs after `brw_nir_lower_cmat`, only for shaders that use cooperative matrices. `0008` makes the pass remove the matrices it built when it gives up on a chain. Mesa main (`3c83f865bfe`) still has the bug.


### `0009-anv-re-engine-games-keep-jay.patch` (26.3.2, also in the unpatched driver)

Leaves five of Mesa 26.3.2's per-game entries out of `src/intel/vulkan/00-anv-defaults.conf`: Pragmata, Pragmata Sketchbook, Resident Evil Requiem, its demo and Dragon's Dogma 2 (`PRAGMATA.exe`, `PRAGMATA_SKETCHBOOK.exe`, `re9.exe`, `re9demo.exe`, `DD2.exe`). Mesa compiles them with `brw` and `anv_emulate_divergent_barriers` as a "temporary workaround until we can shim XeSS and unhide the vendor id": the games choose a shader that Intel hardware cannot run as written only when they see no Intel GPU, which DXVK hides from a game with an old XeSS library. The package is that state: its shim runs XeSS, and its session shows the vendor id (`force_vk_vendor=0`). Resident Evil Requiem on an Arc B390 (Mesa 26.3.1, 25 W, XeSS-FG 5x, the same spot, interleaved runs): Jay 24.50 to 24.53 real frames a second and 39.7 to 40.1 ms of GPU time a frame, `brw` with the workaround 23.24 and 23.27 and 42.6 to 42.9 ms, the same picture, no engine reset, and Proton's log shows that DXVK does not hide the vendor id. The two entries of Monster Hunter Stories 3 and its trial stay: their TODO says that showing the vendor id did not completely fix the trial. `anv_disable_jay=true anv_emulate_divergent_barriers=true %command%` gives one of the five games Mesa's behaviour back, for a game whose vendor id is hidden on purpose (`force_vk_vendor=-1`) ([../launch-options.md](../launch-options.md#mesas-per-game-defaults)).

### `0010-jay-sendc-for-the-closing-null-rt-write.patch` (26.3.2, also in the unpatched driver)

Fixes a GPU hang in Jay (not part of the XMX feature). A fragment shader thread that has no render target write of its own, from a shader that discards every pixel or whose lanes are all demoted, ends with the null render target write that `jay_emit_eot()` or `setup_exit_block()` adds. Jay sent that write as a plain SEND: no `CHECK_TDR` came before it, so `jay_lower_scoreboard()` never made it a SENDC, and the thread could retire before the threads ahead of it on the same pixels; brw sends every render target write with `check_tdr`. On an Arc B390 that hangs the render engine (the kernel log shows `Timedout job` and an engine reset) once a draw at the per-pixel rate that writes stencil is followed by a draw whose fragment shader only discards. The Black Myth: Wukong benchmark tool hung that way about 60 s in, every run, with vkd3d-proton's pipelines at a fixed 1x1 rate (the layer's `XMX_LAYER_FSR=fixed`, its default for vkd3d-proton, and also without the layer when vkd3d-proton runs without `VK_KHR_fragment_shading_rate`); with the patch it runs to the end, at the same frame rate. The patch puts a `CHECK_TDR` before both null render target writes. It is a local fix, not upstream.

### `patches/mesa-26.3-perf/` (26.3.2, the driver of perf mode)

This project's performance series: 27 patches on top of the unpatched recipe (the `26.3.2` tarball and `0006` to `0010`) that change how ANV and Jay compile the shaders of D3D12 games on vkd3d-proton, and the last one the GPU's time slice for their queues. They are on by default for the engine `vkd3d` where Jay compiles the shaders (the constants part only with a scratch page), through the series' entries in `00-anv-defaults.conf`, which the driver carries compiled in, as every driver of the package does (`-Dxmlconfig=disabled`), and each part has a switch. CI builds the series as `perf-26.3.2` (artifact `libvulkan_intel-perf-26.3.2`, `lib/mesa-perf-26.3.2/`); its step "the build is the one its name says" checks that only that build has the series' mark `xess-xmx-perf` in `driverInfo` and its switches. The series does not apply on top of the XMX patches (its `0012` and the XMX `0001` change the same compile loop of `anv_shader_compile.c`), so the patched drivers do not have it. [Its README](../../patches/mesa-26.3-perf/README.md) lists each patch, where it comes from, what it turns on, its switch, and how the series was checked.

The series changes the shader the driver serializes (`struct anv_push_range` is 12 bytes, not 8), which `VK_LAYER_XESS_xmx` reads ([how-it-works.md](how-it-works.md#how-the-layer-works), step 4). A change to the series that touches `struct anv_push_range`, the bind map or `brw_cs_prog_data` needs `layer/src/layouts.h` and a new file in `layer/tests/fixtures/` in the same commit.

---

## Code Style (`.clang-format`)

Each source directory has a `.clang-format` that says how its code is written:

| Directory | Style | Existing lines a whole-file run would change |
|---|---|---|
| `ffxfg/`, `common/` | 4 spaces, the brace of a function on its own line, `Type* name`, 120 columns | about 4 % and 6 % |
| `layer/` | Mesa's: 3 spaces, a function's return type on its own line, `type *name`, 120 columns | about 4 % |
| `vkwrap/`, `dx11bridge/`, `icd/` | 3 spaces, the brace of a function on its own line, `type *name`, 120 columns | about 11 %, 2 % and none |
| `shim/` (the files from dxvk-igdext) | 4 spaces, every brace on its own line, declarations aligned in columns, no column limit | about 2 % |
| `shim/src/dll/` (this project's shim code) | 4 spaces, every brace on its own line, short statements on one line, no column limit | about 12 % |
| `controllib/` | 4 spaces, every brace on its own line, 120 columns | about 16 % |

The files are for new and changed lines: `clang-format --lines=<first>:<last> -i <file>`, or `git clang-format` (LLVM's script, which formats the lines that differ from `HEAD`). Do not run clang-format over a whole existing file. The code's lines were broken and its comments aligned by hand, and the last column says how much of it such a run would rewrite (clang-format 19, November 2026). Third-party code (`layer/third_party/`, `shim/d3dext-sdk/`) is not formatted at all.

---

## Testing the Install Scripts (`tools/tests/install-sandbox.sh`)

```bash
bash tools/tests/install-sandbox.sh        # KEEP=1 keeps the sandbox and prints its path
```

The test runs `install.sh` (patched mode, stock mode, perf mode, the choice by GPU on made-up PCI devices, a second time, and as the watcher does after a Proton update), `tools/switch-driver.sh`, `tools/session-check.sh` (with a driver that stops loading, and its copy in `~/.config/xess-xmx` with the package folder gone), `enable.sh` / `xmx-launch.sh` / `disable.sh`, `xmx-stock.sh`, `tools/fsr-fg.sh` and `uninstall.sh` in a temporary folder: a made-up `HOME` with a Steam tree (two libraries, three Protons, four prefixes, two games, one of them in a folder with `[`, `*` and a space in its name) and a package made of the tree's scripts plus stand-ins for the binaries, in a folder with a space in its name. `systemctl`, `vulkaninfo`, `pgrep` and `curl` are stubs that log their calls, so nothing outside the folder changes and no network, GPU or root is needed; a C compiler is, because the stand-in drivers are real (empty) shared objects that the driver check loads. It checks the files each step writes (the session environment, the systemd units, the shim and its `.stock` backups, the Proton hook) and, at the end, that both Steam libraries are file for file what they would be had the package never been installed. CI runs it as the job `install-scripts`.

## Testing the Proton Hook (`tools/tests/hook-sandbox.py`)

```bash
python3 tools/tests/hook-sandbox.py        # KEEP=1 keeps the sandbox and prints its path
```

The test runs `tools/proton-hook.py` the way Proton does (through `user_settings.py`'s `exec`, as `proton waitforexitandrun <exe>`) on made-up game folders, one per kind of game the launch options are about: old XeSS next to FSR, current XeSS, FSR 3.1+ with and without frame generation, XeSS-FG next to FSR frame generation, neither, a D3D11 game, a Vulkan game. For every launch line that existed before `XESS=auto`, it compares the links the hook makes and the variables it gives the game with a table of what the hook did before; a change there changes what a launch line in somebody's Steam does. `XESS=auto` must make the links of the old line for that kind of game. It also covers `XESS_LL`, `XESS_ASYNC`, `XESS_LATENCY_FRAMES`, `XESS_LOG`, the hook's own log, values with digits that `int()` refuses, a run that is killed outright, a second run of a game whose first run is still alive, `VKD3D_DISABLE_EXTENSIONS` in perf, stock and patched mode (with lists and `MESA` of the launch options, and `XESS_HEAP=1`), `ANV_QUEUE_OVERRIDE=gc=4` in the three modes and next to a value of the launch options, and that `VKD3D_CONFIG` is left alone likewise. Nothing outside a temporary folder is touched, and no Proton, Steam, GPU, or network is needed. CI runs it in the `install-scripts` job.

---

## Packaging a Release Archive (`tools/make-release.py`)

The archives are packed in a fresh clone of the release commit on Linux (`.gitattributes` keeps only the `.sh`, `.py`, `.patch`, `.yml` and `.inc` files at LF everywhere: a Windows checkout with `core.autocrlf` has CRLF line ends in the documents, `layer/VkLayer_xess_xmx.json`, `layer/gpu-ids.txt` and the license texts), with the CI artifacts of that commit copied in:

| In the tree | Release archive | Debug archive (`<version>-debug`) |
|---|---|---|
| `igdext64.dll` | artifact `igdext64` | artifact `igdext64-debug` (the shim built with `IGDEXT_DEBUG`) |
| `ControlLib.dll` | artifact `ControlLib` | the same |
| `ffxfg/amd_fidelityfx_framegeneration_dx12.dll`, `ffxfg/amd_fidelityfx_upscaler_dx12.dll` | artifact `ffx-xess` (`ffxfg/build/`) | built with `FFXFG_DEBUG=1` and `ffxfg\build.bat` (CI builds only the release ones) |
| `ffxfg/dxgi.dll` | artifact `ffx-xess` (`ffxfg/build/`) | the same (it has no debug build) |
| `dx11bridge/libxess_dx11.dll` | artifact `ffx-xess` (`dx11bridge/build/`) | artifact `libxess_dx11-debug` (built with `DX11BRIDGE_DEBUG`) |
| `vkwrap/vulkan-1.dll` | artifact `ffx-xess` (`vkwrap/build/`) | the same |
| `lib/libvulkan_intel.so` | artifact `xmx-icd` | the same |
| `lib/mesa-26.1.2/`, `lib/mesa-26.3.2/`, `lib/mesa-stock-26.3.2/`, `lib/mesa-perf-26.3.2/` | artifacts `libvulkan_intel`, `libvulkan_intel-26.3.2`, `libvulkan_intel-stock-26.3.2`, `libvulkan_intel-perf-26.3.2`; `lib/active` holds the default's version (`26.3.2`) | the same |
| `lib/bundled/` | artifact `bundled-deps` | the same |
| `layer/libVkLayer_xess_xmx.so` | artifact `xmx-layer` | artifact `xmx-layer-debug` (the layer built with `XMX_LAYER_TOOLS=1`) |

A version that ends in `-debug` makes the debug archive, `xess-xmx-linux-<version>-debug.zip`: the same files, with the debug builds of the table in place, plus `tools/xell-probe.sh` (the XeLL driver-mode probe, which needs the debug `igdext64.dll`). `tools/make-release.py` refuses a debug build of `igdext64.dll`, `dx11bridge/libxess_dx11.dll`, the two FSR DLLs or the layer for the release archive, and a release build of them for the debug archive: a debug build holds the name of a developer switch or tool that the release build leaves out (`IGDEXT_XELL_PROBE`, `XESS_DX11_DUMP`, `FFX_XEFG_TRACE`, `FFX_XESS_JITTER`, and the layer's `drawprof: recording`). Pack the release archive first, then copy the debug builds over it and pack the debug archive.

With all binaries built and placed in their release locations in the working tree (`igdext64.dll`, `ControlLib.dll`, `ffxfg/*.dll`, `dx11bridge/libxess_dx11.dll`, `vkwrap/vulkan-1.dll`, `lib/libvulkan_intel.so`, `lib/active`, `lib/mesa-*/libvulkan_intel.so`, `lib/bundled/*`, and `layer/libVkLayer_xess_xmx.so`), build the release zip archive:

```bash
python3 tools/make-release.py <version> [out dir]         # release/xess-xmx-linux-<version>.zip
python3 tools/make-release.py <version>-debug [out dir]   # the debug archive, with the debug builds in place (above)
```

`tools/make-release.py` checks that every required file exists and that the binaries are this project's builds, by a text inside each, so that a file of the same name from Proton, AMD, Intel or Mesa is not packed by mistake: `igdext64.dll` (it must hold `C:\igdext_trace.log`, the path of this project's trace), the three DLLs in `ffxfg/`, `dx11bridge/libxess_dx11.dll`, `vkwrap/vulkan-1.dll`, `lib/libvulkan_intel.so` (the ICD of `icd/xmx-icd.c`) and the layer; `ControlLib.dll` and `lib/bundled/` are not looked into. Of the drivers, each must have its driconf defaults compiled in as the package's recipes build it (a system's driver reads `drirc.d`, and the layer's per-pixel shading rate is on by default for any driver in `lib/`), the patched ones and only they must carry the XMX patches' `ANV_CM_KERNEL_DIR`, `lib/mesa-perf-<version>/` must be there and carry the performance series' mark `xess-xmx-perf`, no other driver may carry it, the unpatched driver of the same version must be next to it, and `lib/active` must name a patched driver (the two others need the layer). The script excludes developer-only scripts (`gen_placeholders.py`, `check_placeholders.py`, `build-deps.sh`, `split_patch.py`, `fsr-trace.py`), sets executable permissions (`0755`) on `.sh` and `.py` files, and writes `release/xess-xmx-linux-<version>.zip` (the debug archive as described above). Besides the binaries, scripts, patches, and `docs/`, the archive gets `layer/README.md` (the user guides link to it) and the license texts that go with the binaries: `shim/LICENSE.md` and `shim/dxvk-igdext_third-party-programs.md` for `igdext64.dll`, `patches/mesa-license/` for the drivers in `lib/mesa-*/` (with `patches/mesa-26.3-perf/README.md`, the switches of the performance series, which `docs/drivers.md` links to), and those in `lib/bundled/`, `ffxfg/`, and `layer/third_party/blake3/`.

```bash
python3 tools/tests/release-sandbox.py     # KEEP=1 keeps the sandbox and prints its path
```

The test runs `tools/make-release.py` on a made-up tree in a temporary folder: stand-ins for the five binaries that exist as a regular and a debug build (`igdext64.dll`, `dx11bridge/libxess_dx11.dll`, the two FSR DLLs, the layer), each with or without the text the script takes for a developer switch, and empty files for the rest of the archive (their names come from the script's own `missing:` answer). It checks that the regular builds make a regular archive and the debug builds a debug archive (`tools/xell-probe.sh` only there, the executable bit exactly on the scripts); that one binary of the other kind, any of the five, is refused in either archive; that a version which only looks like a debug one (`-debug2`, `-DEBUG`) makes a regular archive; that a missing binary is refused as missing; that another file under the name of one of the binaries the script looks into, `igdext64.dll` included, is refused; and that the XMX patches' mark (`ANV_CM_KERNEL_DIR`) is accepted in the patched drivers only, the performance series' mark (`xess-xmx-perf`) in `lib/mesa-perf-<version>/` only and a driver that reads the system's driconf files nowhere, with the unpatched driver of the same version next to the one with the series and `lib/active` on a patched driver. CI runs it in the `install-scripts` job.
