# The Performance Series for Mesa 26.3.2

The 27 patches in this folder change how Mesa's Intel Vulkan driver (ANV) and its shader compiler Jay compile the shaders of D3D12 games that run on vkd3d-proton, and the time slice the GPU's scheduler gives their queues. They are this project's own work and not part of Mesa. CI applies them on top of the unpatched recipe (the `mesa-26.3.2` release tarball and `patches/mesa-26.3/0006` to `0010`) and builds `lib/mesa-perf-26.3.2/libvulkan_intel.so` (job `mesa`, entry `perf-26.3.2`). The build has none of the XMX patches: `VK_LAYER_XESS_xmx` runs XeSS's kernels next to it, as next to the unpatched build.

`install.sh` makes this build the session's driver on Xe3 (`perf` mode, [docs/drivers.md](../../docs/drivers.md)). This page is for whoever maintains the series: what is on, the switch of each part, each patch and where it comes from, and how it was checked.

## What Is On Without a Switch

The driver carries its defaults inside the library. The package builds it, as all of its drivers, with `-Dxmlconfig=disabled`: Mesa then compiles its own driconf defaults into the driver, `00-anv-defaults.conf` with the series' entries (patches 0020, 0023 and 0027), and reads no driconf file at run time; the driver holds those entries to the conditions of the table below (patch 0026). A build that reads driconf files would get those of the system's Mesa (SteamOS ships those of Mesa 26.1.2, without them); for such a build the driver hands the same defaults in as a driconf document that is parsed in front of the files (patches 0021 and 0023).

