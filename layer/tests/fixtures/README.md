# Fixtures of `test_anvbin -f`

Each `template-*.hex` is the layer's template shader (`layer/src/template.comp`, descriptor set 7) as one driver build serializes it: the bytes of `vkGetPipelineBinaryDataKHR`, as hexadecimal text, 32 bytes a line. The lines that start with `#` say what wrote it:

* `# driverInfo:` the driver's `VkPhysicalDeviceDriverProperties::driverInfo`. Its start picks the layout table (`layer/src/layouts.h`), as in the layer.
* `# build:` which build of that Mesa version it is: `mesa` (Mesa as released), `patched` (this project's XMX patches: `prog_data` is longer), or `perf` (this project's performance series: the bind map's push ranges are longer).

`layer/tests/build.sh` runs `test_anvbin -f` over all of them. For each file the test checks that `anvbin_detect` finds the build the file names, that no other layout of the version takes the binary, and that the layer writes it back byte for byte.

The 26.3.1 files date from 2026-12-08, when they were added; for the package's three builds the table names the recipes of that day. The drivers have moved on since: Mesa 26.3.2, the unpatched recipe with `patches/mesa-26.3/0006` to `0010`, the patched one with all of `patches/mesa-26.3/`, the performance series with 26 patches. The files were not made again: Mesa 26.3.2 serializes a shader as 26.3.1 does (the same `anv_shader.c` and structures), none of the patches added since changes that, and the layer reads every 26.3 release with one table (`layer/src/layouts.h`).

| File | Driver | Build |
|---|---|---|
| `template-26.3.1.hex` | Mesa 26.3.1, the release tarball with `patches/mesa-26.3/0007` (then the recipe of `lib/mesa-stock-26.3.1`) | `mesa` |
| `template-26.3.1-perf.hex` | the same with `patches/mesa-26.3-perf/0001` to `0025` (then the recipe of `lib/mesa-perf-26.3.1`); `driverInfo` ends in `xess-xmx-perf` | `perf` |
| `template-26.3.1-perf-unmarked.hex` | Mesa 26.3.1 with the 31 patches of the test series the performance series was cut from: the same 12-byte `struct anv_push_range`, nothing in `driverInfo` | `perf` |
| `template-26.3.1-patched.hex` | Mesa 26.3.1 with `patches/mesa-26.3/0001` to `0007` (then the recipe of `lib/mesa-26.3.1`) | `patched` |
| `template-27.0.hex` | Mesa main at `3c83f865bfe` (27.0.0-devel) | `mesa` |

The unmarked file is there because the layer must not depend on the mark: it tells the builds apart by what they serialize, and a driver somebody builds from the series, or from an older state of it, has no mark.

## Making One

The drivers ran without a GPU, on Mesa's no-op DRM shim as a Panther Lake device (`-Dtools=drm-shim` builds `libintel_noop_drm_shim.so`), with the engine name `vkd3d` as in a game:

```bash
VULKAN_HEADERS=<Vulkan-Headers checkout> bash layer/tests/build-probe.sh /tmp/probe
mkdir -p /tmp/exported
LD_PRELOAD=<mesa build>/src/intel/tools/libintel_noop_drm_shim.so INTEL_STUB_GPU_PLATFORM=ptl \
  VK_DRIVER_FILES=<ICD file of the driver> VK_LOADER_LAYERS_DISABLE='*' MESA_SHADER_CACHE_DISABLE=true \
  PROBE_ENGINE=vkd3d /tmp/probe/probe export /tmp/exported /tmp/probe/template.spv
```

`/tmp/exported/template.pb` is the binary; the probe's first line is the driver's description, which ends in its `driverInfo`. On a device the same command works without the first two variables. A fixture is the binary as `xxd -p -c 32 /tmp/exported/template.pb` prints it, after the `#` lines: `# driverInfo:` and `# build:` (`mesa`, `patched` or `perf`), which the test reads, and `# driver:`, what the driver is, for a reader.

The files hold machine code that Mesa's compiler made of this project's own shader, and no kernel or shader of anybody else.
