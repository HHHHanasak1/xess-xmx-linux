# Performance

**Device**: ONEXPLAYER 3, Intel Arc B390 (Panther Lake, Arc G3 Extreme), SteamOS, 1920x1200, SoC (system-on-chip) power limit 27 W.

**Method**: the built-in benchmarks of Forza Horizon 6 and Cyberpunk 2077, one run each.

**Terms**
- **DP4a** (8-bit integer dot-product instructions): XeSS's generic fallback path, which is what XeSS (Xe Super Sampling, Intel's upscaler and frame generator) uses on Linux without this project. For these runs, `IGDEXT_FORCE_FALLBACK=1` (`XESS=dp4a`, see [launch-options.md](launch-options.md)) makes the shim decline Intel's extension while keeping the same XeSS libraries.
- **XMX** (Xe Matrix Extensions, the GPU's hardware matrix engines): the native path this project enables.
- **FG 3x**: XeSS frame generation at 3x (`XESS_FG=3`). XeSS's generic path offers at most 2x, so DP4a is compared without frame generation only.
- **26.1.2 / 26.3**: this project's patched Mesa ANV (Intel's open-source Vulkan driver) builds from release `20261104` (Mesa `26.1.2` / `26.3.0-rc3`).
- **Unpatched + layer**: Mesa `26.3.0-rc3` as Mesa ships it, with this project's Vulkan layer (`VK_LAYER_XESS_xmx`) running the same XMX kernels. It was first available as `xmx-stock.sh` from release `20261107`. The package's unpatched driver + layer is now the session default on the Xe2 GPUs of `layer/gpu-ids.txt`, and on its Xe3 GPUs with this project's performance series on top ([drivers.md](drivers.md)); these runs are on Xe3, without the series.
- All runs use the libraries from Intel's XeSS SDK 3.0.2 (`XESS=latest`).

---

## 1. Cyberpunk 2077

**Settings**: Steam Deck preset with motion blur and vignette off; the highest XeSS preset (1.3x); ray tracing off.

**Average fps (low / high)**

| | Mesa 26.1.2 | Mesa 26.3.0-rc3 |
|---|---|---|
| DP4a | 47.7 (40.5 / 55.5) | 58.6 (49.4 / 69.7) |
| XMX | 50.1 (42.1 / 59.1) | 61.3 (51.2 / 74.1) |
| XMX + FG 3x | 86.7 (75.9 / 102.0) | 117.0 (98.6 / 135.3) |
| XMX + FG 3x, unpatched + layer | — | 118.9 (104.4 / 136.3) |

