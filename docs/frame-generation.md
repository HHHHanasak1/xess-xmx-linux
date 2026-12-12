# Frame Generation

Without Intel's driver extensions, **XeSS frame generation** (XeSS-FG, `libxess_fg.dll`) is limited to 2x (one generated frame per rendered frame) and runs on generic shaders. With this package, XeSS-FG runs on the GPU's **XMX** (Xe Matrix Extensions, hardware matrix engines) units and supports multi-frame generation.

This guide covers all four ways to run XeSS frame generation on XMX, how to set the frame multiplier, and how the low latency works:

* **The game's own XeSS-FG (`XESS_FG=<n>`, section 1):** Override the frame generation multiplier.
* **FSR 3.1+ games (`FSR=xess`, `FSR_FG=xess`, section 3):** Run a game's AMD FidelityFX Super Resolution (FSR) 3.1+ upscaling and frame generation on XeSS.
* **FSR 3.1+ upscaling games without FSR frame generation (`FSR=xess FSR_FG=inject`, section 4):** Inject an XeSS-FG swap chain fed by the FSR upscaler (for games where frame generation is NVIDIA DLSS-G only).
* **Any Direct3D 12 (DX12) game via optical flow (`OFLOW_FG=1`, section 5):** Run XeSS-FG at 2x using motion vectors computed from the final image (3x and higher are experimental).
* **Low latency (section 2):** One feature on all of these paths. It keeps frames from queueing.

