# Drivers

The release archive includes three builds of **Mesa ANV** (Intel's open-source Vulkan driver) in `lib/mesa-<version>/`. All three run the same Intel XeSS C-for-Metal (CM) kernels.

When a game starts, the session's Vulkan ICD (Installable Client Driver, the file the Vulkan loader reads to find a GPU driver) points to `lib/libvulkan_intel.so` (built from `icd/xmx-icd.c`). That file is a small forwarding ICD that loads one of the three drivers based on your session mode, `lib/active`, or the `MESA` launch option.

For initial installation and `xmx-stock.sh` (running a single game on your Linux distribution's own driver), see [install.md](install.md). For building the drivers by hand and maintaining the patch series, see [dev/building.md](dev/building.md).

---

## The Three Drivers in the Archive

| Driver in `lib/` | Description | How it is selected |
|---|---|---|
| **Mesa 26.3.2 unpatched** (`lib/mesa-stock-26.3.2/`) | Upstream Mesa 26.3.2 without this project's XMX patches. This project's Vulkan layer `VK_LAYER_XESS_xmx` (`layer/libVkLayer_xess_xmx.so`) injects the XMX kernels from outside the driver, so no XMX patch has to be carried across Mesa versions; its measurements are those of stock mode in [performance.md](performance.md). It carries five fixes of Mesa 26.3.2 bugs, as the patched 26.3.2 driver does: `patches/mesa-26.3/0007` (upstream's fix for a GPU hang in some fragment shaders on Jay, [dev/building.md](dev/building.md#0007-jay-avoid-lowering-helper-predicationpatch-2632-also-in-the-unpatched-driver)), `0006` and `0008` (two kinds of compute shader that reach Jay with leftover variable accesses, where the driver crashed or not depending on the compiler it was built with), `0010` (a GPU hang when a fragment shader thread without a render target write of its own ended without waiting for the threads before it on the same pixels, [dev/building.md](dev/building.md#0010-jay-sendc-for-the-closing-null-rt-writepatch-2632-also-in-the-unpatched-driver)) and `0011` (a GPU hang with ray tracing, [dev/building.md](dev/building.md#0011-jay-lower-halt-to-returnspatch-2632-also-in-the-unpatched-driver)). `0009` leaves out five of Mesa 26.3.2's per-game entries, which compile five RE Engine games (Resident Evil Requiem, for example) with `brw` instead of Jay: Mesa's file calls them a temporary workaround until XeSS can be shimmed and the vendor ID shown, which the package does ([dev/building.md](dev/building.md#0009-anv-re-engine-games-keep-jaypatch-2632-also-in-the-unpatched-driver)). On Xe2 the layer compiles every kernel for 128 GRF (see below); Xe2 stock mode is untested on real hardware. | Session default on **Xe3** (Panther Lake, Wildcat Lake) and **Xe2** (Battlemage, Lunar Lake): the IDs Mesa 26.3 lists, `layer/gpu-ids.txt`; per game with `MESA=stock-26.3.2` |
| **Mesa 26.3.2 patched** (`lib/mesa-26.3.2/`) | Mesa 26.3.2 with `patches/mesa-26.3/` applied (initial 26.3 patches by @kas5852, [#19](https://github.com/HHHHanasak1/xess-xmx-linux/issues/19)). 256-register CM kernels on Xe-HPG and Xe2 require hardware Large GRF Mode, which only the driver can switch (`patches/0003`). That patch was contributed in [#16](https://github.com/HHHHanasak1/xess-xmx-linux/issues/16) for Xe2 and extended to Xe-HPG in [#31](https://github.com/HHHHanasak1/xess-xmx-linux/issues/31), [#32](https://github.com/HHHHanasak1/xess-xmx-linux/issues/32), and [#39](https://github.com/HHHHanasak1/xess-xmx-linux/issues/39). Xe-HPG needs it: its SIMD8 kernel set spills at 128 GRF, so `VK_LAYER_XESS_xmx` does not serve Xe-HPG. On Xe2 it runs the kernels at their own 256 GRF, where the layer uses 128. | Session default on **Xe-HPG** (Alchemist) and every PCI ID the layer does not serve, including Panther Lake and Wildcat Lake IDs outside that list; on Xe3 and Xe2 with `XMX_DRIVER=patched` |
| **Mesa 26.1.2 patched** (`lib/mesa-26.1.2/`) | Mesa 26.1.2 with `patches/` applied. This is the driver from earlier releases and is the same Mesa version as SteamOS's own. | Per game (`MESA=26.1`), chosen with `tools/switch-driver.sh 26.1`, or switched to by the session check if 26.3.2 fails to load |

On the two 26.3.2 drivers, Mesa's new shader compiler backend **Jay** (the default on Xe2 and Xe3) compiles the games' own shaders. What the session default (stock mode) gives against Mesa without this project is in [performance.md](performance.md).

Each driver has the per-engine and per-game defaults of its own Mesa version (`driconf`) built in and reads no `drirc` file, so it behaves the same on every distribution. Up to release 20261207 the drivers read the system's `/usr/share/drirc.d` instead, which on SteamOS holds Mesa 26.1.2's file: the 26.3.1 drivers then ran without what Mesa 26.2 and 26.3 added. What this changes for games, and how to set an option for one game, is in [launch-options.md](launch-options.md#mesas-per-game-defaults).

### Library Requirements

The prebuilt drivers in the archive are compiled on Arch Linux and require **glibc 2.38** and **libwayland-client 1.24** or newer:
* Verified to load on SteamOS, Arch Linux, openSUSE Tumbleweed, Void Linux, Fedora 43, and Ubuntu 25.10.
* Debian 13 and Ubuntu 24.04 ship a `libwayland-client` older than 1.24 (`undefined symbol: wl_fixes_interface`); on those distributions, build a driver against your system's libraries with `tools/rebuild-driver.sh 26.3.2` ([below](#rebuilding-a-driver-after-a-system-update)).
* `libSPIRV-Tools.so` is bundled in `lib/bundled/` for distributions without a SPIRV-Tools shared library; where the system names it differently (`libSPIRV-Tools-shared.so`, `libSPIRV-Tools-<version>.so`), the system's library is used ([below](#what-session-checksh-does)).

---

## Choosing a Driver

### 1. Session-Wide Driver Mode (`XMX_DRIVER`)

When you run `./install.sh`, it checks your GPU's PCI device ID against the IDs `VK_LAYER_XESS_xmx`'s self-test serves (`layer/gpu-ids.txt`, which is compiled into the layer; the IDs Mesa 26.3 lists):
* **Xe3:** Panther Lake `0xB080`–`0xB087`, `0xB08F`, `0xB090`, `0xB0A0`, `0xB0B0` and Wildcat Lake `0xFD80`, `0xFD81`. The shim's GPU table in `GpuInfo.cpp` covers all of `0xB080`–`0xB0FF` and `0xFD80`–`0xFD8F`; its other IDs use patched mode.
* **Xe2:** Lunar Lake `0x6420`, `0x64A0`, `0x64B0` and Battlemage `0xE202`, `0xE209`, `0xE20B`–`0xE20D`, `0xE210`–`0xE212`, `0xE215`, `0xE216`, `0xE220`–`0xE223`, the IDs Mesa 26.3 lists.

Then `install.sh` selects the session mode automatically:
* **`stock` mode (default on Xe3 and Xe2):** Sets `MESA=stock-26.3.2` and `VK_ADD_LAYER_PATH=<package>/layer` in `~/.config/environment.d/50-xess-xmx.conf`. It also sets `VK_LOADER_LAYERS_ENABLE=VK_LAYER_XESS_xmx`, `XMX_LAYER_HELPER`, and `XMX_IGC_DIR` there. On Xe2, an unpatched driver runs every thread with 128 GRF, because nothing turns on Large GRF Mode. So the layer compiles every kernel for 128 GRF there (on Xe3 as well, where it is the faster choice). An offline compile of all 337 XeSS SIMD16 kernel bodies at 128 GRF for Battlemage and Lunar Lake needed no spilling. It cost about 0.6% more instructions on average, and 5–9% in a few convolution kernels. **Xe2 stock mode has not been tested on real Xe2 hardware yet**; if XeSS misbehaves there, use `XMX_DRIVER=patched ./install.sh` and report it.
* **`patched` mode (default on Xe-HPG and any other PCI ID):** Leaves `MESA` unset in the session environment so `lib/libvulkan_intel.so` loads the patched driver named in `lib/active` (`26.3.2` by default). On Xe2 it runs the kernels with their own 256 GRF (`patches/0003`). There the layer leaves Vulkan XeSS games to the patched driver as well.

To override the automatic choice and save it in `run/driver-mode` for future runs of `install.sh`, run one of the following and then **log out and back in** (or reboot):

```bash
XMX_DRIVER=patched ./install.sh   # use the patched driver named in lib/active for the whole session
XMX_DRIVER=stock ./install.sh     # use stock-26.3.2 + VK_LAYER_XESS_xmx (on a GPU other than the Xe3 / Xe2 IDs above the layer declines its self-test and XeSS runs on DP4a)
XMX_DRIVER=auto ./install.sh      # remove run/driver-mode and return to the automatic choice by GPU
```

A mode chosen this way stays through later runs of `install.sh` and through updates of the package: a session that was set to `patched` on Xe3 keeps the patched driver until `XMX_DRIVER=auto` or `XMX_DRIVER=stock`. `XMX_DRIVER=perf`, or that choice kept by an older release, now means `stock`: perf mode was retired.

### 2. Switching the Default Patched Driver (`tools/switch-driver.sh`)

In a patched session, `lib/active` controls which driver in `lib/mesa-<version>/` is the default. Use `tools/switch-driver.sh` to list the drivers or switch the default:

```bash
./tools/switch-driver.sh          # list available drivers in lib/ (* marks the default in lib/active)
./tools/switch-driver.sh 26.1     # make patched Mesa 26.1.2 the default
./tools/switch-driver.sh 26.3     # make patched Mesa 26.3.2 the default
```

A version prefix (`26.1`, `26.3`, `26.1.2`) is enough: the script picks an exact match first, then a final release before a release candidate, then the newest matching version. Before updating `lib/active`, `tools/switch-driver.sh` runs `tools/session-check.sh --dry-run` on the chosen driver; if the check fails, nothing is changed.

Switching with `tools/switch-driver.sh` takes effect at the next game start—no re-login is needed. Running games keep the driver they already loaded.

*(Note: in `stock` mode, the default on Xe3 and Xe2, `~/.config/environment.d/50-xess-xmx.conf` exports `MESA=stock-26.3.2`, which overrides `lib/active`. There, either set `MESA=` per game below or switch the session to `XMX_DRIVER=patched ./install.sh` first. `tools/switch-driver.sh` lists that driver too, but does not make it the default of a patched session: without the layer it runs no kernel.)*

### 3. Per-Game Driver Choice (`MESA` and `INTEL_DEBUG`)

To pick a driver for a single game, put `MESA=<name>` in its Steam launch options (**Properties → General → Launch options**). This takes effect on the next game start without logging out and overrides both `lib/active` and the session's `MESA`:

```text
MESA=26.1 %command%   # run this game on the patched Mesa 26.1.2 driver
MESA=26.3 %command%   # run this game on the patched Mesa 26.3.2 driver
MESA=stock-26.3.2 %command%   # run this game on the unpatched Mesa 26.3.2 driver
```

The last one needs the layer, which a `stock` session loads for every game; in a `patched` session it leaves XeSS on DP4a.

When `MESA` is set, `lib/libvulkan_intel.so` prints `xess-xmx: using the Mesa <version> driver` to the game's standard error (`PROTON_LOG=1`). If no matching driver exists in `lib/`, it prints `xess-xmx: MESA=...: no such driver in ..., using the default` and loads the default driver. `MESA=perf-26.3.2` (perf mode was retired) loads the unpatched driver, with a line that says so.

If a game has a rendering bug or crash on Mesa 26.3 that goes away with `MESA=26.1 %command%`, you can test whether Mesa 26.3's Jay shader compiler is the cause by running the game's own shaders with the old compiler instead of Jay (XeSS kernels are not affected):

```text
INTEL_DEBUG=no-jay %command%
```

To run one game on your distribution's own unpatched system Mesa ANV instead of any driver in `lib/`, use `/path/to/package/xmx-stock.sh %command%` ([install.md](install.md), [launch-options.md](launch-options.md)).

---

## Pre-Session Driver Check and Automatic Fallback

Because `install.sh` replaces the system's 64-bit Intel ICD with the package's (`run/intel_icd.json`) in `VK_DRIVER_FILES`, a system update that broke the driver's library dependencies would otherwise leave the desktop session (including `gamescope` on SteamOS) without Vulkan on the Intel GPU.

To prevent this, `install.sh` enables the systemd user unit `xess-xmx-check.service`. Before every graphical session, it runs `~/.config/xess-xmx/session-check.sh` (calling `tools/session-check.sh`). It runs before these session units: `graphical-session-pre.target`, `gamescope-session.service`, `gamescope-session-plus@steam.service`, `steam-launcher.service`, and `plasma-workspace.target`.

### What `session-check.sh` Does

1. **Populates `lib/deps/` for the Steam Linux Runtime:**
   Proton games run inside the Steam Linux Runtime (`pressure-vessel`) container, which hides the host's `/usr`. The container does not include `libSPIRV-Tools.so` unless another host Vulkan driver (such as `radeon` or `nouveau`) pulls it in. Some distributions also name SPIRV-Tools `libSPIRV-Tools-shared.so` (Void Linux) or `libSPIRV-Tools-<version>.so` (openSUSE). Every driver in the package has `RUNPATH` set to `$ORIGIN/../deps`. At each login, `session-check.sh` copies the host's 64-bit `libSPIRV-Tools.so` into `lib/deps/`, or where the host has none of that name, its `libSPIRV-Tools-shared.so` or `libSPIRV-Tools-<version>.so` under that name. If the host has none of them, it copies the archive's fallback build from `lib/bundled/` instead. The drivers of the archive need no other library the container lacks; a driver built without `-Ddisplay-info=disabled` also needs `libdisplay-info.so.3`, which the check copies from the host the same way (the archive has no copy of it). A copy that no driver in `lib/` links any more is removed.
2. **Cleans stale cached kernels:**
   Computes the current compiler toolchain generation hashes for the patched drivers and stores them in `~/.cache/xess-xmx/kernel-gens`. If an update changed the toolchain generation, it removes the patched drivers' old `*_*_<old_gen>.cmk` files from `~/.cache/xess-xmx/kernels/`. The layer's `.cml` files of an older generation go once a game has run with the package's layer.
3. **Verifies that the driver loads and finds the GPU:**
   * Checks that `run/intel_icd.json` and the library it points to exist (and in `stock` mode, that `layer/libVkLayer_xess_xmx.so` exists).
   * Loads the active driver (`lib/mesa-<active>/libvulkan_intel.so` in patched mode, or `lib/mesa-stock-<version>/libvulkan_intel.so` in stock mode) in Python with `RTLD_NOW` so every dynamic symbol must resolve.
   * Runs `vulkaninfo --summary` (if `vulkaninfo` is installed) with `VK_DRIVER_FILES` set to the package's ICD and checks that `deviceName` is found.
4. **Switches or falls back on failure:**
   * **In `patched` mode:** If the active patched driver fails to load or enumerate the GPU, `session-check.sh` switches to the other patched driver of the package (`lib/mesa-26.1.2/` or `lib/mesa-26.3.2/`) via `tools/switch-driver.sh`. If it passes, it becomes the new default in `lib/active` automatically; if none loads, the session falls back to the system's drivers.
   * **In `stock` mode when the session's driver fails the check or the layer file is missing (no other driver is tried there: the session's `MESA` overrides `lib/active`, and the patched drivers do not go with the layer), in `patched` mode when no patched driver loads, or when the package folder was deleted or moved without running `uninstall.sh`:** The script falls back to the system's drivers. To do so, it overwrites `VK_DRIVER_FILES` in the user systemd environment with the system's stock Vulkan ICDs (`/usr/share/vulkan/icd.d/*.json`, etc.). It also clears `VKD3D_DISABLE_EXTENSIONS`, `ANV_CM_KERNEL_DIR`, and `ANV_CM_HELPER`. It clears `MESA`, `VK_ADD_LAYER_PATH`, and `VK_LOADER_LAYERS_ENABLE` in `stock` mode, where they were set, and in every mode when the package folder is gone. Your session and games start normally on the system's stock Intel driver, and the shim's self-test puts XeSS on its generic DP4a path.

### Checking Driver Status

`session-check.sh` writes its result (`ok` or `FAILED`, the driver path, the Mesa version string, and notes if the host's Mesa version differs, if the driver does not carry Mesa's `driconf` defaults itself, or if `DRIRC_CONFIGDIR` is set for the session) to `~/.cache/xess-xmx/driver-status`:

```bash
cat ~/.cache/xess-xmx/driver-status
journalctl --user -u xess-xmx-check
```

You can also run the check manually without changing the session environment (this also refreshes `lib/deps/`):

```bash
./tools/session-check.sh --dry-run
```

---

## Rebuilding a Driver After a System Update

If a system update (such as a new SteamOS update) breaks the prebuilt drivers in the archive—or if your distribution ships `libwayland-client` older than 1.24 (Debian 13, Ubuntu 24.04)—use `tools/rebuild-driver.sh` to build a patched driver against your system's libraries. On Debian 13 and Ubuntu 24.04, name the version (`tools/rebuild-driver.sh 26.3.2`): without one the script builds the system's own Mesa version, which is older there and one it has no checksum for ([below](#running-toolsrebuild-driversh)). In `stock` mode (the default on Xe3 and Xe2), the rebuilt patched driver is used only after you switch the session to it with `XMX_DRIVER=patched ./install.sh` and log in again. The script builds the patched drivers only; the unpatched driver that goes with the layer is built the way CI builds it ([dev/building.md](dev/building.md)).

### What `tools/rebuild-driver.sh` Does

1. Detects your host system's 64-bit Mesa version from `/run/host/usr/lib*/libvulkan_intel.so` or `/usr/lib*/libvulkan_intel.so`, or uses the version you pass as an argument (`26.1.2`, `26.3.2`).
2. Downloads the official `mesa-<version>.tar.xz` release tarball from `archive.mesa3d.org` into `${XMX_MESA_DIR:-~/.cache/xess-xmx/mesa-src}/<version>` and verifies its SHA-256 checksum.
3. Applies the matching patch series (`patches/mesa-26.3/` for 26.3, `patches/` otherwise) with `git am`. If the patches do not apply cleanly to that Mesa version, the script aborts without changing anything.
4. Compiles `libvulkan_intel.so` with Meson and Ninja. The build is configured with `-Dxmlconfig=disabled`, so the driver carries the per-game defaults (`driconf`) of its own Mesa version instead of reading the system Mesa's `/usr/share/drirc.d`. It is also configured with `-Dintel-rt=enabled` for ray tracing, with `-Ddisplay-info=disabled` so that it needs no `libdisplay-info.so.3`, and with `RUNPATH` `$ORIGIN/../deps`.
5. Tests the newly built driver with `tools/session-check.sh --dry-run`.
6. Installs it into `lib/mesa-<version>/libvulkan_intel.so` (keeping any previous file as `.prev`) and makes it the default patched driver via `tools/switch-driver.sh`.

### Running `tools/rebuild-driver.sh`

Building Mesa requires a C/C++ toolchain and Mesa's build dependencies:
* `gcc`, `g++` (on Arch Linux `base-devel`), `meson`, `ninja`, `git`, `curl`
* `python-mako`, `python-yaml`, `python-packaging`, `python-ply`
* `glslang`, `spirv-tools`, `spirv-headers`, `spirv-llvm-translator`
* `llvm`, `clang`, `libclc`
* `libdrm`, `wayland`, `wayland-protocols`
* `libx11`, `libxext`, `libxrandr`, `libxcb`, `libxshmfence`
* `expat`, `zlib`, `zstd`, `libelf`

On a desktop distribution with those packages installed, run:

```bash
./tools/rebuild-driver.sh           # the system's Mesa version, where that is 26.1.2 or 26.3.2
./tools/rebuild-driver.sh 26.3.2    # or specify a version
```

SteamOS does not ship a compiler on the host image. On SteamOS, run the script inside an Arch Linux `distrobox` container that has those packages installed:

```bash
distrobox enter <box> -- /path/to/package/tools/rebuild-driver.sh           # the host's Mesa version, where that is 26.1.2 or 26.3.2
distrobox enter <box> -- /path/to/package/tools/rebuild-driver.sh 26.3.2    # or specify a version
```

The script has built-in SHA-256 checksums for `26.1.2` (`bac2bca9121897a2b8162e79636b50ac998fca799c8e6cf914edd85962babdf0`) and `26.3.2` (`a517285df253e605b5f5cb3ed600c2b2d44540e32ce46aa118d244bec89b103d`). To build another Mesa point release that the patch series applies to, pass its tarball SHA-256 from Mesa's release notes (`docs/relnotes/<version>.rst`):

```bash
XMX_MESA_SHA256=<sha256> ./tools/rebuild-driver.sh <version>
```

For manual Meson commands and patch details, see [dev/building.md](dev/building.md).
