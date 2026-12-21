# XeSS XMX on Linux (Proton) for Intel Arc: Xe-HPG, Xe2, Xe3

[![Downloads](https://img.shields.io/github/downloads/HHHHanasak1/xess-xmx-linux/total)](https://github.com/HHHHanasak1/xess-xmx-linux/releases) [![Latest release](https://img.shields.io/github/v/release/HHHHanasak1/xess-xmx-linux)](https://github.com/HHHHanasak1/xess-xmx-linux/releases/latest) [![Stars](https://img.shields.io/github/stars/HHHHanasak1/xess-xmx-linux)](https://github.com/HHHHanasak1/xess-xmx-linux/stargazers)

Run Intel **XeSS** super resolution (upscaling) and **XeSS frame generation** inside Steam Proton games on the GPU's **XMX** (Xe Matrix Extensions, hardware matrix units) engines. Under stock Wine and Proton, XeSS falls back to generic **DP4a** (8-bit integer dot-product instructions) shaders and caps frame generation at 2x. This package runs the native XMX kernels and multi-frame generation without a Windows driver and without rebuilding or patching Proton or vkd3d-proton (Proton's Direct3D 12 to Vulkan translation layer): in a Proton's folder, the installer only replaces the `igdext64.dll` that Proton bundles and adds a `user_settings.py` hook for the launch options.

## Supported GPUs

Requires an Intel GPU with XMX engines on the Linux `xe` or `i915` kernel driver:

* **Xe3** (Panther Lake `0xB080`–`0xB0FF`, Wildcat Lake `0xFD80`–`0xFD8F`): tested on an Arc B390 (Panther Lake); Wildcat Lake is detected but untested. (By default, the IDs Mesa 26.3 lists, Panther Lake `0xB080`–`0xB087`, `0xB08F`, `0xB090`, `0xB0A0`, `0xB0B0` and Wildcat Lake `0xFD80`, `0xFD81` (`layer/gpu-ids.txt`), use the package's unpatched Mesa 26.3.2 + Vulkan layer; other IDs of these ranges use the patched driver.)
* **Xe2** (Battlemage `0xE200`–`0xE2FF`, Lunar Lake `0x6420`–`0x64FF`): tested by a user on an Arc B580 with the patched driver ([#16](https://github.com/HHHHanasak1/xess-xmx-linux/issues/16)); Lunar Lake is detected but untested. (By default, the Battlemage and Lunar Lake IDs that Mesa 26.3 lists now use the unpatched driver + Vulkan layer, with every kernel compiled for 128 GRF. This stock mode is untested on real Xe2 hardware so far; `XMX_DRIVER=patched ./install.sh` goes back to the patched driver.)
* **Xe-HPG / Xe-LPG+** (Alchemist `0x5690`–`0x56FF`, Arrow Lake-H `0x7D51` / `0x7DD1`): tested by a user on an Arc A310 ([#28](https://github.com/HHHHanasak1/xess-xmx-linux/issues/28)); Arrow Lake-H is detected but untested.

Xe-LPG (Meteor Lake) has no XMX units. Only the native Linux Steam client is supported, not Flatpak Steam. Full system requirements are in [docs/install.md](docs/install.md).

The project is developed on an ONEXPLAYER 3 (Arc B390) with SteamOS, Mesa 26.1.2 / 26.3, and GE-Proton11-16 / Proton Experimental.

## What It Gives You

* **Native XeSS and XeSS-FG on XMX (`igdext64.dll` + Mesa ANV / `VK_LAYER_XESS_xmx`):** `igdext64.dll` answers XeSS's driver queries and hands every C-for-Metal (CM, Intel's GPU kernel language) kernel over as a placeholder. It is built on Intel's open-source [dxvk-igdext](https://github.com/GameTechDev/dxvk-igdext). The package's Mesa ANV driver or Vulkan layer then compiles those kernels with Intel's Graphics Compiler (IGC) on first use and runs them in place of the placeholders ([docs/drivers.md](docs/drivers.md), [docs/dev/how-it-works.md](docs/dev/how-it-works.md)). The Mesa ANV driver is `libvulkan_intel.so`, with 26.3 patches by @kas5852 ([#19](https://github.com/HHHHanasak1/xess-xmx-linux/issues/19)). The Vulkan layer is `libVkLayer_xess_xmx.so` on a Mesa 26.3 without the XMX patches. It is the default on the Xe3 and Xe2 GPUs of `layer/gpu-ids.txt` (with every kernel compiled for 128 GRF; untested on real Xe2 hardware).
* **Multi-frame generation override (`ControlLib.dll`, `XESS_FG=<n>`):** Stand-in for Intel's Control Library that forces 2x, 3x, or 4x frame generation even in games whose menus only offer 2x. The shim raises it to 5x and 6x, beyond the 4x Intel supports, and experimentally to 7x and **8x** ([docs/frame-generation.md](docs/frame-generation.md)).
* **One launch option for the games that need one (`XESS=auto`):** The Proton hook looks at what a game ships and sets it up while the game runs: newer XeSS libraries for a game with old ones, the D3D11 bridge or the Vulkan wrapper, FSR 3.1+ on XeSS for a game without XeSS frame generation. The options named below choose the same routes by hand ([docs/launch-options.md](docs/launch-options.md)).
* **Low-latency frame pacing (`XESS_LL`):** Built on the Intel XeLL (Xe Low Latency) API, the shim prevents frames from queueing before the GPU while native XeSS frame generation is on, which lowers the latency from input to the shown frame ([docs/frame-generation.md](docs/frame-generation.md#2-low-latency-with-frame-generation)). It is on by default, and `XESS_LL=off` turns it off.
* **Less GPU and kernel work per frame in D3D12 games, and a swap chain that keeps up with frame generation (on by default):** Where the Vulkan layer runs XeSS (by default on the Xe3 and Xe2 GPUs of `layer/gpu-ids.txt`, and with `xmx-stock.sh`), it has Mesa compile a game's fragment shaders per pixel where vkd3d-proton's dynamic shading rate would make them slower, does XeSS frame generation's large buffer clears with a compute shader, and saves a second kernel submission per `ExecuteCommandLists`. With a game's own XeSS frame generation, the shim gives vkd3d-proton's swap chain five images and a frame latency that fits the multiplier, so that neither the display nor the swap chain's own limit holds the game back. The Proton hook asks Mesa's Intel driver for four graphics queues, so that XeSS frame generation's D3D12 queue gets a Vulkan queue of its own and vkd3d-proton does not submit the game's command lists one at a time beside it, which would leave the GPU idle about 1 ms per Present. Each of the six has a launch option that turns it off ([docs/launch-options.md](docs/launch-options.md#what-is-on-by-default)).
* **Upgrading old XeSS in games (`XESS=auto`, `XESS=latest`):** Temporarily replaces a game's older XeSS DLLs with Intel's XeSS SDK 3.0.2 libraries while the game runs, for games where DXVK hides the Intel GPU from XeSS older than 2.0.2.68, such as Cyberpunk 2077 ([docs/games.md](docs/games.md)).
* **FSR 3.1+ upscaling and frame generation on XeSS (`amd_fidelityfx_upscaler_dx12.dll`, `amd_fidelityfx_framegeneration_dx12.dll`, `XESS=auto`, `FSR=xess`, `FSR_FG=xess`):** Runs a game's FidelityFX Super Resolution (FSR) 3.1+ calls on XeSS SR and XeSS-FG on XMX ([docs/frame-generation.md](docs/frame-generation.md)). A game with native XeSS should use that instead, because this route can flicker more; `XESS=auto` takes this route only for a game without XeSS frame generation.
* **XeSS-FG for FSR upscaling games without FSR FG (`dxgi.dll`, `XESS=auto XESS_FG=<n>`, `FSR_FG=inject`):** Injects an XeSS-FG swap chain fed by the FSR 3.1+ upscaler into games whose own frame generation is NVIDIA DLSS-G only, such as Forza Horizon 6 ([docs/frame-generation.md](docs/frame-generation.md)).
* **XeSS in D3D11 games (`libxess_dx11.dll`, `XESS=auto`):** Runs D3D12 XeSS on XMX alongside the game's D3D11 device (Intel's stock D3D11 DLL forwards to the Windows driver and does nothing under Proton), including with OptiScaler in D3D11 games ([docs/games.md](docs/games.md#xess-in-a-d3d11-game)).
* **XeSS in Vulkan games (`vulkan-1.dll`, `XESS=auto`):** Provides the private Intel Vulkan interfaces XeSS looks for. With them, Vulkan games run XeSS SR on XMX. On the Xe3 GPUs of `layer/gpu-ids.txt`, and on its Xe2 GPUs in stock mode, `VK_LAYER_XESS_xmx` runs the kernels. On Xe-HPG, other Xe3 IDs and Xe2 with the patched driver, the patched driver runs them (not yet tested on Xe-HPG or Xe2) ([docs/games.md](docs/games.md#xess-in-a-vulkan-game)).
* **Optical-flow frame generation for any DX12 game (`OFLOW_FG=1`):** Runs XeSS-FG on XMX in DX12 games that have neither XeSS frame generation nor FSR 3.1+ by computing motion vectors from FidelityFX optical flow on the final image, similar to driver-level frame generation such as AMD Fluid Motion Frames and NVIDIA Smooth Motion. It is meant for 2x; 3x and higher are experimental ([docs/frame-generation.md](docs/frame-generation.md)).

**OptiScaler** works normally on top of this package: XeSS and XeSS-FG chosen in OptiScaler run on XMX (in D3D11 games through `XESS=auto`). Set `Dxgi=false` under `[Spoofing]` in `OptiScaler.ini`; with OptiScaler's default NVIDIA spoofing, XeSS sees an NVIDIA GPU and falls back to DP4a.

## Quick Install

1. Download the release archive and unpack it in a permanent folder (to move it later, run `./uninstall.sh` first).
2. Run the installer once (fetches the IGC compiler bundle ~95 MB, Intel's XeSS SDK libraries ~77 MB, and AMD's FidelityFX loader and providers ~87 MB):
   ```bash
   ./install.sh
   ```
3. Reboot or log out and back in so Steam picks up the session environment.
4. Start your game in Steam on its **DX12** renderer and enable XeSS (and XeSS Frame Generation). If XeSS is missing from the game's menu or runs on DP4a (old XeSS libraries, a D3D11 or Vulkan game, or a game with FSR 3.1+ only), set `XESS=auto %command%` in the game's Steam launch options; add `XESS_FG=3` for more than 2x frame generation ([docs/games.md](docs/games.md)). The first launch compiles the game's kernels into `~/.cache/xess-xmx`, which takes a minute or two once.

To revert everything, run `./uninstall.sh`. For per-game installation (`enable.sh` / `disable.sh` with `xmx-launch.sh`), running a single game on your distribution's stock Mesa driver (`xmx-stock.sh`), or handling root-owned Proton packages, see [docs/install.md](docs/install.md).

## Performance

Tested on an Arc B390. Each mode of each game ran twice: the first run warms up (shader compilation), the second one counts. **Without this project** is Mesa 26.3.2 as distributions ship it, unmodified (where they ship it); **stock** is this project's stock Mesa 26.3.2 driver (measured 2026-12-19 and 20). A distribution's own Mesa runs XeSS SR and FG (2x only) on DP4a; stock runs XeSS SR and MFG on the XMX path. Benchmarks give their own figures, the other games the images the display showed a second.

| Game | SR, without this project | SR, stock | FG 2x, without this project | FG 2x, stock | MFG 4x, stock |
|---|---|---|---|---|---|
| Cyberpunk 2077, benchmark | 70.9 | 76.0 | —\*<sup>1</sup> | 120.8 | 189.4 |
| Forza Horizon 6, benchmark | 49 | 52 | —\*<sup>2</sup> | 91 | 149 |
| Death Stranding 2 | 30.4 | 32.9 | 50.6 | 59.2 | 99.7 |
| Wuthering Waves | 46.6 | 46.8 | 60.4\*<sup>3</sup> | 81.6 | 137.2 |
| Black Myth: Wukong benchmark tool | 36 | 37 | —\*<sup>2</sup> | —\*<sup>4</sup> | —\*<sup>4</sup> |
| CONTROL Resonant | —\*<sup>5</sup> | 41.9 | —\*<sup>5</sup> | 72.2 | 123.5 |
| Resident Evil Requiem | —\*<sup>6</sup> | 42.6 | —\*<sup>6</sup> | 80.1 | 136.1 |
| Resident Evil 4 | —\*<sup>5</sup> | 58.8 | —\*<sup>5</sup> | 90.9 | 144.0 |

\*<sup>1</sup> The game's own XeSS-FG library (libxess_fg.dll 1.1.0.19) is too old: XeSS frame generation cannot be enabled without this project.<br>
\*<sup>2</sup> The game has no XeSS frame generation of its own.<br>
\*<sup>3</sup> On the Arc B390 the game limits the frame rate without frame generation to 60 fps at most (on some GPUs the limit differs, for example 120); without this project the game's own frame generation stays at that limit.<br>
\*<sup>4</sup> Optical-flow frame generation (OFLOW_FG) does not reach this game's process yet: the game is started through a launcher executable.<br>
\*<sup>5</sup> The game has no XeSS of its own: without this project it cannot run XeSS.<br>
\*<sup>6</sup> Without this project the game does not offer its own XeSS under Proton.

* **Super resolution, XMX against DP4a on the same Mesa 26.3.2:** 3–8% more frames: 8% in Death Stranding 2, 7% in Cyberpunk 2077, 6% in Forza Horizon 6 and 3% in the Black Myth: Wukong benchmark tool; about the same in Wuthering Waves.
* **Frame generation:** without this project, XeSS frame generation runs at 2x at most, and only where the game's own XeSS frame generation works under Proton. With this project it runs at 2x to 6x; some games also need `XESS=latest`, such as Cyberpunk 2077, whose own XeSS-FG library is too old. A game with a suitable FSR can run XeSS frame generation through it ([frame-generation.md](docs/frame-generation.md#how-different-fsr-versions-behave)), such as Forza Horizon 6 and CONTROL Resonant. Any D3D12 game can have frame generation from optical flow on the final image (`OFLOW_FG=1`), much like AMD Fluid Motion Frames or NVIDIA Smooth Motion.
* **Even frame pacing:** the images of frame generation reach the display at even intervals (on by default): at 4x up to 44% more of them are shown, and their 1% low is 1.4 to 2.3 times as high ([docs/performance.md](docs/performance.md#pacing-on-and-off)).

All figures, SteamOS 3.11's own Mesa 26.1.2 without this project and the latency are in [docs/performance.md](docs/performance.md).

## Known Limitations

* **XeLL driver mode:** Intel XeLL runs in its cross-vendor context under Proton because its driver mode checks for Wine and does not start. The shim's low-latency mode paces native XeSS-FG games on top of XeLL's frame reports ([docs/dev/how-it-works.md](docs/dev/how-it-works.md)).
* **Fallback behavior:** If the self-test fails or a kernel fails to compile, the shim declines the Intel extension context so XeSS uses its generic DP4a path. Generic XeSS frame generation is limited to 2x, so games set to 3x or 4x run at 2x until the XMX path works again.
* **Multipliers above 4x:** `XESS_FG=5` to `8` raise the interpolation count by modifying a value inside `libxess_fg.dll` in memory while the game runs. Intel does not support more than 4x; if the change cannot be verified, the game stays at 4x. 7x and 8x are experimental: they add a lot of latency.
* **vkd3d-proton and Mesa internals:** The driver patches (for Mesa 26.1.2 and 26.3.2) and the Vulkan layer (for Mesa 26.1, 26.3, and 27.0 on the Xe3 and Xe2 GPUs of `layer/gpu-ids.txt`) rely on how vkd3d-proton compiles placeholder shaders and lays out its classic descriptor heap (`VKD3D_DISABLE_EXTENSIONS=VK_EXT_descriptor_buffer,VK_EXT_descriptor_heap,VK_KHR_present_wait2`); the layer also serves vkd3d-proton's `VK_EXT_descriptor_heap` mode, its default from 3.2 on, for a game with `XESS_HEAP=1` in its launch options (stock mode, [docs/launch-options.md](docs/launch-options.md)). If a vkd3d-proton update changes either, the self-test gets no answer and XeSS falls back to DP4a (for the second, the driver or layer logs `no vkd3d-style descriptor heap`, or in heap mode the layer `self-test placeholder ... NOT answered` or `kernel ... (heap mode): not replaced`). Not measured yet: image quality, and how much the game itself slows down because vkd3d-proton runs without `VK_EXT_descriptor_buffer`.

## Documentation

### User Guides

* **[docs/install.md](docs/install.md):** System-wide install, updating, uninstalling, what `install.sh` does, requirements, per-game setup (`enable.sh` / `xmx-launch.sh`), and running one game on the system's driver (`xmx-stock.sh`).
* **[docs/drivers.md](docs/drivers.md):** The three drivers in the archive (unpatched 26.3.2 + layer, patched 26.3.2, patched 26.1.2), how to switch (`XMX_DRIVER`, `MESA=`, `tools/switch-driver.sh`), the pre-session check, and rebuilding after an OS update (`tools/rebuild-driver.sh`).
* **[docs/games.md](docs/games.md):** What to do for your game, by what it ships (XeSS version, FSR, D3D11, Vulkan); tested games; `XESS=auto`; FSR 4 on XMX notes.
* **[docs/frame-generation.md](docs/frame-generation.md):** Using `XESS_FG`, FSR on XeSS, optical-flow frame generation (`OFLOW_FG=1`), low-latency pacing (`XESS_LL`), the display's limit, and the swap chain under frame generation (`XESS_LATENCY_FRAMES`). FSR on XeSS covers `FSR=xess`, `FSR_FG=xess`, `FSR_FG=inject`, `FSR_VENDOR=amd`, and `tools/fsr-fg.sh`.
* **[docs/launch-options.md](docs/launch-options.md):** The Steam launch options: the common ones first (`XESS=auto`, `XESS_FG`, `OFLOW_FG`, `XESS_LL`, `XESS_LOG`), then by symptom, then the ones for choosing the route, the driver, and the tuning yourself, and what is on by default with the switch that turns each off.
* **[docs/performance.md](docs/performance.md):** Benchmark and latency measurements.
* **[docs/troubleshooting.md](docs/troubleshooting.md):** Common symptoms and fixes, collecting logs for a bug report (`XESS_LOG=2`), and when a game sees no Intel GPU.
* **[Game reports](https://github.com/HHHHanasak1/xess-xmx-linux/discussions/categories/game-reports):** How games run on other users' GPUs, and where to post your own results.

### Developer Documentation

* **[docs/dev/how-it-works.md](docs/dev/how-it-works.md):** Internals of the shim, DXBC placeholders, runtime compilation, driver patches, the Vulkan layer (`layer/README.md`), kernel variants (`SIMD16Required`), XeLL, the D3D11 bridge, the Vulkan wrapper, FSR translation, and optical flow.
* **[docs/dev/building.md](docs/dev/building.md):** Building every Windows and Linux binary from source, maintaining the Mesa patch series, and packaging releases.
* **[docs/dev/debugging.md](docs/dev/debugging.md):** Complete reference of internal environment switches, driver debug tools (`ANV_CM_*`), and the XeLL driver-mode probe (`tools/xell-probe.sh`, in the debug archive).

## License

MIT (see [LICENSE](LICENSE)). The shim is based on dxvk-igdext (MIT), and the patches apply to Mesa 3D (MIT). The release archive contains no Intel kernels; they are compiled on your machine from the SPIR-V inside each game's XeSS libraries. See [THIRD_PARTY.md](THIRD_PARTY.md) for third-party licenses.
