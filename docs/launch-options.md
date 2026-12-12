# Steam Launch Options

Launch options are set for a single game in Steam (**Properties → General → Launch options**). Put variables before `%command%`, separated by spaces:

```sh
XESS=auto XESS_FG=3 %command%
```

A launch option applies only to that game and takes effect the next time you start it. You do not need to log out or reboot. `install.sh` writes the system-wide defaults to `~/.config/environment.d/50-xess-xmx.conf` ([install.md](install.md)); a launch option overrides them for that game.

Most games need nothing, or one line from [Common](#common). The rest of the page is for the other cases:

* [When Something Does Not Work](#when-something-does-not-work): by what you see.
* [Advanced](#advanced): choosing the route, the driver, and the tuning yourself.
* [How the Options Are Applied](#how-the-options-are-applied): which options need the Proton hook, and what to use without it.
* [Earlier Names](#earlier-names): the options of earlier releases. All of them still work.

---

## Common

A Direct3D 12 (D3D12) game that ships XeSS 2.0.2.68 or newer needs no launch option: turn on XeSS (and XeSS Frame Generation, if offered) in its menu.

| Launch option | What it does | When |
|---|---|---|
| `XESS=auto %command%` | Sets the game up for XeSS on XMX from what its folder holds, while the game runs ([what it chooses](#what-xessauto-chooses)). XeSS libraries older than those of Intel's XeSS SDK 3.0.2 are replaced by the SDK's. A D3D11 game gets the package's D3D11 bridge, a Vulkan game its Vulkan wrapper. A game with FSR 3.1+ and no XeSS frame generation runs its FSR upscaling and frame generation on XeSS. The game's own files are put back when it exits | XeSS runs on DP4a, or the game's menu has no XeSS Frame Generation entry, because the game ships XeSS older than 2.0.2.68 (such as Cyberpunk 2077). A D3D11 or Vulkan game with XeSS. A game with FSR 3.1+ and no XeSS frame generation (such as CONTROL Resonant) |
| `XESS_FG=<n> %command%` | Frame generation shows `<n>` frames per rendered frame, whatever the game's menu offers or selects; you still switch frame generation on and off in the menu. `2` to `4` are what Intel Graphics Software offers on Windows. `5` and `6` go beyond the 4x Intel supports; if the change cannot be verified, the game stays at 4x. `7` and `8` are **experimental** and not recommended due to high latency | A game that offers only 2x in its menu (such as Cyberpunk 2077), or setting the multiplier where FSR runs on XeSS. With `XESS=auto` in a game that has FSR 3.1+ upscaling and no frame generation an Intel GPU can use (such as Forza Horizon 6), it also adds XeSS frame generation: choose FSR upscaling in the game |
| `OFLOW_FG=1 %command%` | Frame generation at 2x for a DX12 game from optical flow on the final image, without motion vectors from the game; the HUD is interpolated too. With `XESS_FG=3` or more it is **experimental** ([frame-generation.md](frame-generation.md#5-frame-generation-for-any-dx12-game-oflow_fg1)) | A DX12 game with neither XeSS frame generation nor FSR 3.1+ (such as Resident Evil 4 (2023), or Viewfinder with `-force-d3d12` after `%command%`) |
| `XESS_LL=off %command%`, `XESS_LL=auto:<ms> %command%` | The low latency, which is on by default while frame generation runs. `off` turns it off. `auto:<ms>` keeps it on and starts each frame `<ms>` milliseconds earlier (later if negative), which gives more frame-rate headroom for a little more latency ([frame-generation.md](frame-generation.md#2-low-latency-with-frame-generation)) | The frame rate with frame generation is lower than expected, or the pacing is uneven; comparing latency and frame rate |
| `XESS_ASYNC=1 %command%` | Frame generation's `Present` runs on a thread of its own: the game's `Present` returns at once, with one frame in flight. Fewer stutters and less latency where the game waits in `Present` while the GPU idles; no gain where the GPU is the limit, and more latency under a frame cap such as `OFLOW_FG`'s. The FSR routes do it by default, but not under a frame cap; this option adds it for a game's own XeSS-FG and under a frame cap, and `XESS_ASYNC=0` turns it off on the FSR routes ([frame-generation.md](frame-generation.md#present-on-a-thread-of-its-own-xess_async)) | A game with its own XeSS-FG that stutters at a frame rate the GPU could beat; with `OFLOW_FG`, slightly steadier low frame rates for about 12 ms more latency; `XESS_ASYNC=0` if a game on an FSR route misbehaves with it |
| `XESS_LOG=1 %command%`, `XESS_LOG=2 %command%` | Logs for a bug report ([troubleshooting.md](troubleshooting.md#logs-for-a-bug-report)). `1`: the package's own logs in the game's prefix. `2`: also Proton's log with the driver's lines, and the layer's log; the game runs slower | Reporting a problem |

**In the game's menu:** choose XeSS, and XeSS Frame Generation, when the menu has them. If it has no XeSS Frame Generation, choose FSR and FSR frame generation: with `XESS=auto` they run on XeSS. If the game has FSR 3.1+ upscaling and no frame generation an Intel GPU can use, choose FSR upscaling; `XESS_FG=<n>` next to `XESS=auto` then adds XeSS frame generation.

Keep a frame rate limiter on (the game's own or gamescope's) when using frame generation so generated frames reach the screen evenly, and run in windowed or borderless mode (XeSS-FG refuses exclusive fullscreen). Frames above the display's refresh rate are not shown ([frame-generation.md](frame-generation.md#the-displays-limit)). With gamescope's limiter or V-Sync in the game, add `XESS_LATENCY_FRAMES=off` for a game's own XeSS frame generation ([What Is On by Default](#what-is-on-by-default)).

**Game files.** This is about `XESS=auto`, `OFLOW_FG=1`, and the options under [Choosing the Route Yourself](#choosing-the-route-yourself). These options change or add DLLs in the game's folder while it runs. A game with anti-cheat can see that as tampering and refuse to start, or flag the account in online play: do not use them in online games that use anti-cheat. `XESS_FG`, `XESS_LL`, `XESS_LATENCY_FRAMES`, and `XESS_LOG` change no game files.

`XESS=auto`, `XESS_LL`, and `XESS_LOG=2` came with release 20261115, as did `XESS=auto_off`, `FSR_FG=inject` without `FSR=xess`, and the hook's log.

### What `XESS=auto` Chooses

First, the game's own XeSS is looked after, exactly as [`XESS=latest`](#choosing-the-route-yourself) does it: older XeSS libraries, the D3D11 bridge, the Vulkan wrapper. Then the hook takes the first line below that fits what the game's folder holds:

| The game's folder holds | What happens | The same as |
|---|---|---|
| `libxess_fg.dll`: the game ships XeSS frame generation | Nothing more. The game's own XeSS is the route, and its FSR is left alone | `XESS=latest` |
| No `libxess_fg.dll`, but FSR 3.1+ frame generation (`amd_fidelityfx_framegeneration_dx12.dll`, or the single `amd_fidelityfx_dx12.dll` of FSR 3.1.0 to 3.1.3) | The game's FSR upscaling runs on XeSS super resolution and its FSR frame generation on XeSS frame generation | `XESS=latest FSR=xess` |
| No `libxess_fg.dll`, and of FSR 3.1+ only the upscaler (`amd_fidelityfx_upscaler_dx12.dll`) | The game's FSR upscaling runs on XeSS super resolution. If the launch options ask for frame generation (`XESS_FG=<n>`, or `OFLOW_FG=1`), XeSS frame generation is added to it | `XESS=latest FSR=xess`; with frame generation asked for, `XESS=latest FSR=xess FSR_FG=inject` |
| Neither | Nothing more | `XESS=latest` |

* **The game's own XeSS frame generation comes first.** What a game hands to FSR is not always what XeSS works best with, so a game that ships both is left on its own XeSS ([frame-generation.md](frame-generation.md#3-fsr-31-on-xess-fsrxess-and-fsr_fgxess)). A game can ship XeSS frame generation and still not offer it in its menu (such as Resident Evil Requiem); nothing in its folder tells such a game from one that does. For it, add `FSR=xess` ([below](#when-something-does-not-work)).
* **A route in the launch options decides.** With `FSR=xess`, `FSR_FG=xess`, or `FSR_FG=inject` next to `XESS=auto`, that route is used, and the game's own XeSS is still looked after.
* **Optical flow is the last resort.** `OFLOW_FG=1` next to `XESS=auto` is used only in a game of the last line; in the others it is left out, because the game's own motion vectors are better. `XESS=auto OFLOW_FG=1 %command%` can therefore be used without knowing what a DX12 game ships. Without `OFLOW_FG=1`, `XESS=auto` never uses optical flow.
* **The injected frame generation needs to be asked for.** It cannot be switched off in the game's menu, so the third line adds it only with `XESS_FG=<n>` or `OFLOW_FG=1`.
* **What it chose** is in the hook's log, `~/.cache/xess-xmx/hook-<appid>.log`, with the reason and every file it replaced ([How the Options Are Applied](#how-the-options-are-applied)).

A game with DLSS only, or with FSR 2 or FSR 3.0 (which have no FidelityFX DLLs to replace), is a game of the last line. XeSS frame generation runs on D3D12 only, so `XESS_FG` and `OFLOW_FG=1` do nothing in a D3D11 or Vulkan game.

---

## When Something Does Not Work

See [troubleshooting.md](troubleshooting.md) for symptoms that are not about a launch option, and for collecting logs.

| What you see | Launch option | What it does |
|---|---|---|
| With `XESS=auto`, the game's menu has no XeSS Frame Generation entry, and the hook's log says `the game ships XeSS frame generation` (such as Resident Evil Requiem) | `FSR=xess %command%`, with or without `XESS=auto` | Runs the game's FSR upscaling and frame generation on XeSS although the game ships XeSS frame generation of its own. Choose FSR and FSR frame generation in the menu |
| With `XESS=auto`, an FSR entry of the game's menu runs on XeSS, and you want the game's own FSR | `XESS=latest %command%` | Only the game's own XeSS libraries are looked after. FSR is not touched |
| With `XESS=auto` or `XESS=latest`, the game's launcher reports changed or missing files and checks them again at every start (such as Wuthering Waves, whose XeSS needs no launch option) | No `XESS=auto` for this game; `XESS=auto_off %command%` where `XESS=auto` is set for every game | The hook then changes no file of this game. The launcher had found the links the hook puts in place of the game's libraries while it runs |
| A Vulkan game with XeSS stays on DP4a with `XESS=auto` | `XESS=auto XESS_VK=1 %command%` | Forces the Vulkan part on, for a game whose executable loads `vulkan-1.dll` at run time rather than importing it in its PE header |
| A game that does not use Vulkan misbehaves with `XESS=auto`, and a `vulkan-1.dll` link is next to its executable while it runs | `XESS=auto XESS_VK=0 %command%` | Turns the Vulkan part off |
| The game offers FSR in its menu only on AMD GPUs (such as Wuthering Waves, which should rather use its own XeSS) | `FSR_VENDOR=amd`, next to `FSR=xess` or `FSR_FG=xess`, or where `XESS=auto` runs FSR on XeSS | Adds `dxgi.customVendorId = 1002` to `DXVK_CONFIG` so DXVK reports an AMD GPU to the game, while the package's DLLs still report Intel's `0x8086` vendor ID to XeSS-FG and XeLL |
| 30 fps with frame generation until the pause menu is opened and closed, in a game other than Wuthering Waves | `IGDEXT_XELL_FIXCAP=1 %command%` | Applies the XeLL 30 fps frame-cap fix (ignoring a non-zero cap set within 1.5 s of enabling frame generation) in this game. It is on by default for Wuthering Waves only |
| A rendering bug or crash on Mesa 26.3 only | `MESA=26.1 %command%` (please report it) | Runs this game on the package's patched Mesa 26.1.2 driver ([The Driver for One Game](#the-driver-for-one-game)). `INTEL_DEBUG=no-jay %command%` tells whether Mesa 26.3's Jay compiler is the cause: it compiles the game's own shaders with the older `brw` compiler (XeSS is not affected) |
| A game looks or runs differently on a 26.3.2 driver since an update from release 20261207 or older: other graphics options, a new rendering problem, a lower frame rate | One of the lines in [Mesa's Per-Game Defaults](#mesas-per-game-defaults) | Sets one option back that the 26.3.2 drivers now take from Mesa 26.3.2's own list. Before, they took Mesa's per-game options from the system's `drirc` files, which on SteamOS are those of Mesa 26.1.2 |
| A game needs Mesa's own workaround that hides the Intel GPU from it | `force_vk_vendor=-1 %command%` | Restores Mesa's per-game entry for this game ([Mesa's Per-Game Defaults](#mesas-per-game-defaults)), hiding the Intel Vulkan vendor ID. XeSS then runs on DP4a. `install.sh` sets `force_vk_vendor=0` for the whole session, and `enable.sh` for the games started through `xmx-launch.sh` (in `~/.config/xess-xmx.conf`), so that games see the Intel GPU; with `xmx-launch.sh`, put the option before the wrapper: `force_vk_vendor=-1 /path/to/xmx-launch.sh %command%` ([troubleshooting.md](troubleshooting.md#the-game-sees-no-intel-gpu)) |
| You want to know whether the XMX path is the cause of a problem | `XESS=dp4a %command%` | Sets `IGDEXT_FORCE_FALLBACK=1` so the shim declines Intel's extension: XeSS super resolution runs on DP4a and XeSS frame generation on its generic path (2x only) |
| A D3D12 game on an Xe3 or Xe2 GPU in perf or stock mode shows flicker, wrong shading, or geometry, textures or generated frames that lag a frame behind (please report it) | `XMX_LAYER_FSR=app XMX_LAYER_FILL=off XMX_LAYER_SUBMIT_BARRIER=keep %command%`, then one of the three at a time | The package's Vulkan layer then passes every pipeline, buffer fill and queue submission of vkd3d-proton on as it is. Otherwise it changes the three for speed ([What Is On by Default](#what-is-on-by-default)). Tells whether one of them is the cause, and which; the layer reads the variables inside the game's process, so they work with and without the Proton hook |
| With frame generation and V-Sync in the game, or SteamOS's frame limiter, the game answers later than before | `XESS_LATENCY_FRAMES=off %command%` | Gives the swap chain of a game's own XeSS frame generation vkd3d-proton's frame latency of 3 back. The larger one that is the default lets more images wait for the display where the display limits the frame rate ([frame-generation.md](frame-generation.md#the-swap-chain-under-frame-generation-xess_latency_frames)) |
| On Xe3, a D3D12 game shows wrong shading, flicker or missing surfaces, or hangs, since the package's driver with the performance series became the session's (please report it) | `MESA=stock-26.3.2 %command%`; if that helps, one half at a time: `anv_promote_cbv_to_push_buffers=false %command%`, `anv_shader_tune_defaults=false %command%` | On Xe3 the session's driver compiles a D3D12 game's shaders with this project's performance series ([What Is On by Default](#what-is-on-by-default)). `MESA=stock-26.3.2` runs the game on the package's unpatched Mesa 26.3.2; the two others keep the driver and turn off one half of the series each (the first also Mesa's own promotion of the constants, which the unpatched driver keeps). The game compiles its shaders again after each change |
| `XESS=auto` changes nothing, and `~/.cache/xess-xmx/hook-<appid>.log` gets no new lines | | The game runs on a Proton without the hook ([How the Options Are Applied](#how-the-options-are-applied)) |

---

## Advanced

### Choosing the Route Yourself

`XESS=auto` picks one of these. Each can also be set by itself, and then decides.

| Launch option | What it does | When |
|---|---|---|
| `XESS=latest %command%` | Runs the game with the XeSS libraries of Intel's XeSS SDK 3.0.2 in place of its older ones. The SDK files are in `xess/`, fetched by `install.sh` / `tools/get-xess.sh` (XeSS 2.0.2.68, XeSS-FG 1.3.1.78, XeLL 1.3.2.10). For a **D3D11** game, replaces `libxess_dx11.dll` with the package's D3D11-on-D3D12 bridge (`dx11bridge/libxess_dx11.dll`, [games.md](games.md#xess-in-a-d3d11-game)). For a **Vulkan** game, places the package's `vulkan-1.dll` (`vkwrap/`) next to the executable and enables the layer so XeSS runs on XMX on the Xe3 GPUs of `layer/gpu-ids.txt`, and on its Xe2 GPUs in perf or stock mode; on other GPUs with XMX, and on Xe2 in patched mode, `vulkan-1.dll` hands the kernels to the patched driver (untested there) ([games.md](games.md#xess-in-a-vulkan-game)). FSR is never touched | You want the game's own XeSS and nothing else |
| `FSR=xess %command%` | Runs the game's FSR 3.1+ upscaling on XeSS super resolution (`amd_fidelityfx_upscaler_dx12.dll`) and its FSR frame generation on XeSS frame generation (`amd_fidelityfx_framegeneration_dx12.dll`); combine with `XESS_FG=<n>` for multi-frame generation ([frame-generation.md](frame-generation.md#3-fsr-31-on-xess-fsrxess-and-fsr_fgxess)) | A game whose own XeSS frame generation is not offered in its menu. If a game has native XeSS that works, use that instead; translating FSR can flicker more |
| `FSR_FG=xess %command%` | Runs only the game's FSR 3.1+ frame generation on XeSS frame generation; keeps the game's own FSR upscaling. `XESS=auto` never picks this | You want to keep the game's native FSR upscaler |
| `FSR_FG=inject %command%` | Injects an XeSS-FG swap chain (`dxgi.dll` + `ffx_xefg_bridge.dll`) into a game with FSR 3.1+ upscaling and no FSR frame generation, fed from the game's FSR upscaler, which runs on XeSS for it: the same as `FSR=xess FSR_FG=inject`. Choose FSR upscaling in the game; the HUD is interpolated too ([frame-generation.md](frame-generation.md#4-a-game-with-fsr-upscaling-and-no-fsr-frame-generation-fsr_fginject)) | A game whose frame generation is NVIDIA DLSS-G only, such as Forza Horizon 6 |
| `OFLOW_FG=1 %command%` | Without `XESS=auto`: optical-flow frame generation whatever the game ships ([Common](#common)). Left out next to `FSR=xess` or `FSR_FG` | A DX12 game with neither XeSS frame generation nor FSR 3.1+ |
| `XESS=auto_off %command%` | No `XESS=auto` for this game. It turns nothing else off: XeSS, `XESS_FG`, and the other options work as without it | You have set `XESS=auto` for every game ([below](#the-same-options-for-every-game)), and one game should be left alone |

While the game runs, each `libxess.dll`, `libxess_fg.dll`, and `libxell.dll` in the game folder is compared with the SDK's. If it is older, it is renamed to `<name>.xmx-orig` and replaced by a link to a copy of the SDK's file made for that run (in `~/.cache/xess-xmx/xess-swap/`; a launcher that repairs the game folder through the link then cannot delete the package's file). Files as new as or newer than the SDK's are left alone. Every `libxess_dx11.dll` is replaced by `dx11bridge/libxess_dx11.dll` regardless of its version (with the SDK's `libxess.dll` added next to it if missing). The FidelityFX DLLs are replaced the same way. When the game exits (or on the next start of any game if this one was killed outright), the originals are put back so Steam updates and file verification see the unmodified game ([games.md](games.md)).

### The Driver for One Game

See [drivers.md](drivers.md) for the drivers in the package and how to switch the default across all games (`tools/switch-driver.sh`, `XMX_DRIVER`), and [install.md](install.md) for the full details of `xmx-stock.sh`.

| Launch option | What it does | When |
|---|---|---|
| `MESA=26.1 %command%` | Runs this game on the package's patched Mesa 26.1.2 driver | A game misbehaves on Mesa 26.3 only (please report it) |
| `MESA=26.3 %command%` | Runs this game on the package's patched Mesa 26.3 driver | You changed the default to 26.1 and one game should keep 26.3, or in perf or stock mode (Xe3, Xe2) you want to compare the patched 26.3 driver against the session's |
| `MESA=stock-26.3.2 %command%` | Runs this game on the package's unpatched Mesa 26.3.2 driver, with the layer | On Xe3, where the session's driver has the performance series ([drivers.md](drivers.md#the-performance-series-perf-mode)): a game misbehaves there, or you want to compare (please report it) |
| `MESA=perf-26.3.2 %command%` | Runs this game on the package's Mesa 26.3.2 with the performance series, with the layer | The session is in stock mode (Xe2, or `XMX_DRIVER=stock`) and one game should get the series |
| `/path/to/package/xmx-stock.sh %command%` | Runs this game on your distribution's own unpatched Mesa ANV (Intel's Vulkan driver) with the package's Vulkan layer `VK_LAYER_XESS_xmx` (`layer/`), which injects the XMX (Xe Matrix Extensions) kernels from outside the driver; the session's default driver stays in place for every other game | You want to keep your distribution's own Mesa for that game, or test the layer against the patched driver. The layer supports the Xe3 and Xe2 GPUs of `layer/gpu-ids.txt` (every kernel at 128 GRF; Xe2 untested on real hardware) on Mesa 26.1, 26.3, and 27.0 (SteamOS ships 26.1.2); with another Mesa version or GPU, XeSS runs on DP4a (dot-product fallback) |
| `INTEL_DEBUG=no-jay %command%` | Compiles the game's own shaders on Mesa 26.3 with the older `brw` compiler instead of `Jay` (XeSS is not affected) | A rendering bug or crash that goes away with `MESA=26.1`: tells whether Jay is the cause |

`MESA` takes a version or a prefix of one (`26.1`, `26.3`, `26.1.2`, `stock-26.3.2`, `perf-26.3`). An unknown version falls back to the patched driver that `lib/active` names (`tools/switch-driver.sh`), also in a perf-mode or stock-mode session, and prints `xess-xmx: MESA=...: no such driver` to the game's stderr.

`xmx-stock.sh` is a command wrapper, not a variable, because it must rewrite `VK_DRIVER_FILES` before Steam's runtime container (`pressure-vessel`) starts. Put variables before the wrapper:

```sh
XESS=auto /path/to/package/xmx-stock.sh %command%
```

With a distribution's Mesa 26.3 or newer, put `XMX_LAYER_FSR=app` there too: such a Mesa lacks the package's fix for a GPU hang that the layer's per-pixel shading rate, on by default for D3D12 games, can set off ([install.md](install.md#using-the-systems-own-driver-for-one-game-xmx-stocksh)).

If the layer files or a 64-bit system Intel ICD (Installable Client Driver) are missing, `xmx-stock.sh` logs a line to Steam's output and starts the game unchanged on the session's driver. On the Xe3 and Xe2 GPUs of `layer/gpu-ids.txt`, that is the package's own driver + layer (perf or stock mode). Otherwise it is the patched driver. `MESA` has no effect when using `xmx-stock.sh`. To use a custom unpatched Intel ICD JSON file instead of the system's, set `XMX_STOCK_ICD=<json>[:<json>]` before the wrapper. For the layer's own switches, see [layer/README.md](../layer/README.md) and [dev/debugging.md](dev/debugging.md).

### Mesa's Per-Game Defaults

Mesa keeps a list of options that it turns on for single engines and games (`driconf`). Every driver of the package has the list of its own Mesa version built in. It reads no `drirc` file: not the system's `/usr/share/drirc.d`, not `/etc/drirc` or `~/.drirc`, and not a folder named by `DRIRC_CONFIGDIR`. To change an option for one game, put it into the game's launch options by its name: the variable wins over the built-in entry. An option you had in `~/.drirc` goes there too. An option that is on or off takes `true` or `false`, nothing else.

Up to release 20261207 the drivers read the system's files. On SteamOS these are Mesa 26.1.2's, so both 26.3.1 drivers ran without the entries Mesa added in 26.2 and 26.3. Now they apply them, as a system's own Mesa 26.3.2 does, except five entries for RE Engine games that the package leaves out (below). These lines set them back for one game:

| Launch option | What it does | When |
|---|---|---|
| `anv_enable_fully_covered=false %command%` | The driver reports conservative rasterization without the fully-covered input, as before. vkd3d-proton then offers the game Direct3D 12 feature level 12_1 at most; with the option on it can offer 12_2 | A D3D12 game that shows other graphics options, or has a new rendering problem, on a 26.3.2 driver since the update |
| `anv_promote_cbv_to_push_buffers=false %command%` | The driver loads the game's constant buffers as before, without turning them into push buffers | A D3D12 game with a lower frame rate or a new rendering problem on a 26.3.2 driver since the update |
| `anv_disable_jay=false anv_emulate_divergent_barriers=false %command%` | Compiles the game's shaders with Jay and without Mesa's workaround for these games, as before on SteamOS. Set both: with the first alone the game stops at startup, because Jay cannot compile the workaround | Monster Hunter Stories 3 and its trial version. Mesa 26.3.2 compiles them with `brw` and with a workaround for a shader that these games choose when they see no Intel GPU. For comparing the two, or if the game ran better before |
| `anv_disable_jay=true anv_emulate_divergent_barriers=true %command%` | Compiles the game's shaders with `brw` and Mesa's workaround, as a system's own Mesa 26.3.2 does | Resident Evil Requiem and its demo, Pragmata and Pragmata Sketchbook, Dragon's Dogma 2: Mesa's entries for them are a workaround until XeSS is shimmed and the Intel GPU shown, which the package does, so it leaves them on Jay ([dev/building.md](dev/building.md#0009-anv-re-engine-games-keep-jaypatch-2632-also-in-the-unpatched-driver); Resident Evil Requiem on an Arc B390: 5% more frames than with `brw`). For a game that hides the vendor id on purpose (`force_vk_vendor=-1`), or for comparing |
| `anv_disable_jay=false %command%` | Jay in place of `brw` | 3DMark Wild Life Extreme, which Mesa 26.3.2 compiles with `brw` |

The other entries that the 26.3.2 drivers now apply are workarounds for single games (The Witcher 3 with ray tracing, Indiana Jones and the Great Circle, Hitman 2, Split Fiction, Project Wingman, The Last of Us Part II Remastered, X-Plane 12, games on Unreal Engine 5.8) and two optimizations (Mount & Blade, Blender). The patched Mesa 26.1.2 driver has Mesa 26.1.2's list, which is what it read on SteamOS before; on a distribution with a newer Mesa it read that Mesa's files.

### Tuning

| Launch option | What it does | When |
|---|---|---|
| `IGDEXT_XELL_CAP=<us> %command%` | Instead of the low latency's wait, raises `minimumIntervalUs` to at least `<us>` microseconds per displayed frame when the game calls `xellSetSleepMode`. Valid values: `1` to `1000000`; `0` = off. Any other value turns both off. If a game never calls `xellSetSleepMode`, no cap is applied. It has no short name; `XESS_LL` does not take a number | Locking a steady fixed frame rate through XeLL |
| `XESS_LATENCY_FRAMES=<n> %command%`, `IGDEXT_XEFG_SWAPCHAIN_IMAGES=<n> %command%` | The frame latency (`1` to `16`) and the images (`3` to `8`) of vkd3d-proton's swap chain under XeSS frame generation, by hand, on every path. By default a game's own XeSS frame generation gets the Presents per rendered frame + 2 (`6` at 4x) and 5, in place of vkd3d-proton's 3 and 3; `off` (or `0`) turns each off ([What Is On by Default](#what-is-on-by-default), [frame-generation.md](frame-generation.md#the-swap-chain-under-frame-generation-xess_latency_frames)) | Trying another number; the FSR routes or `OFLOW_FG`, where neither is automatic |
| `FFX_XEFG_HUDLESS=0`, `FFX_XEFG_HDR10=1`, `FFX_XESS_QUALITY=<n>`, `FFX_XEFG_CAP=...` | What the FSR routes and optical flow hand to XeSS, and optical flow's frame cap ([frame-generation.md](frame-generation.md#6-logs-and-configuration-variables)) | A game where FSR runs on XeSS, or with `OFLOW_FG=1` |
| `XESS_HEAP=1 %command%` | vkd3d-proton runs this game in its descriptor heap mode (`VK_EXT_descriptor_heap`, its default from 3.2 on), which the package otherwise turns off: the hook takes the extension out of `VKD3D_DISABLE_EXTENSIONS` for this game, and the layer serves XeSS's kernels in that mode too. Off by default. On an Arc B390 with Wuthering Waves (XeSS SR + FG 4x) the game took about 3% less CPU time per rendered frame (measured at a capped frame rate, so that both modes rendered the same frames), and XeSS's kernels about 2-4% more GPU time (their bindless form); the frame rate can only gain where the CPU holds it. In that mode the first two of the layer's defaults do not act, and their GPU time saving is lost ([What Is On by Default](#what-is-on-by-default)). Only for the layer on a Mesa without the XMX patches (perf and stock mode, also `xmx-stock.sh`): on the package's patched driver (patched mode, or `MESA=26.3`) the extension stays off, as that driver binds XeSS's kernels in vkd3d-proton's classic descriptor heap only, and the hook's log says so. If the layer cannot serve one of the game's kernels in that mode (its log: `kernel ... (heap mode): not replaced`, or a failed compile), XeSS runs on DP4a in this game from the next start on for as long as `XESS_HEAP=1` is set; without the option the game is back on XMX ([troubleshooting.md](troubleshooting.md), "DP4a after a failed compile"). `XESS_HEAP=0`, or none: as without it | A game whose frame rate the CPU holds, on Xe3 or Xe2 in perf or stock mode |

Every other switch of the package is for debugging: [dev/debugging.md](dev/debugging.md).

### What Is On by Default

Six things meant to raise the frame rate of a D3D12 game with XeSS frame generation are on without a launch option. Each has a switch of its own that turns it off, for comparing or when something looks wrong.

**Measured 2026-12-08, Wuthering Waves, XeSS SR + FG 4x, Arc B390, 144 Hz panel** ([performance.md](performance.md), section 4): with the first five (the sixth and the seventh were measured on their own, see their rows), 173.8 and 170.2 fps by day against 164.1–164.3 without them, and 155.1 and 156.5 fps at night against 150.7–152.3, at the same latency (33–37 ms by day, 38–43 ms at night). These frame rates are above the panel's refresh rate, where more frames are rendered but not more are shown ([frame-generation.md](frame-generation.md#the-displays-limit)).

| On by default | What it does | Measured (as above) | To turn it off |
|---|---|---|---|
| Fragment shaders per pixel | vkd3d-proton asks for a shading rate that can change with every draw, and Mesa 26.3 then compiles every fragment shader of the game in a slower form, also for a game that never changes the rate. The package's Vulkan layer creates the game's pipelines for the plain rate, one shading per pixel, and keeps the game's own form ready for the moment another rate is set: variable rate shading still works | 3.0% less GPU time in the game's graphics pipelines (measured with the shading rate extension off); with this mode itself 1.7% more frames a second (three pairs of runs, ±1.5%). The game never set another rate | `XMX_LAYER_FSR=app %command%` |
| Buffer clears by a compute shader | XeSS frame generation clears two buffers of 8.2 and 4.6 MB before every generated frame. Mesa's Intel driver clears a buffer by drawing a rectangle over it; the layer does clears of 64 KiB and more with a compute shader of its own | A clear of 8.2 MB in 12.9 us in place of 120.4 us; in the game 0.6 ms less GPU time per rendered frame | `XMX_LAYER_FILL=off %command%` |
| One kernel submission per `ExecuteCommandLists` | vkd3d-proton ends every submission with a command buffer that holds nothing but a barrier, and the driver hands that to the kernel as a second batch. On the xe kernel driver the kernel's own cache flushes around every batch do what that barrier asks for, so the layer leaves it out where it ends a submission | 20.9 us less per submission, about 0.2 ms per rendered frame | `XMX_LAYER_SUBMIT_BARRIER=keep %command%` |
| Five swap chain images under XeSS frame generation | With frame generation above the display's refresh rate, vkd3d-proton's three swap chain images are not enough: it waits for a free one, and the game waits behind it | By day, where the display limited: the whole of the gain of the last two | `IGDEXT_XEFG_SWAPCHAIN_IMAGES=off %command%` |
| A swap chain frame latency that fits the multiplier | vkd3d-proton lets no more than two Presents be unfinished, which is less than one rendered frame at 3x and 4x: the game waits while the GPU has nothing to do. The swap chain that XeSS frame generation creates gets the Presents per rendered frame + 2 (`6` at 4x) | At night, where the GPU limited: 3 to 4% more frames a second, together with the three above | `XESS_LATENCY_FRAMES=off %command%`; do that with V-Sync in the game or SteamOS's frame limiter |
| No staggered submissions in vkd3d-proton (`VKD3D_CONFIG=no_staggered_submit`) | XeSS frame generation creates a D3D12 queue of its own. Mesa's Intel driver offers two graphics queues, and vkd3d-proton puts that queue on the same Vulkan queue as the game's, and then submits the game's command lists one at a time, each after the previous one has finished, so that the other queue's work can go in between (its staggered submissions, meant for FSR 3 frame generation on drivers with a single graphics queue): the GPU idles about 1 ms per Present. The hook turns them off | Cyberpunk 2077, XeSS-FG 3x, Arc B390 at 27 W: 133.5–134.0 fps against 126.3–127.5 (+5.3%), at the same latency (34.3–35.1 ms against 35.0–36.4). Forza Horizon 6 with `FSR_FG=inject`: the same frame rate, GPU frame rate and latency. Where the GPU limits, 1–2% fewer frames: Resident Evil 4 with `OFLOW_FG=1` at 25 W. Without frame generation no change ([performance.md](performance.md#vkd3d-protons-staggered-submissions)) | `VKD3D_CONFIG= %command%` (empty) |
| A Vulkan queue for each D3D12 direct queue (`ANV_QUEUE_OVERRIDE=gc=4`) | Mesa's Intel driver offers two graphics queues, and vkd3d-proton puts every D3D12 direct queue on one of them. A game with more direct queues than two has the work of one wait on the GPU behind the other's, and where the game waits for results it reads back in the middle of its frame, the GPU stands idle. Four graphics queues give each direct queue a Vulkan queue of its own | Death Stranding 2 (three direct queues), its own XeSS-FG 3x, Arc B390 at 27 W: 72.4–72.6 fps against 63.3–63.5 (+14.4%), latency 44 ms against 49.5 ms. Six other games within 2%. With the GPU's own time slice of 1 ms Forza Horizon 6's latency rises and Wuthering Waves' 1% lows fall; the perf driver gives the game's queues 5 ms, and there they do not ([performance.md](performance.md#four-graphics-queues-anv_queue_overridegc4)) | `ANV_QUEUE_OVERRIDE= %command%` (empty) |

* **Where the first three act:** in a D3D12 game on the package's Vulkan layer, which is the session's default on the Xe3 and Xe2 GPUs of `layer/gpu-ids.txt` (perf and stock mode) and what `xmx-stock.sh` uses (with a distribution's Mesa 26.3 or newer, turn the first off there: `XMX_LAYER_FSR=app`, see [install.md](install.md#using-the-systems-own-driver-for-one-game-xmx-stocksh)). The third needs the xe kernel driver of a 7.3 kernel and Mesa 26.3.0, 26.3.1 or 26.3.2. The second turns itself off in vkd3d-proton's descriptor heap mode (`XESS_HEAP=1`), where the first changes no pipeline either. In patched mode the layer is not loaded and nothing changes. With `MESA=26.3` or `MESA=26.1` in a perf-mode or stock-mode session the layer stays loaded next to the package's patched driver: there the three are off by default, because they were not tested on that driver, and `XMX_LAYER_FSR=fixed`, `XMX_LAYER_FILL=cs` and `XMX_LAYER_SUBMIT_BARRIER=drop` turn them on (the third only with `MESA=26.3`).
* **By default only for vkd3d-proton.** The layer is loaded into every Vulkan program of the session. The first two were measured and tested on a device under vkd3d-proton only, so without their variables they act only for a program whose Vulkan engine name is `vkd3d`; `XMX_LAYER_FSR=fixed` and `XMX_LAYER_FILL=cs` turn them on for a program of any engine. The third is for vkd3d-proton alone. The layer reads the three variables inside the game's process, so they work with and without the Proton hook.
* **Where the fourth and fifth act:** for a game's own XeSS frame generation, not on the FSR routes or with `OFLOW_FG`; the frame latency only while the low latency is on. What each costs, and the numbers by day and at night, are in [frame-generation.md](frame-generation.md#the-swap-chain-under-frame-generation-xess_latency_frames).
* **Where the sixth acts:** in every game the Proton hook starts while the package's driver or layer is on, in perf, stock and patched mode and with `xmx-stock.sh`; a game without XeSS frame generation runs as before. The vkd3d-proton of Proton Experimental and GE-Proton turns the staggered submissions off by itself in Unreal Engine games, e.g. Wuthering Waves, so nothing changes there. A game the GPU limits gains nothing and runs 1–2% slower, the GPU clocked a little lower at the same power (Resident Evil 4 with `OFLOW_FG=1`): `VKD3D_CONFIG= %command%` turns the setting off for such a game. A `VKD3D_CONFIG` of your own in the launch options gets `no_staggered_submit` added; without the hook, put `VKD3D_CONFIG=no_staggered_submit` in the launch options.
* **Where the seventh acts:** as the sixth, in every game the Proton hook starts while the package's driver or layer is on. It ends the staggering of the sixth as well, and the sixth still counts where an `ANV_QUEUE_OVERRIDE` of the launch options keeps fewer queues. A game with two direct queues or fewer (its own and frame generation's) has a Vulkan queue for each already and runs within 2% of before; Forza Horizon 6, held by its CPU render thread, gains 2% while its GPU frame rate is 5% lower. With four queues a game's frame and the frame generation's work are hardware contexts side by side on the render engine, and the GPU's scheduler switches between them after a time slice of 1 ms: with that, Forza Horizon 6's latency is 6–8 ms higher (with a faster CPU profile) and Wuthering Waves keeps its frame rate with lower 1% lows. The perf driver, the default on Xe3, gives the render and compute queues of vkd3d-proton 5 ms (`anv_xe_timeslice_us`, [patches/mesa-26.3-perf](../patches/mesa-26.3-perf/README.md)), and with it Forza Horizon 6's latency is 5–6 ms lower than with two queues and Wuthering Waves' 1% lows are about as before; the stock and patched drivers keep 1 ms. `ANV_QUEUE_OVERRIDE= %command%` keeps the driver's two graphics queues for a game. An `ANV_QUEUE_OVERRIDE` of your own in the launch options stays as it is; without the hook, put `ANV_QUEUE_OVERRIDE=gc=4` in the launch options of a game like Death Stranding 2.
* **The first start after the update** compiles the game's graphics pipelines once more, with the stutter of a first start: the pipelines for the plain rate are new to Mesa's shader cache.
* **In the logs.** With `XESS_LOG=2` the layer's log has one line per Vulkan device that says which of its three are on and why, `modes: fsr fixed (the default for engine vkd3d), fill cs (the default for engine vkd3d), submit drop (the default for engine vkd3d)`, and their counters every 10 s. With `XESS_LOG=1`, `C:\igdext_xefg.log` in the game's prefix has a `swap chain images:` and a `swap chain latency:` line for each swap chain that XeSS frame generation creates.

**On Xe3 the session's driver also compiles a D3D12 game's shaders for less GPU time** (`perf` mode: Mesa 26.3.2 with this project's performance series, [drivers.md](drivers.md#the-performance-series-perf-mode)). The driver reads these switches inside the game's process, so they work with and without the Proton hook, and a change of one compiles the game's shaders again once.

| On by default in `perf` mode | Measured 2026-12-08 on Mesa 26.3.1, Wuthering Waves, XeSS SR + FG 4x, Arc B390 | To turn it off |
|---|---|---|
| The game's constants handed to its shaders with the draw, in place of reads from memory: Mesa 26.3.2 does this for vkd3d-proton by itself, in the unpatched driver too, and the series refines it | 2.2% less GPU time in the game's graphics pipelines; 5 to 7.6% less per call in its largest compute shader. Measured against no promotion at all; against the unpatched driver as it is now, only the refinements are the series' own, and they were not measured by themselves | `anv_promote_cbv_to_push_buffers=false %command%` (Mesa's own promotion included) |
| Shorter code for packing and for index arithmetic, and more compiles for smaller register files where they fit | Packing: 6.1% less per call in the largest pass of XeSS frame generation that Mesa compiles. The two others were on in every run of the whole set and were not measured by themselves | `anv_shader_tune_defaults=false %command%` (also turns off the next row) |
| No 32-wide variant for fragment shaders that write several render targets | 6.4% less GPU time in the pipelines of that kind | `INTEL_JAY_NO_SIMD32_MRT=0 %command%` |
| All of it, together with the layer's three modes | 3.2% (at night) to 5.1% (by day) less GPU time per present, against a driver that did not promote the constants either | `MESA=stock-26.3.2 XMX_LAYER_FSR=app XMX_LAYER_FILL=off XMX_LAYER_SUBMIT_BARRIER=keep %command%`: the package's unpatched driver for this game, and the layer's modes off |

* **Only for vkd3d-proton**, like the layer's modes: another program compiles as on the unpatched driver, and so does a game whose shaders Mesa's compiler Jay does not compile (`INTEL_DEBUG=no-jay`, `anv_disable_jay=true`). On Xe2 the session's driver is the unpatched one, and these are off.
* **The first start on this driver** compiles all of the game's shaders once more, as after every driver update.

### The Same Options for Every Game

A variable in a file of your own in `~/.config/environment.d/` applies to every game of the session after the next login, and a game's launch options still override it. Use a file of your own, such as `~/.config/environment.d/60-xess-xmx-user.conf`: `install.sh` rewrites `50-xess-xmx.conf`.

```sh
XESS=auto
XESS_FG=3
```

With `XESS=auto` there, the hook looks at every game you start and changes files in the folders of those it finds a route for; mind the note about [game files](#common) and anti-cheat. `XESS=auto_off %command%` in a game's launch options leaves that game alone.

---

## How the Options Are Applied

`XESS_FG` and `MESA` are read inside the game's process, by `ControlLib.dll`, `igdext64.dll`, and the frame generation DLL, and by the package's driver. So are the `IGDEXT_*`, `FFX_XESS_*`, and `FFX_XEFG_*` variables (the package's DLLs), and `INTEL_DEBUG`, `force_vk_vendor`, and [Mesa's other options](#mesas-per-game-defaults) (Mesa). They work wherever the package is installed.

These options are handled by the Proton hook, which needs the system-wide install ([install.md](install.md)):

* `XESS`, `XESS_LL`, `XESS_ASYNC`, `XESS_LATENCY_FRAMES`, `XESS_HEAP`, and `XESS_LOG`
* `FSR`, `FSR_FG`, and `OFLOW_FG`
* their modifiers `XESS_VK` and `FSR_VENDOR`

`install.sh` puts a small `user_settings.py` into every Proton it can write to, which Proton runs before it starts a game (`tools/proton-hook.py`). If you already had a `user_settings.py` of your own, `install.sh` keeps it as `user_settings.user.py` next to it so your settings still apply. `XESS=dp4a`, `XESS_LL`, `XESS_ASYNC`, `XESS_LATENCY_FRAMES`, and `XESS_LOG` are shorthands for variables the package's DLLs read; any variable you set explicitly in the launch options wins over the variable a shorthand expands to.

The hook swaps files in the game's folder, which Steam gives it (`STEAM_COMPAT_INSTALL_PATH`). For a non-Steam game added as a shortcut, Steam may give none; the hook then uses the folder of the `.exe` the shortcut starts (and everything below it), so point the shortcut at the game's own executable. It refuses a folder that is too wide to touch (`/`, your home folder or one above it, the prefix's `windows` folder) and starts the game with its own libraries.

**The hook's log.** What the hook was started with and every line it prints are kept in `~/.cache/xess-xmx/hook-<appid>.log`: the route `XESS=auto` chose and why, each file it replaced, and that the game's own files are back. `<appid>` is the number Steam gives the game, the one in `~/steam-<appid>.log`; a game that Proton starts without one gets the name of its executable instead. The same lines go to Steam's own output (the user journal in SteamOS Game Mode: `journalctl --user | grep xess-xmx`), not to the file `PROTON_LOG=1` writes.

If you set `VKD3D_DISABLE_EXTENSIONS` in the launch options (it replaces the system-wide value), the hook adds the extensions the XMX kernels need (`VK_EXT_descriptor_buffer`, `VK_EXT_descriptor_heap`, `VK_KHR_present_wait2`) to your list while the package's driver or layer is active; your own entries stay. With `XESS_HEAP=1` (perf and stock mode) it takes `VK_EXT_descriptor_heap` out of the list instead.

**GE-Proton's own upgrades.** GE-Proton has variables of its own that bring newer upscaler libraries (`PROTON_XESS_UPGRADE=1`, `PROTON_FFX4_UPGRADE=1`, `PROTON_FFX3_UPGRADE=1`, `PROTON_USE_OPTISCALER=1`): its loader then takes its copies in place of a game's libraries of that name. They have not been tested together with the options of this page. When one of them is set and the hook has replaced files, its log says that those files may not be the ones the game loads.

### Without the Hook

With the per-game install (`enable.sh`, [install.md](install.md)), put the wrapper last, after your variables:

```sh
MESA=26.1 XESS_FG=3 /path/to/xess-xmx-linux/xmx-launch.sh %command%
```

With the per-game install (or on a root-owned distribution Proton where `install.sh` could not install `user_settings.py`), the hook's options are not available:

* Instead of `XESS=dp4a`, `XESS_LL`, `XESS_ASYNC`, `XESS_LATENCY_FRAMES`, and `XESS_LOG=1`, pass their underlying variables: `IGDEXT_FORCE_FALLBACK=1`, `IGDEXT_XELL_CAP=off` or `auto:<ms>`, `IGDEXT_XEFG_ASYNC=1` and `FFX_XEFG_ASYNC=1` (for `XESS_ASYNC=1`) or `FFX_XEFG_ASYNC=0` (for `XESS_ASYNC=0`), `IGDEXT_XEFG_LATENCY_FRAMES=off` or `<n>`, and the `IGDEXT_*` log variables with `XESS_FG_LOG=1` ([dev/debugging.md](dev/debugging.md)); instead of `XESS_HEAP=1` in a perf-mode or stock-mode session, `VKD3D_DISABLE_EXTENSIONS=VK_EXT_descriptor_buffer,VK_KHR_present_wait2`. With `xmx-stock.sh`, put `XESS_HEAP=1` in front of the wrapper instead: the wrapper reads it itself, and it adds `VK_EXT_descriptor_heap` back to a list without `XESS_HEAP=1`.
* vkd3d-proton's staggered submissions, which the hook turns off in every game ([What Is On by Default](#what-is-on-by-default)): `VKD3D_CONFIG=no_staggered_submit` in the launch options of a game with XeSS frame generation.
* The four graphics queues, which the hook asks for in every game: `ANV_QUEUE_OVERRIDE=gc=4` in the launch options of a game with more than two direct queues, such as Death Stranding 2.
* Instead of `FSR=xess` and `FSR_FG=xess`, run `tools/fsr-fg.sh` ([frame-generation.md](frame-generation.md)). Note that `tools/fsr-fg.sh all` only works on game folders that have the FSR frame generation DLL or the single `amd_fidelityfx_dx12.dll`. It refuses folders with only `amd_fidelityfx_upscaler_dx12.dll`.
* `XESS=auto`, `FSR_FG=inject`, `OFLOW_FG`, and the D3D11 and Vulkan parts of `XESS=latest` have no alternative without the hook. For old D3D12 XeSS, replace the DLLs by hand ([games.md](games.md#replacing-the-files-manually-without-the-hook)).

---

## Earlier Names

Every option of earlier releases works as it did. Where a shorter form exists now, the table names it.

| Option | Now also |
|---|---|
| `XESS=latest` | `XESS=auto` does the same and, in a game without XeSS frame generation, runs FSR 3.1+ on XeSS as well |
| `FSR=xess` | Chosen by `XESS=auto` in a game with FSR 3.1+ and no XeSS frame generation |
| `FSR=xess FSR_FG=inject` | `FSR_FG=inject` alone means the same. Chosen by `XESS=auto XESS_FG=<n>` in a game with an FSR 3.1+ upscaler and no frame generation beside it |
| `IGDEXT_XELL_CAP=off`, `IGDEXT_XELL_CAP=auto:<ms>` | `XESS_LL=off`, `XESS_LL=auto:<ms>`. If both names are set, `IGDEXT_XELL_CAP` decides |
| `XESS_LOG=1 PROTON_LOG=1 ANV_CM_DEBUG=1 XMX_LAYER_LOG=1` | `XESS_LOG=2` |
| `FSR_FG=xess`, `OFLOW_FG=1`, `FSR_VENDOR=amd`, `XESS=dp4a`, `XESS_VK`, `XESS_FG`, `XESS_LOG=1`, `MESA`, `xmx-stock.sh`, `xmx-launch.sh`, `INTEL_DEBUG=no-jay`, `force_vk_vendor=-1` | Unchanged |
| `IGDEXT_XELL_CAP=<us>`, `IGDEXT_XELL_FIXCAP=1` | Unchanged; now under [Tuning](#tuning) and [When Something Does Not Work](#when-something-does-not-work) |
| `IGDEXT_XELL_CHECK=0`, `IGDEXT_XELL_POLLS=0`, `IGDEXT_XELL_KEEPCAP=1` | Unchanged; they are for debugging and are listed in [dev/debugging.md](dev/debugging.md) |
| The `FFX_XESS_*` / `FFX_XEFG_*` switches | Unchanged; the ones that tune are in [frame-generation.md](frame-generation.md#6-logs-and-configuration-variables), all of them in [dev/debugging.md](dev/debugging.md) |