With `XESS=auto` in a game's launch options, the Proton hook picks among the first three from what the game's folder holds ([launch-options.md](launch-options.md#what-xessauto-chooses)). This guide explains each of them, and the options that choose one by hand.

For internal implementation details of `ControlLib.dll`, the shim hooks, the FidelityFX translation DLLs, and optical flow, see [dev/how-it-works.md](dev/how-it-works.md). For what to use in a given game, see [games.md](games.md). For all launch options in one list, see [launch-options.md](launch-options.md).

---

## 1. Native XeSS Frame Generation and `XESS_FG` Multipliers

In a game with native XeSS frame generation, turn on XeSS frame generation in the game's graphics menu. If the game ships `libxess.dll` older than 2.0.2.68 or `libxess_fg.dll` older than 1.2 (such as Cyberpunk 2077), add `XESS=auto` to its Steam launch options so it uses Intel's XeSS SDK 3.0.2 libraries ([games.md](games.md)).

### Setting the Multiplier (`XESS_FG`)

Many games (such as Cyberpunk 2077) only offer 2x frame generation in their menus. Put `XESS_FG=<n>` in the game's Steam launch options to set a fixed multiplier, where `<n>` is the total number of frames shown per rendered frame (`2` = one interpolated frame, `3` = two, `4` = three):

```text
XESS=auto XESS_FG=4 %command%
```

* **2x to 4x (`XESS_FG=2`, `XESS_FG=3`, `XESS_FG=4`):** Matches the range of the frame generation override in Intel Graphics Software on Windows. To answer the override query of `libxess_fg.dll`, `install.sh` and `enable.sh` place `ControlLib.dll` into each prefix. The file goes to `C:\windows\system32\ControlLib.dll`. The DLL accepts `XESS_FG` up to `16` and reports anything above `4` as 4x.
* **A game to which DXVK reports an AMD GPU:** `libxess_fg.dll` asks `ControlLib.dll` only when the GPU reports Intel's vendor ID. Proton 11.0's DXVK reports an Intel GPU as AMD's to a game that loads XeSS before it creates its DXGI factory (such as Death Stranding 2), so `XESS_FG` above 2 would change nothing there. With `XESS_FG` set, the shim answers the GPU queries of `libxess_fg.dll` (1.3 and newer) and `libxell.dll` with Intel's vendor ID; the game itself still sees an AMD GPU. `IGDEXT_XEFG_VENDOR=0` turns this off.
* **5x and 6x (`XESS_FG=5`, `XESS_FG=6`):** `libxess_fg.dll` ignores `ControlLib.dll` overrides above 4x. So the shim (`igdext64.dll`) raises the maximum number of interpolated frames inside `libxess_fg.dll` at runtime. If verification through the public API fails, the game stays at 4x. Intel does not support more than 4x. Every step above 4x lowers the base rendered frame rate and adds input latency.
* **7x and 8x (`XESS_FG=7`, `XESS_FG=8`, experimental):** Raised the same way, capped at `8`. **Not recommended** because of the latency. All four multipliers (`5` to `8`) work and were tested in Cyberpunk 2077 and Wuthering Waves on an Arc B390.
* **In-game toggles:** You still switch frame generation on and off in the game's menu. In a game with its own multi-frame menu (such as Wuthering Waves, which offers 2x/3x/4x), `XESS_FG` takes precedence over the menu's number while still letting you turn frame generation off in the menu.
* **Fallback limit:** If the XMX path falls back to generic shaders (because the self-test failed or a kernel failed to compile), generic XeSS frame generation is limited to 2x. A game set to 3x or 4x will run at 2x until the XMX path works again.

### Display Mode and Frame Rate Limiters

* **Keep a frame rate limiter on:** Use the game's built-in limiter or gamescope's limiter regardless of the multiplier. Without a limiter, generated frames reach the screen unevenly, and those above the display's refresh rate are not shown at all ([below](#the-displays-limit)). With gamescope's limiter (SteamOS's frame limiter) or V-Sync in the game, add `XESS_LATENCY_FRAMES=off` for a game's own XeSS frame generation ([section 2](#the-swap-chain-under-frame-generation-xess_latency_frames)); with the game's own limiter that is not needed.
* **Use windowed or borderless fullscreen:** `libxess_fg.dll` refuses to interpolate when the swap chain is in exclusive fullscreen mode. Under SteamOS and gamescope, borderless fullscreen looks the same as exclusive fullscreen.

### The Display's Limit

A panel shows one image per refresh: 144 a second at 144 Hz. With frame generation a game can present more than that, and a frame counter then reads above the refresh rate, but the panel does not show more. gamescope takes the newest finished image at each refresh; an image that a newer one has replaced by then is never seen.

* **Above the refresh rate, a higher number is not more images on screen.** What it still says is that the game renders more frames, so the image shown at a refresh is a little newer.
* **A frame rate limiter at or below the refresh rate loses nothing you can see.** It keeps the generated frames evenly spaced and saves power, which is why the advice above stands.
* **Frame rates above the refresh rate say little about what the GPU saves.** Measured 2026-12-08, Wuthering Waves, XeSS SR + FG 4x, Arc B390, 144 Hz panel, at 150 to 174 presents a second, with three swap chain images and a frame latency of 3: a change that took 3.85% off the GPU time per present (the layer's three modes) raised the frame rate by 3.3% by day and by about 1% at night, because the swap chain held the game back ([section 2](#the-swap-chain-under-frame-generation-xess_latency_frames); [performance.md](performance.md), section 4). To compare two settings, use a frame rate below the refresh rate, or the GPU time.

---

## 2. Low Latency with Frame Generation

With frame generation on, frames queue. The game finishes a frame before the GPU is free, or before XeSS-FG can take it. The frame then waits, and the input it was made from gets old. That wait is most of the game's latency.

Intel XeLL (`libxell.dll`, Xe Low Latency) does not remove it here. Under Wine and Proton, XeLL's hardware driver mode does not start, so XeLL runs in its cross-vendor built-in context ([dev/how-it-works.md](dev/how-it-works.md)). In that mode, XeLL sleeps only to honour a manual frame cap. Its own estimate of the CPU time already includes the time spent in the queue, so it never shortens that wait.

So the package removes the queue itself. It holds the game back where a frame starts, so that the frame arrives when it is needed. This low latency is one feature on all three frame generation paths. It is on by default while frame generation runs, and does nothing while frame generation is off.

| Path | What holds the game back | Where | Measured with |
|---|---|---|---|
| A game's own XeSS-FG | The shim (`igdext64.dll`) | In XeLL's sleep (`xellSleep`), where the game starts a frame | XeLL's time stamps of each frame |
| FSR routes (`FSR=xess`, `FSR_FG=xess`, `FSR_FG=inject`) | The frame generation DLL | In `Present`, after XeSS-FG's Present has returned | The DLL's own times: how long a frame waited in front of its Present, and when the GPU finished the frame before |
| `OFLOW_FG=1` | The frame generation DLL's frame cap ([section 5](#5-frame-generation-for-any-dx12-game-oflow_fg1)) | In XeLL's sleep, at an interval that follows the GPU | The GPU time of each frame on the game's queue |

The same three things happen on every path:

1. **The wait.** The game is held back until its next frame should start. The wait follows what is measured for each frame. If nothing queues (the game is CPU-limited, at a frame limit, or at the display's limit), there is no wait.
2. **The answers.** Many games ask the swap chain something every frame (`GetFrameStatistics`, `CheckColorSpaceSupport`). DXVK locks the swap chain for a whole Present, so the question waits while XeSS-FG presents. The game then starts its next frame late, and the GPU idles. So the game gets the answers as of its last Present, without a wait. A game that never asks is not touched.
3. **The check.** The wait has to prove itself. Now and then it is left out for about 100 frames. It stays only if the frame time with it is within 1% of the frame time without it, and the latency is lower. A wait that costs in two checks in a row is shortened and checked again: for a game's own XeSS-FG by two and a half times what it cost (1 to 2 ms at a time, 3 ms in all), on the FSR routes by a share of its length. A wait that does not help is dropped for a while. The check runs only while the frame time is steady, because a changing scene says nothing about the wait; for a game's own XeSS-FG it also comes early when the frame time has moved by 5% since the last one.

With `OFLOW_FG`, the frame cap takes the place of the wait. It starts the rendered frames evenly and at the GPU's own rate, so they do not queue. The answers are the same as on the other paths. The check does not apply to the cap, which limits the frame rate on purpose. With the cap off (`FFX_XEFG_CAP=0`), the wait of the FSR routes and its check take over.

### Low-Latency Launch Options (`XESS_LL`)

The options mean the same on every path. `XESS_LL` is the short name of `IGDEXT_XELL_CAP`, the variable the shim and the frame generation DLL read: the Proton hook hands it on ([launch-options.md](launch-options.md#how-the-options-are-applied)). On a Proton without the hook, use `IGDEXT_XELL_CAP=off` or `IGDEXT_XELL_CAP=auto:<ms>`; if both names are set, `IGDEXT_XELL_CAP` decides.

| Launch Option | What It Does | When to Use It |
|---|---|---|
| `XESS_LL=off %command%` (or `0`) | Turns the low latency off: no wait, and the swap chain answers the game itself (with `OFLOW_FG`, the frame cap stays; `FFX_XEFG_CAP=0` turns that off) | Comparing latency and frame rate, or if the low latency costs frame rate or causes uneven pacing in a game |
| `XESS_LL=auto:<ms> %command%` | Keeps the low latency on, and starts each frame `<ms>` milliseconds earlier (or later if negative) | Giving the game more frame-rate headroom at the cost of a little more latency (for example, `XESS_LL=auto:2 %command%`) |
| `XESS_LL=on %command%` (or `auto`) | The low latency as it is by default | A game that should keep it where `XESS_LL=off` is set for every game |
| `IGDEXT_XELL_CAP=<us> %command%` | Turns the wait off. XeLL's frame cap holds the frames instead: any smaller interval the game sets with `xellSetSleepMode` is raised to `<us>` microseconds per displayed frame. Valid values: `1` to `1000000`; `0` = off. Any other value turns both off. A game that never calls `xellSetSleepMode` gets no cap from it. It has no short name: `XESS_LL` does not take a number | Locking a steady fixed frame rate through XeLL |
| `IGDEXT_XELL_FIXCAP=1 %command%` | Applies the 30 fps frame-cap fix, which is on by default for Wuthering Waves only, in any game | A game drops to 30 fps when frame generation is enabled, until a menu is opened and closed |

The switches for ruling out one part of the low latency when debugging (`IGDEXT_XELL_CHECK=0`, `IGDEXT_XELL_POLLS=0`, `IGDEXT_XELL_KEEPCAP=1`) are in [dev/debugging.md](dev/debugging.md).

**Log lines.** They are the same on every path. A game's own XeSS-FG writes them to `C:\igdext_xell.log` inside the game's prefix (with `XESS_LOG=1`, or `IGDEXT_XELL_LOG=1` alone). The FSR routes and `OFLOW_FG` write them to `ffx_xefg.log` in the game's folder, next to the frame generation DLL ([section 6](#6-logs-and-configuration-variables)).

* `low latency (IGDEXT_XELL_CAP): ...` at the start: `auto`, `FFX_XEFG_CAP's XeLL interval` (the frame cap of `OFLOW_FG`), `XeLL's fixed cap` or `off`, and who answers the game's questions.
* `low latency: frames are held back ... (frame generation on ...)` or `low latency: no wait (frame generation off ...)` when frame generation goes on or off.
* `low latency: waited in N of 300 frames, ... ms each; ... frame ... ms; start -> present end ... ms` every 300 frames: how often and how long frames waited, the frame time, and the latency.
* `low latency: the wait (... ms) is kept: frame ... ms with it, ... ms without; latency ... ms with it, ... ms without` after a check. A check can also say `may cost frame time ... checked once more`, then `costs frame time` (the wait gets shorter, or pauses) or `does not lower the latency` (the wait pauses).
* `low latency: the check of the wait is put off ...` when the scene changed during a check.

### Measured

Arc B390, SteamOS, 1920x1200, 144 Hz VRR, 2026-11-15. Separate runs, interleaved, at the same spot or in the same benchmark, without input. Latency is the time from a frame's start to the moment the GPU has finished its first shown image. "Off" is `XESS_LL=off`; "20261115" is the release with the queue rule of this section. Full data and method are in [performance.md](performance.md), section 3.

| Path | Game | Off | 20261113 | 20261115 |
|---|---|---|---|---|
| A game's own XeSS-FG | Cyberpunk 2077, built-in benchmark, 3x | 116.6 fps, latency 45.1 ms | 118.1 fps, as 20261115 | 119.2 fps, **31.7 ms** |
| FSR routes | CONTROL Resonant, 3x | 35.2 ms a frame, latency 37.2 ms | 33.8 ms, 52.6 ms | 33.0 ms, **48.4 ms** |
| | Resident Evil Requiem, 3x | 41.3 ms, 42.0 ms | 31.9 ms, 54.1 ms | 31.5 ms, 54.0 ms |
| | Forza Horizon 6, built-in benchmark, 3x (`FSR_FG=inject`) | 71 fps, the game's latency 126.5 ms | 102 fps, 103.3 ms | 103 fps, 101.8 ms |
| `OFLOW_FG=1` | Resident Evil 4, 2x | 23.8 ms, 38.4 ms | 24.3 ms, 39.7 ms | 24.2 ms, 38.2 ms |

* **A game's own XeSS-FG:** the wait lowers the latency by 30%, and the benchmark is 2% faster with it.
* **FSR routes:** with `XESS_LL=off` the swap chain answers the game's questions itself, and a game that asks about each frame waits until the GPU is done. The GPU idles and nothing queues, but the frame rate drops. Whether the latency is then lower depends on where the game reads its input: lower in CONTROL Resonant, higher in Resident Evil Requiem and in Forza Horizon 6's benchmark. The answers bring the frame rate up, and the wait then takes away the queue that comes with it, as far as the check allows. In CONTROL Resonant at 3x, the only one of these with a real queue on the GPU, `20261115` lets that queue decide the wait: 52.6 -> 48.4 ms at a slightly shorter frame time. Where nothing queues, both releases are equal.
* **`OFLOW_FG`:** in Resident Evil 4 nothing queues at this spot, and all settings give about the same result.

**Earlier test of the wait alone** (the shim's wait, release 20261104, Wuthering Waves on an Arc B390 at 22 W SoC with 3x frame generation, against no wait):
  - **GPU-limited** (fixed spot, 10 minutes): **69.0 ms -> 34.8 ms (−50%)** at ~25.1 ms frame time.
  - **CPU-limited** (CPU held to ~2 W, 4–6 minutes): **76.1 ms -> 47.8 ms (−37%)** at 28.7 ms frame time.
  - **Render-thread-limited** (moving in a heavy scene, ~6 minutes): **105.5 ms -> 67.2 ms (−36%)** at ~42.1 ms frame time.

### Present on a Thread of Its Own (`XESS_ASYNC`)

XeSS-FG's `Present` first waits until its presentation thread is through with the previous frame's images, then presents the first image of this frame itself and returns; at 3x the presentation thread presents the other two (at 2x the game's thread presents both). At 3x that wait can take most of a frame. A game that records its next frame only after `Present` returned then leaves the GPU idle meanwhile. With `XESS_ASYNC=1`, the game's `Present` hands the frame to a thread of its own, which calls XeSS-FG's `Present`, and returns at once; the next `Present` waits until that one is done, so one frame at most is in flight. Meanwhile the game is told the back buffer index the swap chain will have after that `Present`, and a resize, a fullscreen change or a colour space change waits for the frame in flight first. On the FSR routes and with `OFLOW_FG`, the XeLL markers that the frame generation DLL sends for the game during that `Present` go out once it has returned, as they would without the option.

It works on every path. The frame generation DLL (the FSR routes, `OFLOW_FG`) does it by default since 2026-12, but not under a frame cap (since 2026-12-11, below): `XESS_ASYNC=0` (the hook sets `FFX_XEFG_ASYNC=0`) turns it off there, and `XESS_ASYNC=1` (`FFX_XEFG_ASYNC=1`) turns it on under a frame cap too. For the shim (a game's own XeSS-FG) it stays opt-in: `XESS_ASYNC=1` sets `IGDEXT_XEFG_ASYNC=1`.

Arc B390, SteamOS, 1920x1200, 144 Hz VRR, 3x, 2026-11-19, two runs each, interleaved. The runs were made before the FSR routes did it by default: "On" is `XESS_ASYNC=1`, "Off" is without it (on the FSR routes now `XESS_ASYNC=0`):

| Game | Off | On |
|---|---|---|
| Forza Horizon 6, built-in benchmark (`FSR_FG=inject`) | 106 fps, 102 and 97 stutters, the game's latency 86.0 ms | 109 fps, 29 and 36 stutters, 80.1 ms |
| CONTROL Resonant (`FSR=xess`), 90 s at one spot | 32.2–32.6 ms a frame, p95 34.2–35.1 ms | 32.0–32.1 ms, p95 33.1–33.7 ms |
| Resident Evil Requiem (`FSR_FG=xess`), 90 s at one spot | 31.0 ms, p95 32.6–33.5 ms | 30.7–31.4 ms, p95 32.7–33.6 ms |
| Cyberpunk 2077, built-in benchmark (its own XeSS-FG) | 119.3 and 120.8 fps | 118.7 and 118.9 fps |

* **Forza Horizon 6** is where it helps: with the frame generation DLL's `FFX_XEFG_TIMES=1`, 5% of the frames took 40 ms or more without it (their images bunch up: in such a frame the longest gap between two shown images is about 100 times the shortest), and none above 31 ms with it. The average frame time drops only from 25.9 to 25.1 ms: the rest of the GPU's idle time is in the game's own frame, not in `Present`.
* **CONTROL Resonant, Cyberpunk 2077**, and Resident Evil Requiem on 2026-11-19, keep the GPU busy all the time (88% and more of its render engine): nothing to gain, and in Cyberpunk 2077, whose `Present` takes only 1–2 ms, the extra thread costs about 1%. On 2026-12-11 Resident Evil Requiem's GPU needed about 31 ms for a rendered frame and the game's thread about 36 ms for the frame and its `Present`: with the `Present` on the game's thread it ran at 27.4 real fps at 4x, with it at 30.8–31.0.
* **The low latency** (on by default on the FSR routes) holds the game's next frame back on the game's thread, right after its `Present` has handed the frame over (since 2026-12-12). Resident Evil Requiem (`FSR=xess`), 25 W, 2026-12-11 and 12: at 5x 28.2–28.4 real fps and a latency figure of about 51 ms, against 27.4–27.7 fps and about 71 ms with no wait; at 4x 31.0 fps and 49 ms, against 30.9 fps and 60 ms. The 1% low is 1–3 fps and the 0.1% low 3–7 fps lower than with no wait; `XESS_LL=auto:4` starts the frames so much earlier that the wait goes, and with it the difference, at 71 ms. Forza Horizon 6: unchanged (111 fps, 53 and 59 stutters, the game's latency 78 ms).
* **Under a frame cap** the frame generation DLL leaves it off unless `XESS_ASYNC=1` is set (since 2026-12-11): under `OFLOW_FG`'s `FFX_XEFG_CAP=auto`, a fixed `FFX_XEFG_CAP`, or XeLL's fixed cap (`IGDEXT_XELL_CAP=<us>`). There it costs latency: the cap's sleep (XeLL's) runs on that thread after the game's `Present` has returned, so it falls inside the game's next frame, whose `Present` waits for it. Resident Evil 4 with `OFLOW_FG` at 2x (`FFX_XEFG_CAP=auto` caps the real frame rate there), 25 W, 2026-12-11, two runs each: about 42 real fps either way; with `XESS_ASYNC=1` the 1% low is about 2 fps and the 0.1% low about 3 fps higher, but the latency figure the frame generation DLL logs (from the game's `Present` returning to the end of its next frame's `Present`) is 30 ms against 16–19 ms without it. A wait of the DLL's own on the game's thread in place of XeLL's sleep, tried the same evening, came to 20–23 ms, without the higher lows: the game's next frame still starts while the DLL's thread is in the previous frame's `Present`.

**30 fps after enabling frame generation:** A game can pass a 33.3 ms (30 fps) frame cap to XeLL right after it enables frame generation, and clear it only when the pause menu is opened and closed (Wuthering Waves does). The shim's fix replaces any non-zero cap arriving within 1.5 s of enabling frame generation with the previous interval (`IGDEXT_XELL_LOG=1` logs `frame cap ... keeping` lines when this triggers). It is on by default for Wuthering Waves only; `IGDEXT_XELL_FIXCAP=1` applies it in any game.

### The Swap Chain Under Frame Generation (`XESS_LATENCY_FRAMES`)

With XeSS-FG, vkd3d-proton's swap chain can hold the game back in two places, and the game then renders fewer frames than the GPU could.

**For the display.** vkd3d-proton shows every `Present` through a swap chain of three images. Where XeSS-FG's images come faster than the display takes them (a frame rate with frame generation above the refresh rate), three are not enough: gamescope keeps the image on screen, the one it is about to show and the newest finished one, vkd3d-proton waits for a free one, and every `Present` behind it waits with it.

**For the GPU.** vkd3d-proton lets `Present` return only while fewer than three Presents are unfinished. That is its frame latency: 3 by default, as in DXGI. Without frame generation it lets a game run two frames ahead of the GPU. At 4x a rendered frame is four Presents, none of which can be finished before the GPU has rendered that frame: the third of them waits until it has. XeSS-FG's presentation thread is late from there, the game's next `Present` waits for that thread, and the GPU has nothing to do for a part of each frame.

So for a game's own XeSS-FG, the shim changes both by default. It gives vkd3d-proton's swap chain five images in place of three (`VKD3D_SWAPCHAIN_IMAGES=5`), from the moment XeSS-FG creates its swap chain:

* **For the rest of the game's run.** vkd3d-proton reads the number whenever it makes its Vulkan swap chain, the first time at the first `Present` and again after every change of the window or the display mode, so the variable stays set. Every swap chain the game creates from then on has five images, also one without frame generation. Two images are 9 MB each at 1920x1200.
* **With V-Sync or SteamOS's frame limiter the images change nothing,** as long as the frame latency is 3 there (`XESS_LATENCY_FRAMES=off`, as advised below): it holds the game before a fourth image is needed. Otherwise a game is no longer held near the refresh rate by the wait for an image; it renders what the GPU can, or what its own limiter allows, as it does on any other system.
* **Not on the FSR routes and not with `OFLOW_FG`:** not measured there. `IGDEXT_XEFG_SWAPCHAIN_IMAGES=5` sets them by hand.
* **Your own `VKD3D_SWAPCHAIN_IMAGES` decides.** `IGDEXT_XEFG_SWAPCHAIN_IMAGES=off` keeps vkd3d-proton's three.

And it gives the swap chain that XeSS-FG creates a frame latency of the Presents per rendered frame + 2: `4` at 2x, `5` at 3x, `6` at 4x (with one Present per frame the same rule gives vkd3d-proton's own 3). vkd3d-proton reads that number from `VKD3D_SWAPCHAIN_LATENCY_FRAMES` when a swap chain is created; the shim sets the variable inside the game for the moment in which XeSS-FG creates its swap chain and puts it back right after, so no other swap chain of the game gets it.

* **Sized for the highest multiplier.** The number is fixed when the swap chain is created. With `XESS_FG=<n>` it fits that multiplier. Without it, it fits the highest multiplier the game asks XeSS-FG for; a game whose menu is then set lower runs with a number that is larger than that multiplier needs. It also stays while frame generation is switched off in the menu, as long as the game keeps XeSS-FG's swap chain.
* **Only with the low latency on**, and not on the FSR routes or with `OFLOW_FG`: not measured there. `XESS_LATENCY_FRAMES=<n>` sets a number by hand.
* **Your own `VKD3D_SWAPCHAIN_LATENCY_FRAMES` decides.** A value other than `3` is left as it is. A `3` counts as not set: SteamOS's Game Mode exports `VKD3D_SWAPCHAIN_LATENCY_FRAMES=3` for every game. `XESS_LATENCY_FRAMES=off` keeps 3.
* **With V-Sync in the game, or with SteamOS's frame limiter on, turn it off (`XESS_LATENCY_FRAMES=off`).** This follows from the sources of vkd3d-proton and gamescope; it has not been measured. vkd3d-proton then counts a Present as finished only when its image has been shown, so the frame latency is the length of the queue to the display: at 4x up to five images wait there in place of two, three refresh intervals more wherever the frame rate reaches the limit (21 ms at 144 Hz, 50 ms at 60 Hz). By the same reading, a limiter of the game's own leaves the swap chain as it is.

| Launch Option | What It Does | When to Use It |
|---|---|---|
| `XESS_LATENCY_FRAMES=off %command%` (or `0`) | vkd3d-proton's frame latency of 3 | V-Sync in the game, or SteamOS's frame limiter; comparing |
| `XESS_LATENCY_FRAMES=<n> %command%` | That frame latency (`1` to `16`) for the swap chain that XeSS-FG creates, on every path and with the low latency on or off; no other swap chain of the game gets it (unlike `VKD3D_SWAPCHAIN_LATENCY_FRAMES=<n>`, which is for all of them) | Trying another number |
| `IGDEXT_XEFG_SWAPCHAIN_IMAGES=off %command%` (or `0`) | vkd3d-proton's three images | Comparing |
| `IGDEXT_XEFG_SWAPCHAIN_IMAGES=<n> %command%` | That many images (`3` to `8`), on every path | The FSR routes or `OFLOW_FG`; a display that still holds the game back with five |

`XESS_LATENCY_FRAMES` is the short name of `IGDEXT_XEFG_LATENCY_FRAMES`, the variable the shim reads: the Proton hook hands it on. On a Proton without the hook, use `IGDEXT_XEFG_LATENCY_FRAMES`; if both names are set, that one decides. `auto` is what both do by default. With `XESS_LOG=1`, `C:\igdext_xefg.log` in the game's prefix has two lines for each swap chain that XeSS-FG creates, `swap chain images: ...` and `swap chain latency: ...`: what was set, or why nothing was.

**Measured 2026-12-08, Wuthering Waves, XeSS SR + FG 4x, Arc B390, 144 Hz panel** (SteamOS, 1920x1200, vkd3d-proton of GE-Proton11-16), at one spot, each row's runs at the same in-game time of day, no frame limiter, 150 to 174 Presents a second. Latency is the shim's figure, simulation start to the return of the game's `Present`.

| Images, frame latency | By day | At night |
|---|---|---|
| 3, 3 (vkd3d-proton's own; the release before) | 164.1–164.5 fps, 36–38 ms | 150.4–153.5 fps, 39 ms; vkd3d-proton waits for an image 540–690 ms of every second |
| 5, 3 | 171.0–173.7 fps, 35–37 ms; it waits for an image 0.0–0.4 ms of every second | 152.6 fps, 37–39 ms, the render engine only 91% busy; 156.8 fps in a second run, which has no log |
| 3, 6 | 171.8–172.5 fps, 35–37 ms | 156.4 fps, 39–40 ms (with every frame started 2 ms earlier, `XESS_LL=auto:2`; without that 157.5 fps, and the check of the release before took the wait away: 61–68 ms); it waits for an image 300–680 ms of every second |
| 5, 6, both set by hand | – | 158.8 fps, 38.5–41.6 ms, the render engine 95.6% busy (with every frame started 2 ms earlier, `XESS_LL=auto:2`) |
| **5, 6, set by the shim (the default now)** | **173.8 and 170.2 fps, 33–37 ms** | **155.1 and 156.5 fps, 38–43 ms** |

Every row but the first also had the three modes of the package's Vulkan layer on, which are on by default too; alone they gave 169.7 fps by day and about 1% at night ([performance.md](performance.md), section 4). Without them, a frame latency of 6 gave 168.3 and 169.7 fps by day.

* **By day the display limited.** Five images, the larger frame latency, and both together end at the same frame rate within the spread of the runs (170 to 174 fps): the frame rate is above the refresh rate there, and the display shows no more than it can ([section 1](#the-displays-limit)). With a frame rate limiter at or below the refresh rate, as [section 1](#display-mode-and-frame-rate-limiters) recommends, the swap chain does not hold the game back in this way.
* **At night the GPU limited.** Five images alone changed nothing in the run that has a log (the frame took 26.2 ms with the low latency's wait and without it, while the GPU idled 9% of the time); with the larger frame latency the frame rate is 3 to 4% above the first row, about 1% of which is the layer's.
* **The low latency** keeps its wait in every row. With the larger frame latency `Present` no longer waits for the GPU, and a frame that comes a millisecond late for the render thread then costs frame time; the low latency's check starts such a wait 1 to 2 ms earlier ([point 3 above](#2-low-latency-with-frame-generation)): at night it cut the wait by 1.5 and 2.0 ms about 90 s after the game was entered and kept it from then on. In a third night run it found the wait's cost just under its limit and did not cut (154.4 fps).
* **Inside vkd3d-proton** (its own queue profile, by day): with 3 images and a frame latency of 3, every second `Present` waited 7 ms for its turn and then stood 7.5 ms in front of the display's swap chain, and XeSS-FG's presentation thread spent 57% of its time waiting. With 5 and 6 no `Present` waited and it stood 0.6 ms there. An image was ready on the GPU 13.6 ms after its `Present` call in the one case and 13.7 ms in the other (13.6 to 13.9 ms in every configuration measured): the wait moved from the image to the GPU, and no queue was added.
* **Not measured:** 2x, 3x and more than 4x; a frame rate below the display's refresh rate; a lower multiplier in the menu than the swap chain is sized for; V-Sync or a frame limiter with the larger frame latency; the FSR routes and `OFLOW_FG`; other games.

---

## 3. FSR 3.1+ on XeSS (`FSR=xess` and `FSR_FG=xess`)

A DX12 game with FSR 3.1+ (or FSR 4) but no native XeSS can run XeSS instead, on XMX and with multi-frame generation. `XESS=auto` takes this route by itself for a game that has FSR 3.1+ and no XeSS frame generation of its own; `FSR=xess` and `FSR_FG=xess` take it by hand. The package includes two DLLs (source in `ffxfg/`) that implement AMD's FidelityFX API on top of Intel's libraries and take the place of the game's own DLLs:

* `amd_fidelityfx_upscaler_dx12.dll`: runs FSR upscaling on XeSS super resolution (`libxess.dll`).
* `amd_fidelityfx_framegeneration_dx12.dll`: runs FSR frame generation on XeSS frame generation (`libxess_fg.dll`) and XeLL (`libxell.dll`).

The game keeps its FSR integration and its menu; the game's own code is not patched.

**If a game has XeSS frame generation of its own, use it instead.** `XESS=auto` does: in a game that ships XeSS frame generation it leaves FSR alone. This route translates the game's FSR calls, and what a game hands to FSR is not always what XeSS works best with: the image can flicker more than with the game's own XeSS (for example, dialog boxes and text with frame generation in Cyberpunk 2077).

### How Different FSR Versions Behave

| Game Ships | `FSR=xess` | `FSR_FG=xess` |
|---|---|---|
| FSR 2, FSR 3.0, or FSR compiled into the game | Nothing changes (no FidelityFX DLLs to replace) | Nothing changes |
| **FSR 3.1.0 to 3.1.3:** one `amd_fidelityfx_dx12.dll` | XeSS SR + **XeSS-FG** | AMD's FSR 3.1.6 (FSR SDK 2.4.0) + **XeSS-FG** |
| **FSR 3.1.4+ / FSR 4:** `amd_fidelityfx_loader_dx12.dll` with the upscaler and frame generation DLLs | XeSS SR + **XeSS-FG** | The game's own FSR upscaling + **XeSS-FG** |

### Tested Games

* **CONTROL Resonant:** XeSS SR and 2x to 6x (`FSR=xess`). With HDR10 (PQ) on, bright sunlit clouds stuttered at 3x and higher while the camera turned, while XeSS-FG was told about HDR10 (now only with `FFX_XEFG_HDR10=1`).
* **Resident Evil Requiem:** 4x and 5x (`FSR=xess` / `FSR_FG=xess`). The game ships XeSS frame generation as well, but does not offer it under Proton, so its FSR frame generation is the way to run XeSS-FG there. `XESS=auto` sees the game's own XeSS frame generation and leaves FSR alone, so this game needs `FSR=xess` in its launch options.
* **Cyberpunk 2077:** The "FSR 4" upscaling option (XeSS SR) and 5x (`FSR=xess`). The game's own XeSS (`XESS=auto`) is better there.
* **Wuthering Waves** (FSR 3.1.1 in one DLL): XeSS SR and 5x (`FSR=xess FSR_VENDOR=amd`). The game's own XeSS is the one to use.
* **Forza Horizon 6** with `FSR=xess FSR_FG=inject`: XeSS SR and 2x, 3x (see [Section 4](#4-a-game-with-fsr-upscaling-and-no-fsr-frame-generation-fsr_fginject)).

### How to Use `FSR=xess` and `FSR_FG=xess`

1. In the game's Steam launch options, set `XESS=auto XESS_FG=4 %command%` (for a game without XeSS frame generation of its own), or the route itself:

   ```text
   FSR=xess XESS_FG=4 %command%
   ```

   * `FSR=xess` links the package's upscaler and frame generation DLLs into the game folder while the game runs (`tools/proton-hook.py`, the same way as `XESS=latest`: originals are kept as `<name>.xmx-orig` and restored when the game exits). Next to them go the XeSS SDK's `libxess.dll`, `libxess_fg.dll`, and `libxell.dll`. They come from `xess/`, fetched by `install.sh` / `tools/get-xess.sh`. If the game has a newer copy of its own, that copy stays.
   * `FSR_FG=xess` replaces only the frame generation DLL and keeps the game's FSR upscaling.
   * `XESS_FG=<n>` sets the number of frames ([Setting the Multiplier](#setting-the-multiplier-xess_fg)); without it, XeSS-FG runs at 2x. The game's own frame generation menu (often 2x only) no longer decides the number.
   * A game with FSR 3.1.0 to 3.1.3 has upscaling and frame generation in one `amd_fidelityfx_dx12.dll`. For such a game, AMD's loader from FSR SDK 2.4.0 takes that file's place, with the package's DLLs next to it. When using `FSR_FG=xess`, AMD's upscaler + the package's frame generation go next to it instead. The loader is `ffx/amd_fidelityfx_loader_dx12.dll`, fetched by `install.sh` / `tools/get-ffx.sh`; its license is in `ffx/license.md`.

2. In the game, choose **FSR** upscaling and turn on **FSR frame generation**. The menu still says FSR.

**A game with two FSR upscalers:** with the one compiled into the game (FSR 2, which stays FSR 2) and XeSS-FG at 5x, near and far objects moved at different speeds while turning the camera fast, for example in Cyberpunk 2077. Choose the other one, which goes through the FidelityFX DLLs: it runs on XeSS SR. In Cyberpunk 2077 that is "FSR 4", which appears in the menu because our upscaler DLL reports itself as FSR 4.0.2 and FSR 3.1.5.

**First-launch depth flags:** XeSS-FG is set up when the swap chain is created, before the game's frame generation context reports whether its depth buffer is inverted. The DLL saves the game's flags per executable in `%LOCALAPPDATA%\ffx_xefg\<exe>.flags`; on the very first launch of a game it assumes inverted depth. If the game uses different flags, `ffx_xefg.log` notes `wrong until the game starts again`, and the next launch uses the saved flags.

### Protons Without the Hook (`tools/fsr-fg.sh`)

The Proton hook runs in every Proton `install.sh` could write to, including GE-Proton in `compatibilitytools.d`. For a Proton that `install.sh` could not write to (such as a root-owned distribution package in `/usr/share/steam/compatibilitytools.d`), `tools/fsr-fg.sh` copies the DLLs into the game folder until you switch it back:

```bash
tools/fsr-fg.sh all <app id | game folder>      # frame generation + upscaler in folders that have FSR FG; originals kept as <name>.ffxfg-orig
tools/fsr-fg.sh on <app id | game folder>       # as FSR_FG=xess: frame generation only
tools/fsr-fg.sh off <app id | game folder>      # restore the game's own files
tools/fsr-fg.sh status <app id | game folder>   # show what each DLL in the game folder is
```

Unlike the `FSR=xess` hook, `tools/fsr-fg.sh all` looks for a frame generation DLL: `amd_fidelityfx_framegeneration_dx12.dll` or the single `amd_fidelityfx_dx12.dll`. It swaps `amd_fidelityfx_upscaler_dx12.dll` next to that DLL. A game folder that has only `amd_fidelityfx_upscaler_dx12.dll` and no frame generation DLL is refused (`no FSR 3.1+ frame generation`). A game update or Steam's file verification restores the game's own DLLs; run `all` or `on` again afterwards. `uninstall.sh` switches every game back automatically.

### A Game That Offers FSR Only on AMD GPUs (`FSR_VENDOR=amd`)

Some games show FSR in their menu only on an AMD GPU (Wuthering Waves, for example). Add `FSR_VENDOR=amd` to the launch options (or put `dxgi.customVendorId = 1002` in `dxvk.conf` next to the game's `.exe`) to make DXVK report the GPU as AMD's to the game:

```text
FSR=xess FSR_VENDOR=amd XESS_FG=4 %command%
```

`libxess_fg.dll` and `libxell.dll` also read the adapter vendor ID and require Intel's (`0x8086`). Our frame generation DLL answers their adapter queries—and only theirs—with Intel's vendor ID when the adapter description starts with `"Intel"` (`FFX_XEFG_VENDOR=0` turns this off), and the package's `ControlLib.dll` accepts such an adapter as Intel's. Everything else in the game sees an AMD GPU, so the game's own XeSS options may disappear while `FSR_VENDOR=amd` is set.

### Known Limits of `FSR=xess` / `FSR_FG=xess`

* **HDR10 and XeSS-FG (`FFX_XEFG_HDR10=1`):** Told that the back buffer is HDR10, XeSS-FG's network works on images in which 350 nits is white, and everything brighter is one flat white. In CONTROL Resonant (up to about 1500 nits), sunlit clouds then stuttered at 3x and higher while the camera turned. So by default XeSS-FG is not told and interpolates the PQ values as they are; the display still gets HDR10. Games with their own XeSS-FG tell it, as on Windows.
* **HUD ghosting (`FFX_XEFG_HUDLESS=0`):** When a game passes FSR a HUD-less image, the DLL enables XeSS-FG's UI composition from it. Setting `FFX_XEFG_HUDLESS=0` leaves UI composition off so XeSS-FG interpolates the whole image, UI included; in Cyberpunk 2077 that leaves less ghosting on dialog text.

---

## 4. A Game with FSR Upscaling and No FSR Frame Generation (`FSR_FG=inject`)

A game can have FSR 3.1+ upscaling while its only frame generation option is NVIDIA DLSS-G (Forza Horizon 6, for example, which also has XeSS super resolution). Because FSR 3.1+ upscaling receives depth, motion vectors, jitter, and frame time every frame, the package can feed those inputs into an XeSS-FG swap chain.

### How to Use `FSR_FG=inject`

1. In the game's Steam launch options, set `XESS=auto XESS_FG=3 %command%` (it takes this route when the game has an FSR 3.1+ upscaler and neither FSR frame generation nor XeSS frame generation, and the launch options ask for frame generation with `XESS_FG=<n>`), or the route itself:

   ```text
   FSR=xess FSR_FG=inject XESS_FG=3 %command%
   ```

2. In the game, choose **FSR** upscaling. Leave the game's own frame generation menu off; `XESS_FG=<n>` sets the multiplier (default 2x).

While the game runs, `tools/proton-hook.py` places `dxgi.dll` and `ffx_xefg_bridge.dll` (the frame generation DLL under a name the FidelityFX loader ignores) next to the upscaler DLL. Using `FSR_FG=inject` requires the Proton hook (`tools/fsr-fg.sh` does not support it). The upscaler has to run on XeSS for it, so `FSR_FG=inject` alone means `FSR=xess FSR_FG=inject`.

Requirements for `FSR_FG=inject`:
* The folder containing the upscaler DLL must also contain the game's `.exe`. If it does not, the hook logs a message to stderr and the game runs without frame generation.
* If the game folder already has its own `dxgi.dll` (for example, from a mod), the hook leaves it alone and starts the game without frame generation.
* If the game already has FSR frame generation of its own (`amd_fidelityfx_framegeneration_dx12.dll` or `amd_fidelityfx_dx12.dll`), `FSR=xess` uses that directly and ignores `FSR_FG=inject`.
* Games with FSR 2, FSR 3.0, or FSR compiled into the `.exe` have no FidelityFX DLL to swap and cannot use `FSR_FG=inject`.

### Limits and Cost of `FSR_FG=inject`

Because the upscaler receives less information than a full frame generation integration:
* **No HUD-less image or UI layer:** The HUD is interpolated along with the rest of the image and can ghost.
* **No camera orientation vectors:** XeSS-FG gets a fixed identity view matrix with the real projection matrix, so fast camera turns may distort more.

Measured in Forza Horizon 6 on an Arc B390 at 27 W SoC, 1920x1200 output (1280x800 rendered), on the same road:

| Multiplier | Rendered | Shown |
|---|---|---|
| 2x (`XESS_FG=2`) | ~46 fps | ~93 fps |
| 3x (`XESS_FG=3`) | ~38 fps | ~115 fps |

The SoC is at its power limit in both runs. The second generated frame (3x instead of 2x) costs about 4.8 ms: about 2.7 ms in XeSS-FG, 0.9 ms for gamescope to compose it, and the rest unattributed. The Steam performance overlay made no measurable difference.

---

## 5. Frame Generation for Any DX12 Game (`OFLOW_FG=1`)

XeSS-FG needs motion vectors and depth, which a game without XeSS frame generation or FSR 3.1+ does not provide to it. With `OFLOW_FG=1`, the package computes motion vectors from the final presented image using FidelityFX optical flow (FidelityFX SDK 1.1.4, linked into `ffxfg/amd_fidelityfx_framegeneration_dx12.dll`) and writes a constant depth texture, similar to driver-level frame generation (AMD Fluid Motion Frames, NVIDIA Smooth Motion). `dxgi.dll` next to the game's executable gives the game an XeSS-FG swap chain.

Optical flow is meant for 2x (one generated frame per rendered frame). 3x and higher work with it but are **experimental**.

**If a game has XeSS frame generation or FSR 3.1+, use `XESS=auto` instead:** the game's own motion vectors, depth, and HUD-less image are better than optical flow on the final image. If `FSR` or `FSR_FG` is set alongside `OFLOW_FG=1`, `OFLOW_FG` is ignored. Next to `XESS=auto`, `OFLOW_FG=1` is used only in a game that has neither XeSS frame generation nor FSR 3.1+. A game with XeSS upscaling only gets frame generation from `OFLOW_FG=1`, and its XeSS upscaling stays (with `XESS=auto` next to it if its XeSS is older than 2.0.2.68).

### How to Use `OFLOW_FG=1`

In the game's Steam launch options, set:

```text
OFLOW_FG=1 %command%
```

* Use `XESS_FG=<n>` to set the number of frames shown per rendered frame (default `2`, one generated frame). `3` and higher are experimental with optical flow.
* **DX12 only:** For a Unity game that defaults to D3D11, pass `-force-d3d12` after `%command%` if its `UnityPlayer.dll` supports DX12 (`strings UnityPlayer.dll | grep force-d3d12`):
  ```text
  OFLOW_FG=1 %command% -force-d3d12
  ```
* **Windowed or borderless:** Play in windowed or borderless fullscreen mode (exclusive fullscreen requests are kept windowed automatically, which looks the same under gamescope).
* If the game's folder already has a `dxgi.dll` or `ffx_xefg_bridge.dll`, `OFLOW_FG=1` leaves it alone and starts the game without frame generation.

### Tested Games (`OFLOW_FG=1`)

Tested on an Arc B390, SteamOS, 1920x1200, 144 Hz VRR display:

| Game | Engine | Without Frame Generation | Rendered | Shown | Frame Time of the Rendered Frames |
|---|---|---|---|---|---|
| **Resident Evil 4 (2023)** | RE Engine, FSR 2 only | about 50 fps | about 41 fps | about 82 fps | 95th percentile within 0.01 to 1.8 ms of the median |
| **Viewfinder** | Unity 2022.3 (`-force-d3d12`) | not measured | about 70 fps | about 140 fps (the display's limit) | 95th percentile within 0.01 to 0.03 ms of the median |

The image was accurate in both games, including where Viewfinder swaps large parts of the scene at once.

### GPU Cost and Even Frame Pacing (`FFX_XEFG_CAP=auto`)

| Stage | GPU Time per Rendered Frame |
|---|---|
| Optical flow, full resolution (`FFX_XEFG_OFLOW_DIV=1`, default) | 1.36 ms (Resident Evil 4), 1.65 ms (Viewfinder, at a lower clock) |
| Optical flow at half resolution (`FFX_XEFG_OFLOW_DIV=2`) | about 0.55 ms |
| Motion vector expansion (`oflow_expand.hlsl`) | about 0.1 ms |
| XeSS-FG interpolation | about 2.6 ms (same as with a game's own motion vectors) |

In Resident Evil 4 at 1920x1200, frame rate is about 50 fps without frame generation and about 41 fps rendered (82 fps shown) with `OFLOW_FG=1`. Half-resolution optical flow (`FFX_XEFG_OFLOW_DIV=2`) gave only 3 to 4 fps more with frame generation with a worse image, so full resolution (`1`) is the default.

**Automatic rendered frame-rate cap (`FFX_XEFG_CAP=auto`):**
Because generated frames sit between two rendered ones, an uneven rendered frame rate shows directly (uncapped Resident Evil 4 swung between 20 and 28 ms per rendered frame). By default with `OFLOW_FG=1`, the DLL limits the rendered frame rate through XeLL's frame cap (`FFX_XEFG_CAP=auto`):
* It measures the GPU time of every frame on the game's command queue, from the game's first submission after a present to the end of optical flow right before the next present, and scales that time by the GPU clock read from the `xe` (`act_freq`) or `i915` (`rps_act_freq_mhz`, `gt_act_freq_mhz`) kernel driver's sysfs file (so an idle clock drop under the cap does not drag the cap down).
* Every 30 frames, it sets the interval to the 90th-percentile GPU time plus the learned overhead for interpolation and present (`FFX_XEFG_CAP_PAD`, first guess `1.5` ms), at least one display refresh per frame shown.
* When the game reaches an outside limit (gamescope's frame limit or the display's refresh rate) and waits inside `Present`, the auto cap turns itself off and lets that limit pace the game until the game no longer reaches it.
* Set `FFX_XEFG_CAP=<us>` for a fixed interval per rendered frame in microseconds, or `FFX_XEFG_CAP=0` to disable the cap.
* Under the cap, XeSS-FG's `Present` stays on the game's thread; on a thread of its own (`XESS_ASYNC=1`) the cap's sleep would add latency ([section 2](#present-on-a-thread-of-its-own-xess_async)).

### Limits of `OFLOW_FG=1`

* **Latency:** Generated frames add the wait for the next rendered frame. The game sends no XeLL markers, so nothing measures where its frames start, as XeLL's time stamps do for a game's own XeSS-FG ([section 2](#2-low-latency-with-frame-generation)); the frame cap above keeps the frames from queueing by their GPU time instead. Below about 50 fps rendered, the game feels as sluggish as its rendered frame rate, however smooth the shown frames look.
* **Low latency:** The frame cap above paces the frames, and the game's questions to the swap chain are answered as on the other paths ([section 2](#2-low-latency-with-frame-generation)). With `FFX_XEFG_CAP=0`, the wait of the FSR routes and its check pace the frames instead. In Resident Evil 4 both give the same frame rate, and the latency differs by less than 1 ms. The cap stays the default, because it also keeps the rendered frames even.
* **HUD smear:** Because there is no HUD-less image, the HUD is interpolated with the rest of the image; text and fast HUD elements can smear slightly.
* **Disocclusion wobble:** Where something appears that was hidden in the previous frame, optical flow has nothing to follow, and with no depth buffer either, edges of moving objects can wobble.
* **DX12 only:** XeSS-FG only supports D3D12 swap chains (no D3D11 or Vulkan swap chain).
* **HDR:** HDR10 (PQ) and scRGB back buffers are read in their own encoding, from the colour space the game sets (`SetColorSpace1`, logged in `ffx_xefg.log`); without one, an FP16 back buffer counts as scRGB. The motion search takes 1000 nits as the top of the range.

---

## 6. Logs and Configuration Variables

### Logs

The FSR and optical-flow DLLs write logs for the last run into the game's folder (Steam's file check ignores them):

* `ffx_xess.log` (next to `amd_fidelityfx_upscaler_dx12.dll`, disabled with `FFX_XESS_LOG=0`): logs the `libxess.dll` version, context creation, the quality setting and flags XeSS was initialized with, the first 3 upscale dispatches, and every 600th dispatch.
* `ffx_xefg.log` (next to `amd_fidelityfx_framegeneration_dx12.dll` / `ffx_xefg_bridge.dll`, disabled with `FFX_XEFG_LOG=0`): logs the upscalers the game's FidelityFX loader offers on this GPU, swap chain parameters, the maximum interpolations XeSS-FG reports and the number set, the first 10 presents (`presented 4` = 4x, with sync interval and flags), the first 5 prepares and every 600th prepare, XeSS-FG warnings, `oflow: GPU time` lines (with `FFX_XEFG_TIMES=1`), and `cap auto:` interval changes. The `low latency:` lines say what is on. Every 300 presents, they also give how often and how long the game waited, and the time from frame start to present end.
* `dxgi_xefg.log` (next to `dxgi.dll`, with `FSR_FG=inject` or `OFLOW_FG=1`): logs the system `dxgi.dll` path and what became of each swap chain.

For native XeSS-FG, XeLL, and `ControlLib.dll` logs, see [troubleshooting.md](troubleshooting.md) and [dev/debugging.md](dev/debugging.md). These logs are `C:\igdext_xefg.log`, `C:\igdext_xell.log`, and `C:\igcl_stub.log` in the prefix. They are enabled with `XESS_LOG=1`, or individually via `IGDEXT_XEFG_LOG=1`, `IGDEXT_XELL_LOG=1`, and `XESS_FG_LOG=1`.

### Variables for `ffxfg/` (`FSR=xess`, `FSR_FG`, `OFLOW_FG`)

These variables tune what the FSR routes and optical flow hand to XeSS. You can pass them in the game's Steam launch options, or put `KEY=VALUE` lines into `ffx_xess.env` / `ffx_xefg.env` next to the DLLs. Environment variables win over `.env` files, and `XESS_FG` itself belongs in the launch options because `igdext64.dll` reads it before the DLLs load:

| Variable | Effect |
|---|---|
| `FFX_XESS_QUALITY=100..106` | Force the XeSS quality setting. The values are `100` Ultra Performance, `101` Performance, and `102` Balanced. They continue with `103` Quality, `104` Ultra Quality, `105` Ultra Quality Plus, and `106` Native AA |
| `FFX_XEFG_HUDLESS=0` | Ignore the game's HUD-less image and leave XeSS-FG UI composition off |
| `FFX_XEFG_HDR10=1` | Tell XeSS-FG when the game's back buffer is HDR10 (PQ). By default it is not told and interpolates the PQ values as they are. Told, its network works on images in which 350 nits is white and everything brighter is one flat white |
| `XESS_LL`, `IGDEXT_XELL_CAP` | The low latency's options, the same as for a game's own XeSS-FG ([section 2](#2-low-latency-with-frame-generation)) |
| `FFX_XEFG_ASYNC` (default 1, 0 under a frame cap), `XESS_ASYNC=0\|1` | XeSS-FG's `Present` on a thread of its own, on by default except under a frame cap; `XESS_ASYNC=0` (or `FFX_XEFG_ASYNC=0`) turns it off, `XESS_ASYNC=1` (or `FFX_XEFG_ASYNC=1`) on ([section 2](#present-on-a-thread-of-its-own-xess_async)) |
| `FFX_XEFG_OFLOW_DIV=1..4` | Run optical flow at `1/n` of the display resolution (`1` to `4`, default `1`) |
| `FFX_XEFG_CAP=auto\|<us>\|0` | Rendered frame interval in microseconds via XeLL: `auto` (default with `OFLOW_FG=1`), `<us>` fixed interval per rendered frame, or `0` (off) |
| `FFX_XEFG_REFRESH=<Hz>` | Override the display refresh rate for `FFX_XEFG_CAP=auto` when Windows/Wine reports a wrong one (default from `EnumDisplaySettingsA`, or `144` Hz) |
| `XMX_LAYER_PACE=1` | Experiment, off by default, only in the layer of the debug archive (`xess-xmx-linux-<date>-debug.zip`; perf or stock mode, or `xmx-stock.sh`: wherever the layer runs): spaces each rendered frame's images evenly on the display instead of one refresh apart. Use it only with a fixed cap at 3x or more (`FFX_XEFG_CAP=<us>`); at 2x under the automatic cap it lowers the frame rate by about 6% |

The other `FFX_XESS_*` and `FFX_XEFG_*` variables are for logs and debugging (the log files and levels, `FFX_XEFG_MULT`, `FFX_XEFG_TIMES`, `FFX_XEFG_VENDOR`, `FFX_XEFG_EXCLUSIVE`, the optical flow's depth and cap padding, the exposure switches): [dev/debugging.md](dev/debugging.md).

*(Debug switches that alter or dump individual inputs are compiled in only when building `ffxfg/` with `FFXFG_DEBUG=1`; see [dev/building.md](dev/building.md) and [dev/debugging.md](dev/debugging.md). This covers `FFX_XEFG_CAMERA`, `FFX_XEFG_JITTER`, `FFX_XEFG_RENDERTIME`, and `FFX_XEFG_RENDERSCALE`. It also covers `FFX_XEFG_DUMP`, `FFX_XEFG_ORDER`, and `FFX_XESS_JITTER`, and the frame time line `FFX_XEFG_TRACE=1`. The measuring aids `FFX_XEFG_SLEEP`, `FFX_XEFG_OWNWAIT`, `FFX_XEFG_PACE`, `FFX_XEFG_AB` / `FFX_XEFG_AB_OLD`, `FFX_XEFG_HOLD`, `FFX_XEFG_VALIDITY`, and `FFX_XEFG_MVNDC` are debug-build switches too: releases up to 20261113 read them in every build, later ones ignore them. `FFX_XEFG_HDR10_AB=<s>` (told and not told about HDR10 in turns of `<s>` seconds) is one as well.)*
