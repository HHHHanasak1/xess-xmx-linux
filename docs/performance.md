# Performance

One set of measurements, 2026-12-19 and 20. Eight games were measured without this project and with it, each with super resolution alone and with frame generation at 2x and 4x.

---

## 1. What Was Measured

Tested on an Arc B390 (Xe3) with a 144 Hz VRR panel, under SteamOS.

**Configurations** (the rows of every table):

| Row | Driver | XeSS runs on |
|---|---|---|
| SteamOS Mesa 26.1.2, without this project | SteamOS's own Mesa 26.1.2 | DP4a |
| Mesa 26.3.2, without this project | Mesa 26.3.2 as released: built from Mesa's release tarball without any patch of this project, with the per-game defaults (`driconf`) of its own version, as a distribution ships it | DP4a |
| Stock 26.3.2 + layer, XMX | The package's unpatched Mesa 26.3.2 with its Vulkan layer `VK_LAYER_XESS_xmx` (stock mode, the session default on Xe3 and Xe2) | XMX |

- **Without this project**: no Vulkan layer, no shim, none of the Proton hook's settings, vkd3d-proton with its own default extensions, and the game's own XeSS libraries. XeSS then runs its generic DP4a path (8-bit integer dot-product instructions), and its frame generation runs at 2x at most. Only a game with XeSS of its own can be measured this way.

**Method**:
- Every configuration ran twice in a row. The first run warms the shader caches up, and the second counts: every figure below is from the second run.
- Cyberpunk 2077, Forza Horizon 6 and the Black Myth: Wukong benchmark tool ran their built-in benchmarks, and their figures are the benchmarks' own.
- The other games were measured standing at a fixed spot for 2 minutes. Their figures are what the display showed: the images a second and the 1% low of the intervals between them, from the display's refreshes (with VRR, above 30 images a second, it refreshes once for each new image; an image that a newer one replaced before a refresh is not counted). **real**: the rendered frames a second. Latency is given where a run records it without debug logs ([section 4](#4-latency)).