- XMX is about 5% faster than DP4a (26.3: +4.6%, 26.1.2: +4.9%).
- 26.3 is about 22% faster than 26.1.2, mostly because Jay (Mesa's new shader compiler backend) makes the game's own shaders run faster.
- Frame generation 3x: on 26.3, frame rate rises from 61.3 to 117.0 fps (about 1.9x).

---

## 2. Forza Horizon 6

**Settings**: render resolution 1280x800 (1.5x); night shadows Ultra, motion blur Short, everything else High; ray tracing off.

Super resolution (SR) comes from one of two sources: the game's own XeSS ("XeSS-SR Ultra Quality"), or "AMD FSR 4.0.2 Quality" in the game translated to XeSS (`FSR=xess`). Frame generation is available through the FSR route (`FSR=xess FSR_FG=inject`, see [frame-generation.md](frame-generation.md)).

**Frame rate (GPU frame rate in brackets)**

| | Super resolution | Mesa 26.1.2 | Mesa 26.3.0-rc3 |
|---|---|---|---|
| DP4a | game's XeSS | 43 (47.3) | 46 (52.5) |
| XMX | game's XeSS | 44 (49.9) | 46 (55.0) |
| XMX | FSR to XeSS | — | 47 (55.3) |
| XMX + FG 3x | FSR to XeSS | 94 (47.9) | 98 (52.5) |
| XMX + FG 3x, unpatched + layer | FSR to XeSS | — | 103 (51.6) |

- On this device, Forza Horizon 6 is held back by its CPU render thread (CPU render is about 48 fps), so overall frame rate moves little; compare the GPU frame rate instead.
- GPU frame rate: XMX is about 5% faster than DP4a (26.3: +4.8%, 26.1.2: +5.5%); 26.3 is about 10% faster than 26.1.2.
- FSR translated to XeSS performs like the game's own XeSS (GPU 55.3 against 55.0): the translation costs nothing measurable.
- Unpatched + layer gives 103 fps against 98 fps on the patched driver; GPU frame rate is about the same, with 74 stutters against 162. Each figure is from a single run, and single runs vary: another run with the same settings on the unpatched driver gave 101 fps and 137 stutters.
- Unpatched + layer against the patched driver: about the same to slightly faster in Cyberpunk 2077 and Forza Horizon 6, the two games in which both were measured, one run each.

---

## 3. Latency (Low Latency with Frame Generation)

Frame generation lets rendered frames queue before they are shown, and the input a queued frame was made from gets old. The package's low latency removes that queue on all three frame generation paths ([frame-generation.md](frame-generation.md), section 2). It is on by default while frame generation runs; `XESS_LL=off` (`IGDEXT_XELL_CAP=off`) turns it off.

**Test**: 2026-11-15, Arc B390, SteamOS, 1920x1200, 144 Hz VRR, unpatched Mesa 26.3 + layer, XeSS-FG 1.3.1. Separate runs, interleaved, at least 45 s apart. The game stood at one spot without input; Cyberpunk 2077 and Forza Horizon 6 (settings of section 2) ran their built-in benchmarks.

Three settings:
- **Off:** `XESS_LL=off`. There is no wait. On the FSR routes the swap chain also answers the game's questions itself, as it did before the low latency had answers. With `OFLOW_FG`, its own pacing stays on: the rendered frame-rate cap that follows the GPU's measured time (`FFX_XEFG_CAP=auto`, [frame-generation.md](frame-generation.md)) and is its default instead of the wait.
- **20261113:** the release `20261113`.
- **20261115:** the release `20261115`. For latency, its change is on the FSR routes: where a frame's first work lies more than 6 ms in the GPU's queue, that queue alone decides how long the wait is.

**Figures**
- **Latency:** the time from a frame's start to the moment the GPU has finished the frame's first shown image. The image can go to the display from then on.
  - For a game's own XeSS-FG, a frame starts at its XeLL simulation marker.
  - On the FSR routes and with `OFLOW_FG`, it starts when the game gets control back from Present, or from a swap-chain call that made it wait. Where a game actually reads its input differs from game to game (below). The frame generation DLL logs this time every 300 frames (`low latency: waited ...`, [frame-generation.md](frame-generation.md)).
  - Where it could be checked against the GPU's fences and the presents (a Vulkan layer build for measuring, not in the package), the two agree within 1 ms.
- **Frame time:** the time between rendered frames.

Each cell gives **latency / frame time** in milliseconds: means over the runs, the last 60 s or so of each run, or the whole benchmark.

**A game's own XeSS-FG**

| Game | Off | 20261113 | 20261115 |
|---|---|---|---|
| Cyberpunk 2077, benchmark, 3x | 45.1 / 25.3 (116.6 fps) | as 20261115 (118.1 fps) | **31.7** / 24.8 (119.2 fps) |

- The wait lowers the latency by 13.4 ms (30%), and the benchmark is 2% faster with it. The wait is 10.7 ms a frame; the 90th percentile of the latency goes from 50.5 to 36.8 ms.
- `20261113`'s shim does not record single frames, so its latency to GPU done was not measured. Its own averages (simulation start to the end of the present: 37.2 ms) are the same as `20261115`'s, and the shim's low latency did not change between the two.
- An earlier test of the wait alone, in Wuthering Waves at 3x, gave 69.0 -> 34.8 ms where the GPU was the limit, 76.1 -> 47.8 ms where the CPU was, and 105.5 -> 67.2 ms in a heavy scene while moving, each at the same frame rate ([frame-generation.md](frame-generation.md)). That test counted from the simulation start to the end of the present, not to GPU done.

**FSR routes** (`FSR=xess`, `FSR_FG`)

| Game | Off | 20261113 | 20261115 |
|---|---|---|---|
| CONTROL Resonant, 3x | 37.2 / 35.2 | 52.6 / 33.8 | **48.4** / 33.0 |
| CONTROL Resonant, 6x | 45.6 / 43.7 | 46.1 / 42.0 | 46.1 / 41.9 |
| Resident Evil Requiem, 3x | 42.0 / 41.3 | 54.1 / 31.9 | 54.0 / 31.5 |
| Resident Evil Requiem, 5x | 44.0 / 40.3 | 57.5 / 38.5 | 57.9 / 38.8 |

Forza Horizon 6's built-in benchmark, 3x (`FSR_FG=inject`), from the game's result screen:

| | Off | 20261113 | 20261115 |
|---|---|---|---|
| Frame rate (fps) | 71 | 102 | 103 |
| GPU (fps) | 54.3 | 52.0 | 52.1 |
| Stutters | 7 | 92 | 103 |
| The game's average latency (ms) | 126.5 | 103.3 | 101.8 |
| Start -> GPU done (DLL, ms) | – | 44.0 | 43.2 |

- **Without the answers the GPU idles.** A game that asks the swap chain about each frame then waits for the answer until the GPU is done. Nothing queues, but the frame rate drops: Resident Evil Requiem at 3x takes 41.3 ms a frame instead of about 32 ms, and Forza Horizon 6's benchmark runs at 71 instead of 103 fps.
- **Whether Off then has the lower latency depends on where the game reads its input.** The table counts from the moment the game gets back from the waiting call. Counted from the controller read instead (`XInputGetState`, in a debug build with `FFX_XEFG_TRACE=1`, 2 runs each):
  - CONTROL Resonant at 3x reads its input after that call. Off stays lower: 38.9 against 46.0 ms, at 42.3 against 38.1 ms a frame.
  - Resident Evil Requiem at 3x reads its input on two threads, and on the first one before that call. Counted from that read, the default is lower: 52.7 against 62.4 ms. Counted from the later read, it is 45.3 against 46.9 ms.
  - Forza Horizon 6's own figure in its benchmark is 101.8 against 126.5 ms with Off, at 45% more frames.
- **The answers** bring the frame rate up. With the GPU kept busy, frames queue again. The wait then takes that queue away as far as the frame rate allows: the check keeps a wait only where it costs at most 1% of the frame time ([frame-generation.md](frame-generation.md), section 2).
- **CONTROL Resonant at 3x is the only case with a real queue on the GPU.** In `20261113`, a frame's first work still lay 11–12.5 ms in the GPU's queue there: the wait stopped at 9.7 ms, because a queued frame is held up in front of Present for only about 3.5 ms, and that held-up time decided the wait. In `20261115` the queue decides, and the wait is 11.2 ms. The latency drops from 52.6 to 48.4 ms at a slightly shorter frame time, and the check kept the wait.
- **Where nothing queues, the two releases are equal:** CONTROL Resonant at 6x, Resident Evil Requiem at 3x and 5x (at 5x, XeSS-FG's presentation holds the frames up for 16–31 ms in front of Present, so there is little or nothing to wait for), and Forza Horizon 6's benchmark (a wait of 0.4–0.5 ms). The differences there are within run-to-run variation.
- **The measuring tools raise Forza Horizon 6's own latency figure** by about 20 ms at the same frame rate and stutter count: a run without them gave 104 fps and 80.6 ms. The cause is not known, so the game's figure is compared only between runs of the same kind; all the runs above had the tools loaded.

**`OFLOW_FG=1`** (Resident Evil 4)

| Multiplier | Nothing (`XESS_LL=off FFX_XEFG_CAP=0`) | Off (the frame cap alone) | 20261113 | 20261115 |
|---|---|---|---|---|
| 2x | 39.6 / 23.7 | 38.4 / 23.8 | 39.7 / 24.3 | 38.2 / 24.2 |
| 3x | 27.9 / 25.0 | 27.85 / 25.05 | 28.3 / 25.1 | 27.8 / 25.1 |

- `XESS_LL=off` leaves the frame cap of `OFLOW_FG` on; `FFX_XEFG_CAP=0` turns it off as well.
- At this spot every setting gives about the same result: Resident Evil 4 does not queue here. At 3x the game is held at 40 rendered frames per second, and the images then wait about 13 ms for the display after the GPU has finished them.

---

## 4. What Is On by Default: the Layer's Three Modes and the Swap Chain Under Frame Generation

Five of the things that are on without a launch option ([launch-options.md](launch-options.md#what-is-on-by-default)) were measured together here: in a D3D12 game on the package's Vulkan layer, fragment shaders compiled per pixel (`XMX_LAYER_FSR`), large buffer clears by a compute shader (`XMX_LAYER_FILL`) and one kernel submission per `ExecuteCommandLists` (`XMX_LAYER_SUBMIT_BARRIER`); with a game's own XeSS frame generation, five swap chain images and a frame latency of the Presents per rendered frame + 2 (`IGDEXT_XEFG_SWAPCHAIN_IMAGES`, `XESS_LATENCY_FRAMES`). A sixth, vkd3d-proton without its staggered submissions (`VKD3D_CONFIG=no_staggered_submit`, set by the Proton hook), was measured on its own: [the end of this section](#vkd3d-protons-staggered-submissions). XeSS-FG's `Present` on a thread of its own on the FSR routes (not under a frame cap such as `OFLOW_FG`'s), and on Xe3 the performance series of the session's driver, are on by default too and measured elsewhere ([frame-generation.md](frame-generation.md#present-on-a-thread-of-its-own-xess_async), [drivers.md](drivers.md#the-performance-series-perf-mode)).

**Test**: measured 2026-12-08, Wuthering Waves, XeSS SR + FG 4x, Arc B390, 144 Hz panel (ONEXPLAYER 3 at 35 W, SteamOS, 1920x1200, the package's unpatched Mesa 26.3.1 + layer, vkd3d-proton of GE-Proton11-16, the low latency on, no frame limiter). The game stood at one spot; a run's frame rate is the mean of 70 s.

* **By day and at night.** The game's clock runs on, and the spot costs more GPU time at night. Runs are compared only with runs at the same time of day; single runs of one setting differ by about 0.5%, more when the weather changes (such runs are left out).
* **Above the refresh rate.** Every frame rate here is above the panel's 144 Hz. The panel shows 144 images a second in all of them ([frame-generation.md](frame-generation.md#the-displays-limit)); a higher figure means more rendered frames, not more shown ones.
* **Latency** is the shim's figure: XeLL's simulation start to the return of the game's `Present`.

**All five together** against none of them. The runs with all five had them switched on with their launch options, in test builds of the layer and the shim in which they were not yet the default:

| | By day | At night |
|---|---|---|
| None of the five | 164.1–164.3 fps, latency 36–38 ms | 150.7–152.3 fps, 39 ms |
| All five | 173.8 and 170.2 fps (+4 to +6%), 33–37 ms | 155.1 and 156.5 fps (+2 to +3%), 38–43 ms |

- At night the low latency's check has to shorten its wait once (by 1.5 and 2.0 ms in these two runs, about 90 s after the game was entered); the 70 s of a run hold the time before that. In a third night run the check found the wait's cost just under its limit and did not shorten it: 154.4 fps.
- A run with the new shim and none of the five on: 163.4 fps by day against 164.1–164.5.

**The layer's three modes**

| Mode | Result |
|---|---|
| Fragment shaders per pixel (`XMX_LAYER_FSR=fixed`) | Three pairs of runs: +2.8%, +0.1% and +2.3% frames a second (mean +1.7%; the three runs without the mode spread over 4.7% by themselves, because each run is at another time of the game's day). The game's steady pipelines took 4 to 16% less GPU time each, as they had on 2026-12-07 with the shading rate extension turned off (graphics pipelines: 3.0% less GPU time). In the game, 1325 to 1344 pipelines had the dynamic shading rate; all of them were created with the fixed rate, none was left as made, and the game set no other rate than 1x1 in 116355 calls |
| Buffer clears by a compute shader (`XMX_LAYER_FILL=cs`) | GPU time one clear adds (median of 40, between compute dispatches): 8.2 MB 120.4 -> 12.9 us, 4.6 MB 65.0 -> 8.4 us, 7.2 MB 104.2 -> 11.6 us. In the game: clears 177.1 -> 28.0 us per present, all command buffers 6678.9 -> 6580.6 us per present (−1.5%), about 0.6 ms per rendered frame. By itself that did not move the frame rate at night (152.2 and 153.5 fps against 152.7) |
| One kernel submission per `ExecuteCommandLists` (`XMX_LAYER_SUBMIT_BARRIER=drop`) | Kernel executions per submission: 2 -> 1. A submission of a busy queue: 43.6 -> 22.8 us; a recorded command: 1.55 -> 2.06 ns. The game makes 10.8 such submissions per rendered frame: about 0.2 ms. With the mode's own switch at `keep`: 149.9 fps at night against 150.7 and 152.3 |
| The three together | 3.85% less GPU time per present. By day 169.7 fps against 164.1–164.3 (+3.3%; a test build of the three), at night about +1% |

- Each mode has a device test that compares the layer's result with the driver's own (`layer/tests/fsrtest.c`, `filltest.c`, `submittest.c`, [dev/how-it-works.md](dev/how-it-works.md)); all three pass on the Arc B390.
- Below the refresh rate the GPU time saved did not become frame rate either: at 3x at night the render engine was 87.2% busy with the three modes and 91.6% without, at 117.6 and 120.2 presents a second. The CPU side held the frame there.

**The swap chain under XeSS frame generation.** The table by images and frame latency, and what vkd3d-proton's own queue profile shows, are in [frame-generation.md](frame-generation.md#the-swap-chain-under-frame-generation-xess_latency_frames). In short: with vkd3d-proton's three images and frame latency of 3, 54.5% of the `Present` calls waited for a slot (7.2 ms each) and a `Present` then stood 7.5 ms in front of `vkQueuePresentKHR`; with five and 6 none waited and it stood 0.6 ms there, while an image was ready on the GPU 13.6 to 13.9 ms after its `Present` call in every configuration. By day, where the display limited, the images gave the gain; at night, where the GPU did, the frame latency.

**Not measured:** other games; 2x and 3x with the swap chain's two numbers; a frame rate limiter or V-Sync (by the sources of vkd3d-proton and gamescope, with V-Sync in the game or SteamOS's frame limiter the larger frame latency lets up to three more images wait for the display: `XESS_LATENCY_FRAMES=off`); the FSR routes and `OFLOW_FG`, where the two numbers are not set; Xe2 hardware; the layer's modes next to the package's patched drivers (`MESA=26.3` in a perf- or stock-mode session), where they are off by default for that reason.

### vkd3d-proton's Staggered Submissions

XeSS frame generation creates a D3D12 queue of its own. Mesa's Intel driver offers two graphics queues, and vkd3d-proton puts that queue on the Vulkan queue of the game's direct queue. It then submits the game's command lists one at a time, each after the previous one has completed, so that the other queue's work can go in between (its staggered submissions, for a queue that shares its Vulkan queue with an active queue of higher priority, meant for FSR 3 frame generation on drivers with a single graphics queue). In vkd3d-proton's queue profile an `ExecuteCommandLists` of the game took 805 us (median) at 3x against 25 us without frame generation, and the render engine stood idle about 1 ms per Present. The Proton hook turns this off with `VKD3D_CONFIG=no_staggered_submit` ([launch-options.md](launch-options.md#what-is-on-by-default)).

**Test**: 2026-12-09 and 2026-12-10, ONEXPLAYER 3 at 27 W (the SoC limit read back in every run), SteamOS, 1920x1200, the package's unpatched Mesa 26.3.1 + layer with the five above, vkd3d-proton of GE-Proton11-16. The built-in benchmarks with the settings of sections 1 and 2, frame generation 3x; the runs of the settings interleaved. Latency in Cyberpunk 2077 is the shim's figure (XeLL's simulation start to the return of `Present`, the mean over the benchmark), in Forza Horizon 6 the game's own.

| | Cyberpunk 2077, XeSS-FG 3x | Forza Horizon 6, `FSR_FG=inject` 3x |
|---|---|---|
| vkd3d-proton as it is | 126.3–127.5 fps (six runs); latency 36.4 and 35.0 ms | 110 fps (four runs), GPU 54.2–54.3; latency 78.6–78.8 ms |
| `VKD3D_CONFIG=no_staggered_submit` | 133.5–134.0 fps (four runs, +5.3%); latency 35.1 and 34.3 ms | 110 fps (two runs), GPU 53.8 and 54.3; latency 79.2 and 78.9 ms |
| `ANV_QUEUE_OVERRIDE=gc=4` alone | 133.1 and 133.2 fps (+4.8%) | 109 and 110 fps, GPU 49.2 and 49.8 (−8%); latency 79.6 and 78.7 ms |

- Without frame generation nothing is staggered: Cyberpunk 2077 gave 62.9 fps with the setting, 62.8–63.1 without.
- Forza Horizon 6 is held by its CPU render thread (section 2): a change on the GPU side shows in its GPU frame rate, not in its frame rate.
- Where the GPU limits, there is no idle time to win back, and the setting cost 1–2%. Resident Evil 4 with `OFLOW_FG=1` (2026-12-10, its own profile of 25 W read back in every run, vkd3d-proton of Proton Experimental, standing at one spot in the game for about 80 s a run, the settings in ABBA order): at 2x 41.32 and 41.38 fps (real frames) against 41.53 and 41.85 (−0.8%), at 3x 36.69 and 36.60 against 37.40 and 37.11 (−1.6%), at the same latency. The game kept the render engine 86–91% busy and the GT never idled in any run; with the setting the GPU clock was 45–55 MHz lower at the same power in every pair.
- Four graphics queues from the driver (`ANV_QUEUE_OVERRIDE=gc=4`) give each D3D12 queue a Vulkan queue of its own, which ends the staggering as well. But with frame generation's work in a hardware context of its own beside the game's, the GPU got less done: in Forza Horizon 6 the GPU frame rate fell 8% and the share of time the GPU limited rose from 10% to 44%; in Wuthering Waves at 4x, at its 144 fps limit, the render engine was 2 to 2.5 points busier for the same frames. The hook uses vkd3d-proton's setting for that reason, and since a game with more direct queues than two gained much more from the four queues ([below](#four-graphics-queues-anv_queue_overridegc4)), it sets both.
- The vkd3d-proton of GE-Proton11-16 and Proton Experimental turns the staggered submissions off by itself in Unreal Engine games. It detected Wuthering Waves as Unreal Engine 4.26.2 ("Applying default Unreal Engine workarounds" in its log), so the setting changes nothing there. The vkd3d-proton of Proton 11.0 does not do this.
- The render engine still stands idle about 1 ms per rendered frame, with and without frame generation. There the GPU has finished a frame before the game's CPU side has the next one ready: at 27 W the CPU and the GPU limit about equally, and power moved to the CPU (a higher CPU clock) shortened the gap by as much as it slowed the GPU, at the same frame rate.

### Four Graphics Queues (`ANV_QUEUE_OVERRIDE=gc=4`)

Mesa's Intel driver offers two graphics queues, and vkd3d-proton puts every D3D12 direct queue on one of them. A game with more direct queues than two has the work of one queue wait on the GPU behind the other's. Where the game also waits for results it reads back in the middle of its frame, the GPU stands idle meanwhile: Death Stranding 2 has three direct queues (one of its own of normal priority, two of high priority), waits for the GPU several times a frame (`SetEventOnCompletion`, about 10 ms each), and its render engine stood idle about 1 ms several times a frame, 11% of the time with nothing on any engine. With four graphics queues each D3D12 direct queue has a Vulkan queue of its own. The Proton hook sets `ANV_QUEUE_OVERRIDE=gc=4` next to `VKD3D_CONFIG=no_staggered_submit` ([launch-options.md](launch-options.md#what-is-on-by-default)).

**Test**: 2026-12-12, ONEXPLAYER 3, SteamOS, 1920x1200, each game's own power profile (Cyberpunk 2077 35 W, Wuthering Waves 22 W, the others 25–27 W, read back in every run), perf mode (the package's Mesa 26.3.2 with the performance series + layer) with `VKD3D_CONFIG=no_staggered_submit` in both arms. One run per setting and game for the benchmarks and the games measured at a spot, the order swapped from game to game; Death Stranding 2 in two interleaved pairs; Wuthering Waves in five launches after a warm-up launch, compared at the same in-game lighting. Engine shares from the game's xe `fdinfo` (render, compute and copy engine); latency in Death Stranding 2 is the shim's figure (XeLL's simulation start to the end of `Present`), elsewhere as in the sections above.

| | Two graphics queues | `ANV_QUEUE_OVERRIDE=gc=4` |
|---|---|---|
| Death Stranding 2, its own XeSS-FG 3x | 63.3 and 63.5 fps; render engine 78.5% busy, render + compute + copy 89%; latency 49.5 ms | 72.4 and 72.6 fps (+14.4%); 86.0% busy, 96%; latency 44 ms |
| Cyberpunk 2077, XeSS-FG 3x, benchmark | 147.4 fps | 146.6 fps |
| Forza Horizon 6, `FSR_FG=inject` 3x, benchmark | 110 fps, GPU 53.9, GPU-limited 12.9%; latency 80.4 ms | 112 fps, GPU 51.2 (−5%), 29.0%; latency 79.3 ms |
| Black Myth: Wukong benchmark tool, no frame generation | 36 fps | 36 fps |
| Resident Evil 4, `OFLOW_FG=1` 2x | 41.11 fps (real frames); latency 15.3 ms | 41.84 fps (+1.8%); latency 16.7 ms |
| Resident Evil Requiem, `FSR=xess` 4x | 30.68 fps (real frames); latency 49.5 ms | 30.78 fps; latency 48.7 ms |
| Wuthering Waves, XeSS-FG 4x, 22 W | at night 131.9 fps, 1% low 45.8; by day 142.0 and 140.4, 1% low 50.5 and 48.4 | at night 131.8 fps, 1% low 39.1; at dawn 145.1, 1% low 43.0 |

- A game with two direct queues or fewer (one of its own and frame generation's) has a Vulkan queue for each already: there the four queues change the frame rate by 2% or less.
- Forza Horizon 6 is held by its CPU render thread: its frame rate rose by 2% while its GPU frame rate fell by 5%. With a faster CPU profile (EPP `performance`, the E cores up to 2.0 or 2.4 GHz, the same 27 W) the four queues gave 114 fps against 112, with the game's latency 6 to 8 ms higher (88.3 and 90.2 ms against 82.1 and 82.3; one run each). That was the GPU's time slice ([below](#the-time-slice-of-the-perf-driver)).
- Wuthering Waves kept its frame rate, with lower 1% lows in both lightings; that too was the time slice. `ANV_QUEUE_OVERRIDE= %command%` (empty) keeps the driver's two graphics queues for a game.

#### The Time Slice of the Perf Driver

With four queues a game has several hardware contexts of its own on the render engine at once, its frame and the frame generation's work for example, and the GPU's scheduler (the GuC) switches between contexts of one priority after a time slice of 1 ms, the xe driver's default. The perf driver gives the render and compute queues of vkd3d-proton 5 ms instead (patch 0027 of the [performance series](../patches/mesa-26.3-perf/README.md); `anv_xe_timeslice_us=0 %command%` keeps the engine's 1 ms). The package's stock and patched drivers keep 1 ms.

**Test**: 2026-12-12 and 2026-12-13, as above with four graphics queues, Forza Horizon 6 with the faster CPU profile. First the perf driver without the patch, with an `LD_PRELOAD` library that adds the same property to the game's render and compute exec queues (one session: 1 ms, then 5 ms); then the driver with the patch, after a warm-up run (a new build compiles the shaders again), its default against `anv_xe_timeslice_us=0`.

| | 1 ms (the engine's) | 5 ms |
|---|---|---|
| Forza Horizon 6, `FSR_FG=inject` 3x, benchmark | `LD_PRELOAD`: 113 fps, GPU 49.6, latency 90.9 ms; patch: 114 fps, GPU 49.9, latency 89.8 ms | `LD_PRELOAD`: 113 fps, GPU 49.6, latency 77.8 ms; patch: 114 fps, GPU 49.9, latency 76.9 ms |
| Death Stranding 2, its own XeSS-FG 3x | 72.4 and 72.6 fps (the table above) | `LD_PRELOAD`: 72.6 fps; patch: 72.3 and 70.6 fps, with the GPU clocked 1% and 4% lower than in the first (1902 and 1842 MHz against 1927, the render engine 86% busy in all three) |
| Wuthering Waves, XeSS-FG 4x, 22 W | at night 131.8 fps, 1% low 39.1; at dawn 145.1, 1% low 43.0 (the table above) | `LD_PRELOAD`: at night 130.8 fps, 1% low 44.1; by day 145.1, 1% low 51.5 |

- Forza Horizon 6 keeps the four queues' frame rate with 5 ms at a latency 5 to 6 ms below that of the driver's two queues (82.3 and 83.1 ms). Its GPU frame rate was the same with either slice: the slice is not what lowers that.
- Wuthering Waves with the driver's two queues in the same session as its 5 ms runs: at night 132.5 fps, 1% low 47.6 (the first launch of the session); at dawn 145.4, 1% low 52.5; by day 139.6, 1% low 48.0. By day the four queues' 1% lows are back within that spread with 5 ms; at night they are nearer.

---

## 5. Summary

The baseline is the behavior **without this project**: Mesa 26.1.2 + DP4a (SteamOS ships Mesa 26.1.2, and without this project XeSS can only use DP4a). In these tests, that row uses the 26.1.2 driver from this package with the shim falling back to DP4a, which executes the same path.

| | Cyberpunk 2077 | Forza Horizon 6 |
|---|---|---|
| Without this project (26.1.2 + DP4a) | 47.7 fps | 43 fps (GPU 47.3) |
| 26.3 + XMX | 61.3 fps, **+28%** | 46 fps, **+7%** (GPU 55.0, +16%) |
| 26.3 + XMX + FG 3x | 117.0 fps, **about 2.5x** | 98 fps, **about 2.3x** |
| 26.3 + XMX + FG 3x, unpatched + layer | 118.9 fps, about 2.5x | 103 fps, about 2.4x |

- Super resolution alone, moving from "without this project" to "26.3 + XMX": Cyberpunk 2077 is 28% faster, with about 23 percentage points coming from the newer driver (Jay) and about 5 from XMX. Forza Horizon 6, held back by its render thread, gains 7% in overall frame rate and 16% on the GPU.
- With frame generation 3x on top, both games run at 2.3–2.5 times the starting frame rate, and the low latency lowers the latency of a game's own XeSS-FG by 30% (Cyberpunk 2077: 45.1 -> 31.7 ms) at a slightly higher frame rate (section 3).
- What is now on by default (section 4) is not in the tables above, which are older: in Wuthering Waves at 4x it gave 4 to 6% more frames a second by day and 2 to 3% at night at the same latency, above the panel's refresh rate. vkd3d-proton without its staggered submissions, the sixth, gave Cyberpunk 2077 at 3x 5% more frames a second at 27 W, at the same latency; a game the GPU limits gains nothing from it (Resident Evil 4 at 25 W: 1–2% fewer).
- The performance series of Xe3's session driver is not in the tables either ([drivers.md](drivers.md#the-performance-series-perf-mode)): in Wuthering Waves at 4x (measured 2026-12-08 with a test build of the same changes on Mesa 26.3.1), the whole set together with the layer's three modes took 3.2% (at night) to 5.1% (by day) less GPU time per present, above the panel's refresh rate.
- Issue [#19](https://github.com/HHHHanasak1/xess-xmx-linux/issues/19) also has a Final Fantasy VII Rebirth comparison showing about +15% total gain (roughly half from Jay, half from XMX). Not measured yet: image quality differences, and how much the game itself slows down because vkd3d-proton runs without `VK_EXT_descriptor_buffer`.

---

## Appendix: All Data

### Cyberpunk 2077

| Driver | Path | FG | Average | Low | High | Frames |
|---|---|---|---|---|---|---|
| 26.1.2 | DP4a | off | 47.72 | 40.52 | 55.50 | 3065 |
| 26.1.2 | XMX | off | 50.07 | 42.14 | 59.05 | 3216 |
| 26.1.2 | XMX | 3x | 86.71 | 75.87 | 101.99 | 5571 |
| 26.3 | DP4a | off | 58.59 | 49.44 | 69.67 | 3763 |
| 26.3 | XMX | off | 61.31 | 51.21 | 74.11 | 3938 |
| 26.3 | XMX | 3x | 117.02 | 98.57 | 135.33 | 7515 |
| Unpatched + layer | XMX | 3x | 118.88 | 104.37 | 136.29 | 7635 |

### Forza Horizon 6

| Driver | Super resolution | Path | FG | Frame rate | CPU simulation | CPU render | GPU | Stutters | GPU limited (%) | Average latency |
|---|---|---|---|---|---|---|---|---|---|---|
| 26.1.2 | game's XeSS | DP4a | off | 43 | 87.7 | 48.5 | 47.3 | 108 | 70.4 | 68.3 |
| 26.1.2 | game's XeSS | XMX | off | 44 | 89.1 | 48.6 | 49.9 | 102 | 52.7 | 65.1 |
| 26.1.2 | FSR to XeSS | XMX | 3x | 94 | 84.3 | 47.8 | 47.9 | 134 | 7.6 | 93.8 |
| 26.3 | game's XeSS | DP4a | off | 46 | 90.1 | 49.1 | 52.5 | 113 | 42.2 | 62.5 |
| 26.3 | game's XeSS | XMX | off | 46 | 90.6 | 48.8 | 55.0 | 111 | 30.7 | 61.1 |
| 26.3 | FSR to XeSS | XMX | off | 47 | 91.8 | 50.2 | 55.3 | 118 | 34.4 | 60.2 |
| 26.3 | FSR to XeSS | XMX | 3x | 98 | 85.6 | 47.9 | 52.5 | 162 | 2.4 | 89.0 |
| Unpatched + layer | FSR to XeSS | XMX | 3x | 103 | 87.0 | 48.0 | 51.6 | 74 | 1.5 | 86.1 |

All columns come from the game's benchmark result screen: frame rate, CPU simulation, CPU render, and GPU are in frames per second, stutters is a count, "GPU limited" is the percentage of time the GPU was the bottleneck, and average latency is in milliseconds.