| Part | Default | Holds when |
|---|---|---|
| Code generation | as `INTEL_SHADER_TUNE=all:idx:vrtretry:pack` and `INTEL_JAY_NO_SIMD32_MRT=1` (driconf option `anv_shader_tune_defaults=true`) | the application's engine name is `vkd3d`; Jay compiles the shaders (Xe2, Xe3; not with `INTEL_DEBUG=no-jay` or `anv_disable_jay`); vertex, tessellation, geometry, fragment and compute shaders |
| Constants | `anv_promote_cbv_to_push_buffers`, `anv_push_pointer_keep_threads`, `anv_push_pointer_optimal_ranges`, `anv_push_pointer_block_loads`, `anv_push_pointer_hoist_loads` = `true` | the same, and the device's VM has a scratch page (`anv_enable_scratch_page`, Mesa's own default), because this part reads memory ahead of the shader (the first is also Mesa's own default for `vkd3d` and `DXVK`, without these conditions) |
| Time slice | `anv_xe_timeslice_us=5000`: the GPU's scheduler (the GuC) switches between the game's own render and compute queues after 5 ms instead of the engine's 1 ms | the application's engine name is `vkd3d` and the kernel driver is xe, on every GPU generation (it changes no shader) |

For every other application (DXVK, native Vulkan, a game's launcher) the build compiles and schedules as the unpatched build does, and on every other GPU generation it compiles as that one does.

* **`idx`** is `andnot`, `shradd` and `oradd` together: three rewrites of index arithmetic, each exact for every input (0002 to 0004).
* **`pack`** recognises a quantise-and-pack sequence through signed value ranges and turns it into an xor (0006).
* **`vrtretry`** compiles a shader that is left with one SIMD variant above 96 registers again for each smaller register file, down to 96, as long as it fits. Such a compile never spills (it fails instead, and the retries end there), and its result is kept only if the compiler's estimate of threads per cycle is higher than that of the one kept so far (0005).
* **`INTEL_JAY_NO_SIMD32_MRT=1`** makes no 32-wide variant for a fragment shader with more than one colour output (0007).
* **The constants part** turns on Mesa 26.3's promotion of root constant buffers to push buffers, which Mesa 26.3.2's own defaults turn on for vkd3d-proton as well (so the package's unpatched driver promotes them too), and refines it: fewer constants are promoted where their registers would cost the shader EU threads or a SIMD variant (0012, 0016, 0018), the pushed ranges are the ones that remove the most loads (0017), and what is not promoted is loaded by 64-byte blocks, once, ahead of the branches and loops that read it (0014). Mesa 26.3.2 promotes pointers in the push constants to push buffers only with its new driconf option `anv_enable_push_pointer_promotion` (upstream `0d46ecae`), which its own defaults turn on for the engines `vkd3d` and `DXVK`, so for vkd3d-proton nothing changes against 26.3.1. The series follows it: 0017 counts loads through such pointers for its ranges only where the option is on, as Mesa's own choice of ranges does, and the built-in configuration of 0023 turns it on for `vkd3d` with the five options of the Constants row.
* **The time slice** matters where a game has several contexts of its own on the render engine at once, which it has with `ANV_QUEUE_OVERRIDE=gc=4` (a Vulkan queue for each D3D12 direct queue; the package's Proton hook sets it, [docs/performance.md](../../docs/performance.md#four-graphics-queues-anv_queue_overridegc4)): the GuC then switched between the game's frame and the frame generation's work every millisecond. xe takes the value from a process without `CAP_SYS_NICE` inside the engine's `timeslice_duration_min` and `timeslice_duration_max` in sysfs (1 µs to 10 s unless changed); a value it refuses leaves the queue the engine's own slice, with a warning on stderr (0027).

## Switches

Every switch is an environment variable of the game (`<name>=<value> %command%`). The package's build reads no driconf files, so for it the variable is the only way to set a driconf option; in a build that reads them, the environment wins over a file, and a file over the built-in default.

| To turn off | Set |
|---|---|
| The whole series, same driver | `anv_shader_tune_defaults=false anv_promote_cbv_to_push_buffers=false` (the build then compiles as the unpatched one does with `anv_promote_cbv_to_push_buffers=false`; by itself the unpatched build promotes the constants, as Mesa 26.3.2 does for vkd3d-proton; checked over the offline suite on 26.3.1, see below) |
| The whole series, by driver | `MESA=stock-26.3.2 %command%`, or `XMX_DRIVER=stock ./install.sh` for the session |
| The code generation part | `anv_shader_tune_defaults=false` |
| One code generation option | `INTEL_SHADER_TUNE=all:<the options to keep>`: the variable replaces the default list. `all:idx:vrtretry` is without `pack`, `all:idx:pack` without `vrtretry`, `all:vrtretry:pack` without `idx`; `INTEL_SHADER_TUNE=off` is none of them |
| The rule for several colour outputs | `INTEL_JAY_NO_SIMD32_MRT=0` |
| The constants part | `anv_promote_cbv_to_push_buffers=false` (the four `anv_push_pointer_*` options follow it, patch 0025) |
| One refinement of the constants part | `anv_push_pointer_keep_threads=false`, `anv_push_pointer_optimal_ranges=false`, `anv_push_pointer_block_loads=false` or `anv_push_pointer_hoist_loads=false` |
| The time slice | `anv_xe_timeslice_us=0` (another value gives the render and compute queues a slice of that many microseconds) |

* **`ANV_PERF_LOG=1`** makes the driver print one line on stderr for each Vulkan instance that finds the GPU, which says what it compiles with and the time slice of its queues: `anv perf: engine vkd3d: INTEL_SHADER_TUNE=all:idx:vrtretry:pack (default) INTEL_JAY_NO_SIMD32_MRT=1 (default) anv_promote_cbv_to_push_buffers=true ... anv_xe_timeslice_us=5000 scratch_page=true jay=true`. The line is also printed whenever one of the variables above is set.
* **Shader cache.** Every switch that changes generated code is part of the driver's cache identity (`pipelineCacheUUID`, `shaderBinaryUUID`, Mesa's disk cache id). A game compiles its shaders again at the first start with another setting or another build of the driver, and never loads a shader that was compiled under another setting. The time slice changes no code and is not part of it.
* **`INTEL_SHADER_TUNE` has more options** than the default uses, for experiments: per-shader entries by source hash, `vrtalways`, `vrtnogeom`, `nopack`, `simd=`, `grf=`, `threads=`. The first patch's commit message describes the syntax. An entry with an unknown option is ignored with a message on stderr.

## The Patches

"Test series" is the 31-patch series that ran on the handheld on 2026-12-08 (work of this project's performance study; its patch number is in brackets). The last seven were written for the package.

| Patch | What it does | From | Acts when |
|---|---|---|---|
| 0001 `INTEL_SHADER_TUNE` | The variable, its parser and the per-shader lookup; `simd=`, `grf=`, `threads=` | test series (01) | an entry names the option |
| 0002 `andnot` | `nir_opt_algebraic`: `a - (a & b)` becomes `a & ~b` | test series (02) | `idx` or `andnot` |
| 0003 `shradd` | `nir_opt_uub`: a constant addend moves out of an unsigned shift when it cannot carry | test series (03) | `idx` or `shradd` |
| 0004 `oradd` | `nir_opt_uub`: an OR with a constant of disjoint bits becomes an addition where every user adds or shifts | test series (04) | `idx` or `oradd` |
| 0005 `vrtretry` | Jay: one more compile for each smaller register file down to 96 registers while it fits without spilling, kept when the estimate is higher | test series (05) | `vrtretry` (Xe3) |
| 0006 `pack` | `nir_opt_uub`: signed value ranges for clamps and sign bits | test series (06) | `pack` |
| 0007 several colour outputs | Jay: no SIMD32 variant for a fragment shader with more than one colour output | test series (12) | `INTEL_JAY_NO_SIMD32_MRT=1` |
| 0008 cache key | `JAY_DEBUG` and `INTEL_THREADS_PER_EU_*` become part of the shader cache key | test series (18) | always (the key changes only while one of them is set) |
| 0009 report | One line with the environment switches (rewritten by 0024) | test series (19) | a switch is set |
| 0010 exact alignment | `anv_nir_realign_cbv` gives a load through a root CBV pointer its real offset inside the 256-byte alignment | test series (20) | `anv_push_pointer_exact_alignment`, or `anv_push_pointer_keep_threads`, `anv_push_pointer_optimal_ranges` or `anv_push_pointer_block_loads` (0019) |
| 0011 statistics | Jay reports the register demand and the pushed registers in the pipeline statistics | test series (21) | always (two more statistics rows, no code change) |
| 0012 `keep_threads` | Fewer pointers are promoted to push buffers when their registers cost the shader EU threads | test series (22) | `anv_push_pointer_keep_threads` (Xe3) |
| 0013 pushable pointers | Stricter test of which pointer can be promoted | test series (23) | with the promotion |
| 0014 block loads | Loads through pointers that are not promoted become loads of their 64-byte block; with `hoist_loads` each block is loaded once, ahead of the branches and loops that read it | test series (24) | `anv_push_pointer_block_loads`, `anv_push_pointer_hoist_loads` (the second only with a scratch page) |
| 0015 16-bit range start | The start of a push range becomes 16 bits: `struct anv_push_range` grows from 8 to 12 bytes | test series (25) | always (see "The Layer" below) |
| 0016 SIMD variants | A SIMD variant is not lost to the promoted constants either | test series (26) | `anv_push_pointer_keep_threads` (Xe3) |
| 0017 `optimal_ranges` | The pushed ranges are chosen so that they remove the most loads within the hardware's and the registers' limits; with a scratch page a range may bridge bytes the shader does not read | test series (27) | `anv_push_pointer_optimal_ranges` |
| 0018 fewer compiles | The compile without speculative loads is repeated only when it can help | test series (28) | `anv_push_pointer_keep_threads` |
| 0019 implied alignment | Each of `keep_threads`, `optimal_ranges` and `block_loads` turns on the exact alignment of 0010 (`hoist_loads` acts only with `block_loads`) | test series (29) | as 0010 |
| 0020 driconf file | `00-anv-defaults.conf`: the four options for engine `vkd3d` (compiled into the package's build, which is made with `-Dxmlconfig=disabled`; a build that reads driconf files reads it only where the system's Mesa is this build) | test series (31) | the package's build; a system with this file |
| 0021 built-in configuration | `xmlconfig`: a driconf document handed in by the driver is parsed in front of the files | new | used by 0023 in a build that reads driconf files (not the package's) |
| 0022 stages | Block loads and hoisted loads only in the stages they were compiled and run in: vertex to fragment, and compute (not task or mesh) | new | with 0014's options |
| 0023 defaults | The built-in defaults of the table at the top; `anv_shader_tune_defaults`; `INTEL_SHADER_TUNE=off`; the cache key takes the effective values | new | engine `vkd3d`, Jay, scratch page for the constants part |
| 0024 name and report | `driverInfo` ends in `xess-xmx-perf`; the `anv perf:` line and `ANV_PERF_LOG`; the test series' `hoist` and `verbose` options are gone from the parser | new | always |
| 0025 one switch for the constants | Without `anv_promote_cbv_to_push_buffers` the `anv_push_pointer_*` options are off (`optimal_ranges` alone still chose other pushed ranges for ordinary uniform buffers) | new | the promotion is off |
| 0026 conditions without xmlconfig | A build without xmlconfig (the package's) holds the entries of 0020 and 0023 to the conditions of the built-in configuration: none of the series' options where Jay does not compile the shaders (`INTEL_DEBUG=no-jay`, `anv_disable_jay`), only `anv_shader_tune_defaults` without a scratch page (`anv_enable_scratch_page=false`); Mesa's own promotion stays. Before it, neither condition did anything in such a build | new | Jay is off, or there is no scratch page |
| 0027 time slice | `anv_xe_timeslice_us`: the GuC's time slice for the render and compute queues (`DRM_XE_EXEC_QUEUE_SET_PROPERTY_TIMESLICE` when the exec queue is created; a value the kernel refuses is left out again), 5000 for the engine `vkd3d` in the built-in configuration and in `00-anv-defaults.conf`, on every device (0026's conditions leave it alone); in the `anv perf:` line | new | engine `vkd3d`, xe |

**Left out of the test series** (11 patches; they stay with the test driver): the consumer hoisting pass (`hoist`: assumes a shader does not read through one view what it writes through another, which cannot be proved from the shader), immediate spill offsets (`spillimm`: only matters when a shader spills, and none does with these defaults), the constant-load cache control and latency knobs, `INTEL_JAY_VRT_MODE`, `INTEL_PUSH_MAX_REGS` (two patches), `INTEL_COARSE_Z_FP32` (undoes a precision fix of Mesa), the stage names of `INTEL_DEBUG=pc`, the narrower image barriers, the skipped depth-stencil state (relies on the hardware keeping state), and the other surface layouts for `vkCmdFillBuffer` (the layer does those clears itself). None of them was in the set that was measured as a whole.

## What Reads Memory Ahead of the Shader

Three things in the constants part make the GPU read constant buffer memory that the shader, as written, might not read on that path:

* The promotion itself (Mesa 26.3's own feature): the command streamer reads a pushed range before the shader runs.
* `anv_push_pointer_optimal_ranges`: a pushed range may bridge bytes between two reads.
* `anv_push_pointer_hoist_loads`: a 64-byte block is loaded ahead of the branch that reads it.

The series does the last two by default only where the device's VM has a scratch page, where a read of unmapped memory returns zeros and faults nothing: its defaults of this part are left out on a device without one (0023; in the package's build, 0026), and the two also check for it themselves when they are switched on by hand. The promotion is Mesa's own code and does not check: Mesa 26.3.2's own defaults turn it on for vkd3d-proton and DXVK whatever the scratch page, in the unpatched build too. Block loads without hoisting read only the 64-byte block of a byte the shader reads anyway; they rely on root constant buffers being aligned to 64 bytes (D3D12 asks for 256).

## How It Was Checked

**Offline** (no GPU: Mesa's no-op DRM shim as a Panther Lake device; 1888 pipelines of one game, compiled through `VK_KHR_pipeline_executable_properties`; "the same code" = the same executables, and no difference in statistics, assembly, final NIR or push map):

* Nothing set compiles the same code as the test series with the measured set in its environment (3741 executables), with SteamOS's driconf files, with Mesa 26.3.1's own, and with none. Release builds of both give the same shader dumps.
* The two switches of the first row of "Switches" give the code of Mesa 26.3.1 without the series (3974 executables), in the three driconf states and as a release build against the release build of the unpatched recipe. So do `INTEL_DEBUG=no-jay`, engine `DXVK` and any other engine name.
* Each part switched off by itself equals the test series with that part off.
* Against Mesa without the series, the defaults remove 5.1% of the instructions of the suite; 2722 executables have fewer send instructions (the constant loads that are pushed or merged) and 1 has more; 142 executables run on more threads per EU and none on fewer; none spills; 233 SIMD32 fragment variants are gone. The suite takes 11% more CPU time to compile: 73.7 s against 66.5 s of user time, release builds of the two recipes, three runs each (the harness's start of 1888 processes included).
* Each switch setting has a cache identity of its own.
* These builds read driconf files (in the three states above). The package builds the series with `-Dxmlconfig=disabled`, as all of its drivers, so its defaults come from the compiled-in `00-anv-defaults.conf`; that build has not been run through the suite.
* The conditions in the package's build (0026; 2026-12-11, Arc B390, `ANV_PERF_LOG=1` for a Vulkan instance of the engine `vkd3d`): without a setting, the same options as before it; with `INTEL_DEBUG=no-jay` or `anv_disable_jay=true`, none of the series' options and Mesa's own promotion; with `anv_enable_scratch_page=false`, only the code generation part. The environment variable of an option still sets it, and the engine `DXVK` gets what it got before. Before 0026 each of those settings left every option on.

**On a device** (measured 2026-12-08, Wuthering Waves, XeSS SR + FG 4x, Arc B390; the test series with the set in its environment, against the test series without it, which did not promote the constants either): the whole set together with the layer's three modes took 3.2% (at night) to 5.1% (by day) less GPU time per present. The constants part alone: 2.2% less GPU time in the game's graphics pipelines, 5 to 7.6% less per call in the game's largest compute shader, no more frames a second at a spot where the display limited. `pack`: 6.1% less per call in the largest pass of XeSS frame generation that Mesa compiles. The rule for several colour outputs: 6.4% less in the pipelines of that class. `idx` and `vrtretry` were on in every run of the whole set and were not measured by themselves. Against the unpatched driver as it is now, which promotes the constants by itself, only the refinements of the constants part are the series' own; they were not measured by themselves.

**On Mesa 26.3.2** (2026-12-11, Arc B390, two runs each with 26.3.1's in brackets; the checks above were made on 26.3.1): the build with the series rebased gave 148.9 and 150.2 fps in Cyberpunk 2077's benchmark (147.1 and 149.5), 110 and 112 fps in Forza Horizon 6's (110 and 111), 37 and 37 fps in the Black Myth: Wukong benchmark tool (37 and 37), 42.6 and 41.9 real fps in Resident Evil 4 (42.5 and 42.5), 27.2 and 27.5 in Resident Evil Requiem (27.2), and 127.8 fps in Wuthering Waves at night on the second launch (129.5); the layer's self-test passed on it (164 kernels replaced).

**The time slice** (0027; 2026-12-12 and 2026-12-13, Arc B390, kernel 7.3.5, `ANV_QUEUE_OVERRIDE=gc=4`, Forza Horizon 6's benchmark with `FSR_FG=inject` 3x at 27 W): the build with the patch gave 114 fps at an average latency of 76.9 ms by default and 114 fps at 89.8 ms with `anv_xe_timeslice_us=0`, the GPU frame rate 49.9 in both; with the driver's own two graphics queues the series gave 111 and 112 fps at 83.1 and 82.3 ms. An `LD_PRELOAD` logger of the exec queue creations found the 5000 in the chain of the game's 18 render and 3 compute queues, none in that of its copy queues or of a native program; with the creation refused (the logger answering `EINVAL` the way the kernel does for a value outside its limits), the queue was made without it, the driver warned once and the program ran to its end. Death Stranding 2 kept the four queues' gain (72.3 and 70.6 fps, against 72.4 and 72.6 with 1 ms; the GPU clock 1% and 4% lower in the two runs). Wuthering Waves, with the slice set by such a library on the series without the patch: the four queues' 1% lows back to those of two queues by day, nearer at night ([docs/performance.md](../../docs/performance.md#the-time-slice-of-the-perf-driver)).

**Not measured:** any other game; Xe2 hardware (offline, the same defaults compile for Battlemage and Lunar Lake, where 9 more executables of the suite spill than without the series: `keep_threads` and the SIMD variant rule exist for Xe3 only); task, mesh and ray tracing shaders (the block loads leave them alone; the suite has none); the series on top of the XMX patches (it does not apply there: patch 0012 and the XMX patch 0001 change the same place of `anv_shader_compile.c`).

## The Layer

Patch 0015 changes the layout of the shaders the driver serializes: the bind map's four push ranges take 48 bytes instead of 32, and the fields of a range move. `VK_LAYER_XESS_xmx` reads and writes that layout. It tells this build from Mesa as released by its template shader (`layer/src/layouts.h`: `anv_layout_perf`; `layer/src/anvbin.c`: `anvbin_detect`), not by the driver's name. `layer/tests/fixtures/` holds the template as the two builds serialize it, and `layer/tests/build.sh` checks that each is taken by its own layout only.

A change to this series that touches `struct anv_push_range`, the bind map or `brw_cs_prog_data` needs the layer's table and a new fixture in the same commit, or XeSS falls back to DP4a on that build (`self-test FAILED` in the layer's log).

## Applying and Rebuilding

```bash
tar -xf mesa-26.3.2.tar.xz && cd mesa-26.3.2 && git init -q && git add -A && git commit -qm "mesa 26.3.2"
git am ../patches/mesa-26.3/0006-anv-cmat-vars-before-jay.patch ../patches/mesa-26.3/0007-jay-avoid-lowering-helper-predication.patch \
  ../patches/mesa-26.3/0008-brw-systolic-vectorize-leftover-matrices.patch ../patches/mesa-26.3/0009-anv-re-engine-games-keep-jay.patch \
  ../patches/mesa-26.3/0010-jay-sendc-for-the-closing-null-rt-write.patch ../patches/mesa-26.3-perf/0*.patch
```

Then configure and build as for the other drivers ([docs/dev/building.md](../../docs/dev/building.md)). The patches are `git format-patch` files and apply in order; 0001 to 0020 keep the content of the test series' patches (0017 follows 26.3.2's `anv_enable_push_pointer_promotion`, see above), so a fix there should be a new patch at the end or a change of the one patch it belongs to, not a reordering.