**Settings and routes**:
- **Cyberpunk 2077**: with this project, `XESS=latest` runs the game with Intel's XeSS SDK 3.0.2 libraries in place of its own (`libxess.dll` 2.0.1.41, `libxess_fg.dll` 1.1.0.19).
- **Forza Horizon 6**: super resolution with the game's own XeSS, frame generation with its FSR on XeSS (`FSR=xess FSR_FG=inject`, [frame-generation.md](frame-generation.md#4-a-game-with-fsr-upscaling-and-no-fsr-frame-generation-fsr_fginject)). The scale factor is 1.5x in both: XeSS "Ultra Quality" and FSR "Quality".
- **Death Stranding 2, Wuthering Waves**: their own XeSS and XeSS frame generation.
- **Black Myth: Wukong benchmark tool**: its own XeSS super resolution.
- **CONTROL Resonant, Resident Evil Requiem**: with this project, `FSR=xess` runs their FSR 3 upscaling and frame generation on XeSS ([frame-generation.md](frame-generation.md#3-fsr-31-on-xess-fsrxess-and-fsr_fgxess)).
- **Resident Evil 4**: its super resolution is the game's own FSR 2 (it has no XeSS). With this project, `OFLOW_FG=1` adds XeSS frame generation from optical flow ([frame-generation.md](frame-generation.md#5-frame-generation-for-any-dx12-game-oflow_fg1)).

---

## 2. Results by Game

Each table has the three configurations of section 1 as rows. A cell without a result shows —, with the reason as its tooltip.

### Cyberpunk 2077

Built-in benchmark. Average fps, the benchmark's minimum in brackets.

| | SR | FG 2x | MFG 4x |
|---|---|---|---|
| SteamOS Mesa 26.1.2, without this project | 51.20 (43.74) | —\*<sup>1</sup> | —\*<sup>2</sup> |
| Mesa 26.3.2, without this project | 70.87 (59.70) | —\*<sup>1</sup> | —\*<sup>2</sup> |
| Stock 26.3.2 + layer, XMX | 75.97 (63.38) | 120.78 (102.11) | 189.38 (167.21) |

\*<sup>1</sup> The game's own XeSS-FG library (libxess_fg.dll 1.1.0.19) is too old: XeSS frame generation cannot be enabled without this project.<br>
\*<sup>2</sup> Without this project XeSS frame generation runs at most at 2x.

- Without this project but with Intel's XeSS SDK 3.0.2 libraries in place of the game's own (`XESS=latest`, and no layer, shim or other setting of this project), the game's XeSS frame generation does start, on the generic path: 97.48 fps (85.62) at 2x on Mesa 26.3.2, measured 2026-12-14. Its own `libxess_fg.dll` 1.1.0.19 is what keeps it off.

### Forza Horizon 6

Built-in benchmark. From the game's result screen: the frame rate, the GPU frame rate in brackets, and the game's average latency.

| | SR | FG 2x | MFG 4x |
|---|---|---|---|
| SteamOS Mesa 26.1.2, without this project | 45 (GPU 48.7), 65.4 ms | —\*<sup>1</sup> | —\*<sup>1</sup> |
| Mesa 26.3.2, without this project | 49 (GPU 53.3), 60.1 ms | —\*<sup>1</sup> | —\*<sup>1</sup> |
| Stock 26.3.2 + layer, XMX | 52 (GPU 57.6), 56.0 ms | 91 (GPU 56.6), 64.2 ms | 149 (GPU 53.4), 74.8 ms |

\*<sup>1</sup> The game has no XeSS frame generation of its own.

All figures of the result screen (frame rates in fps, latency in ms):

| Configuration | Mode | Frame rate | GPU | CPU render | Stutters | GPU-limited (%) | Latency |
|---|---|---|---|---|---|---|---|
| SteamOS Mesa 26.1.2, without this project | SR | 45 | 48.7 | 56.4 | 100 | 86.7 | 65.4 |
| Mesa 26.3.2, without this project | SR | 49 | 53.3 | 57.8 | 109 | 80.9 | 60.1 |
| Stock 26.3.2 + layer, XMX | SR | 52 | 57.6 | 55.7 | 112 | 56.8 | 56.0 |
| Stock 26.3.2 + layer, XMX | FG 2x | 91 | 56.6 | 54.2 | 69 | 80.8 | 64.2 |
| Stock 26.3.2 + layer, XMX | MFG 4x | 149 | 53.4 | 52.0 | 11 | 16.3 | 74.8 |

### Death Stranding 2

At one spot. Images shown a second, with their 1% low in brackets.

| | SR | FG 2x | MFG 4x |
|---|---|---|---|
| SteamOS Mesa 26.1.2, without this project | 28.0 (1% low 24.1)\*<sup>2</sup> | 44.2 (1% low 26.3)\*<sup>2</sup> | —\*<sup>1</sup> |
| Mesa 26.3.2, without this project | 30.4 (1% low 28.1)\*<sup>2</sup> | 50.6 (1% low 36.0) | —\*<sup>1</sup> |
| Stock 26.3.2 + layer, XMX | 32.9 (1% low 31.6) | 59.2 (1% low 53.8) | 99.7 (1% low 82.6) |

\*<sup>1</sup> Without this project XeSS frame generation runs at most at 2x.<br>
\*<sup>2</sup> mangoapp's figures: below 30 images a second the panel shows some images twice, which the display's count would add.

### Wuthering Waves

At one spot. Images shown a second, with their 1% low in brackets.

| | SR | FG 2x | MFG 4x |
|---|---|---|---|
| SteamOS Mesa 26.1.2, without this project | 43.9 (1% low 38.5) | 60.4\*<sup>1</sup> (1% low 30.8) | —\*<sup>2</sup> |
| Mesa 26.3.2, without this project | 46.6 (1% low 37.6) | 60.4\*<sup>1</sup> (1% low 30.8) | —\*<sup>2</sup> |
| Stock 26.3.2 + layer, XMX | 46.8 (1% low 34.7) | 81.6 (1% low 64.5) | 137.2 (1% low 96.3) |

\*<sup>1</sup> On the Arc B390 the game limits the frame rate without frame generation to 60 fps at most (on some GPUs the limit differs, for example 120); without this project the game's own frame generation stays at that limit.<br>
\*<sup>2</sup> Without this project XeSS frame generation runs at most at 2x.

- Measured by day: the game's light changes with its time of day and moves the frame rate by 8–10%.

### Black Myth: Wukong Benchmark Tool

Average fps, and in brackets the tool's maximum, minimum and 95% figures.

| | SR | FG 2x | MFG 4x |
|---|---|---|---|
| SteamOS Mesa 26.1.2, without this project | 30 (35 / 18 / 26) | —\*<sup>1</sup> | —\*<sup>1</sup> |
| Mesa 26.3.2, without this project | 36 (44 / 20 / 30) | —\*<sup>1</sup> | —\*<sup>1</sup> |
| Stock 26.3.2 + layer, XMX | 37 (46 / 21 / 31) | —\*<sup>2</sup> | —\*<sup>2</sup> |

\*<sup>1</sup> The game has no XeSS frame generation of its own.<br>
\*<sup>2</sup> Optical-flow frame generation (OFLOW_FG) does not reach this game's process yet: the game is started through a launcher executable.

### CONTROL Resonant

At one spot. Images shown a second, with their 1% low in brackets; with frame generation also the real (rendered) frame rate and the latency ([section 4](#4-latency)).

| | SR | FG 2x | MFG 4x |
|---|---|---|---|
| SteamOS Mesa 26.1.2, without this project | —\*<sup>1</sup> | —\*<sup>1</sup> | —\*<sup>1</sup> |
| Mesa 26.3.2, without this project | —\*<sup>1</sup> | —\*<sup>1</sup> | —\*<sup>1</sup> |
| Stock 26.3.2 + layer, XMX | 41.9 (1% low 40.4) | 72.2 (1% low 51.6), real 36.11, 23.4 ms | 123.5 (1% low 83.8), real 30.92, 22.1 ms |

\*<sup>1</sup> The game has no XeSS of its own: without this project it cannot run XeSS.

### Resident Evil Requiem

At one spot. Images shown a second, with their 1% low in brackets; with frame generation also the real (rendered) frame rate and the latency ([section 4](#4-latency)).

| | SR | FG 2x | MFG 4x |
|---|---|---|---|
| SteamOS Mesa 26.1.2, without this project | —\*<sup>1</sup> | —\*<sup>1</sup> | —\*<sup>1</sup> |
| Mesa 26.3.2, without this project | —\*<sup>1</sup> | —\*<sup>1</sup> | —\*<sup>1</sup> |
| Stock 26.3.2 + layer, XMX | 42.6 (1% low 31.8) | 80.1 (1% low 63.3), real 40.04, 27.1 ms | 136.1 (1% low 103.2), real 34.05, 34.7 ms |

\*<sup>1</sup> Without this project the game does not offer its own XeSS under Proton.

### Resident Evil 4

At one spot. Images shown a second, with their 1% low in brackets; with frame generation also the real (rendered) frame rate and the latency ([section 4](#4-latency)).

| | SR (the game's FSR 2) | FG 2x | MFG 4x |
|---|---|---|---|
| SteamOS Mesa 26.1.2, without this project | —\*<sup>1</sup> | —\*<sup>1</sup> | —\*<sup>1</sup> |
| Mesa 26.3.2, without this project | —\*<sup>1</sup> | —\*<sup>1</sup> | —\*<sup>1</sup> |
| Stock 26.3.2 + layer, XMX | 58.8 (1% low 47.0) | 90.9 (1% low 74.7), real 45.43, 15.4 ms | 144.0\*<sup>2</sup> (1% low 143.9), real 35.99, 27.6 ms |

\*<sup>1</sup> The game has no XeSS of its own: without this project it cannot run XeSS.<br>
\*<sup>2</sup> The display's refresh rate (144 Hz): every refresh showed a new image.

---

## 3. What the Tables Show

This project's rows include everything it turns on by default ([launch-options.md](launch-options.md#what-is-on-by-default)), not XMX alone.

- **Mesa 26.3.2 against SteamOS's own Mesa 26.1.2**, both without this project: 6% (Wuthering Waves) to 38% (Cyberpunk 2077) more frames.
- **Super resolution on XMX against DP4a on Mesa 26.3.2**: 3–8% more frames: 8% in Death Stranding 2, 7% in Cyberpunk 2077, 6% in Forza Horizon 6 and 3% in the Black Myth: Wukong benchmark tool; about the same in Wuthering Waves.
- **Frame generation**: without this project, XeSS frame generation runs at 2x at most, and only where the game's own XeSS frame generation works under Proton. With this project it runs at 2x to 6x; some games also need `XESS=latest`, such as Cyberpunk 2077, whose own XeSS-FG library is too old. A game with a suitable FSR can run XeSS frame generation through it ([frame-generation.md](frame-generation.md#how-different-fsr-versions-behave)), such as Forza Horizon 6 and CONTROL Resonant. Any D3D12 game can have frame generation from optical flow on the final image (`OFLOW_FG=1`), much like AMD Fluid Motion Frames or NVIDIA Smooth Motion.
- **Frames shown are not frames rendered**: with frame generation fewer frames are rendered. Resident Evil 4 rendered 58.8 frames a second without it, 45.43 at 2x and 35.99 at 4x.

### Pacing On and Off

The layer's pacing (`XMX_LAYER_PACE`, on by default with frame generation, [frame-generation.md](frame-generation.md#the-displays-limit)) against `XMX_LAYER_PACE=0`, the rest as in section 2. Images shown a second, with their 1% low in brackets.

| | FG 2x | FG 2x, pacing off | MFG 4x | MFG 4x, pacing off |
|---|---|---|---|---|
| Cyberpunk 2077 | 120.5 (81.9) | 115.5 (54.4) | 142.5 (143.9) | 128.6 (73.7) |
| Forza Horizon 6 | 90.7 (45.0) | 90.3 (36.0) | 134.9 (67.0) | 113.0 (47.2) |
| Death Stranding 2 | 59.2 (53.8) | 59.2 (36.1) | 99.7 (82.6) | 74.9 (36.7) |
| Wuthering Waves | 81.6 (64.5) | 84.2 (49.7) | 137.2 (96.3) | 95.4 (49.4) |
| CONTROL Resonant | 72.2 (51.6) | 71.6 (38.4) | 123.5 (83.8) | 92.7 (48.0) |
| Resident Evil Requiem | 80.1 (63.3) | 79.9 (44.8) | 136.1 (103.2) | 101.6 (55.1) |
| Resident Evil 4 | 90.9 (74.7) | 90.2 (53.7) | 144.0 (143.9) | 143.6 (138.0) |

- The benchmarks' own figures hardly change: Cyberpunk 2077 120.12 and 189.51 fps with the pacing, 120.96 and 190.74 without; Forza Horizon 6 90 and 149 FPS, 91 and 150.
- Without the pacing a frame's images are handed over together: at 4x a newer one replaces some of them before the display shows them, and the 1% low comes from the long gap after each frame's images.
- Wuthering Waves' figures move with its light by 8–10% ([section 2](#wuthering-waves)).

---

## 4. Latency

The latency in the tables is the frame generation DLL's figure on the FSR routes and with `OFLOW_FG` (from the start of a frame to the end of its `Present`), and Forza Horizon 6's own average latency from its result screen. The other games give one only with debug logs, which these runs did not have. The two figures measure different things: compare a figure only with the same game's. The low latency was on in every run with frame generation and this project, as it is by default.

Resident Evil Requiem's higher latency at 4x comes with XeSS-FG's `Present` on a thread of its own, the default on the FSR routes; `XESS_ASYNC=0` keeps it on the game's thread ([launch-options.md](launch-options.md#common)).
