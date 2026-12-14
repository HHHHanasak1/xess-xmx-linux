# Performance

One set of measurements of release 20261213. Eight games were measured without this project and with it, each with super resolution alone and with frame generation at 2x and 4x.

---

## 1. What Was Measured

Tested on an Arc B390 (Xe3).

**Configurations** (the rows of every table):

| Row | Driver | XeSS runs on |
|---|---|---|
| SteamOS Mesa 26.1.2, without this project | SteamOS's own Mesa 26.1.2 | DP4a |
| Mesa 26.3.2, without this project | Mesa 26.3.2 as released: built from Mesa's release tarball without any patch of this project, with the per-game defaults (`driconf`) of its own version, as a distribution ships it | DP4a |
| Stock 26.3.2 + layer, XMX | The package's unpatched Mesa 26.3.2 with its Vulkan layer `VK_LAYER_XESS_xmx` (stock mode, the session default on Xe2) | XMX |
| Perf 26.3.2, XMX | The package's Mesa 26.3.2 with the performance series, with the layer (perf mode; for now for Xe3 only, where it is the session default) | XMX |

- **Without this project**: no Vulkan layer, no shim, none of the Proton hook's settings, vkd3d-proton with its own default extensions, and the game's own XeSS libraries. XeSS then runs its generic DP4a path (8-bit integer dot-product instructions), and its frame generation runs at 2x at most. Only a game with XeSS of its own can be measured this way.

**Method**:
- Every configuration ran twice in a row. The first run warms the shader caches up, and the second counts: every figure below is from the second run.
- Cyberpunk 2077, Forza Horizon 6 and the Black Myth: Wukong benchmark tool ran their built-in benchmarks.
- The other games were measured standing at a fixed spot.
- **Figures**: frames shown per second, unless marked **real** (rendered frames per second). **1% low** is mangoapp's. Latency is given where a run records it without debug logs ([section 4](#4-latency)).

**Settings and routes**:
- **Cyberpunk 2077**: with this project, `XESS=latest` runs the game with Intel's XeSS SDK 3.0.2 libraries in place of its own (`libxess.dll` 2.0.1.41, `libxess_fg.dll` 1.1.0.19).
- **Forza Horizon 6**: super resolution with the game's own XeSS, frame generation with its FSR on XeSS (`FSR=xess FSR_FG=inject`, [frame-generation.md](frame-generation.md#4-a-game-with-fsr-upscaling-and-no-fsr-frame-generation-fsr_fginject)). The scale factor is 1.5x in both: XeSS "Ultra Quality" and FSR "Quality".
- **Death Stranding 2, Wuthering Waves**: their own XeSS and XeSS frame generation.
- **Black Myth: Wukong benchmark tool**: its own XeSS super resolution.
- **CONTROL Resonant, Resident Evil Requiem**: with this project, `FSR=xess` runs their FSR 3 upscaling and frame generation on XeSS ([frame-generation.md](frame-generation.md#3-fsr-31-on-xess-fsrxess-and-fsr_fgxess)).
- **Resident Evil 4**: its super resolution is the game's own FSR 2 (it has no XeSS). With this project, `OFLOW_FG=1` adds XeSS frame generation from optical flow ([frame-generation.md](frame-generation.md#5-frame-generation-for-any-dx12-game-oflow_fg1)).

---

## 2. Results by Game

Each table has the four configurations of section 1 as rows. A cell without a result shows —, with the reason as its tooltip.

### Cyberpunk 2077

Built-in benchmark. Average fps, the benchmark's minimum in brackets.

| | SR | FG 2x | MFG 4x |
|---|---|---|---|
| SteamOS Mesa 26.1.2, without this project | 49.39 (41.98) | —\*<sup>1</sup> | —\*<sup>2</sup> |
| Mesa 26.3.2, without this project | 67.03 (56.60) | —\*<sup>1</sup> | —\*<sup>2</sup> |
| Stock 26.3.2 + layer, XMX | 71.71 (60.26) | 110.36 (91.92) | 170.55 (153.78) |
| Perf 26.3.2, XMX | 71.66 (60.42) | 111.54 (93.40) | 174.81 (156.27) |

\*<sup>1</sup> The game's own XeSS-FG library (libxess_fg.dll 1.1.0.19) is too old: XeSS frame generation cannot be enabled without this project.<br>
\*<sup>2</sup> Without this project XeSS frame generation runs at most at 2x.

- Without this project but with Intel's XeSS SDK 3.0.2 libraries in place of the game's own (`XESS=latest`, and no layer, shim or other setting of this project), the game's XeSS frame generation does start, on the generic path: 97.48 fps (85.62) at 2x on Mesa 26.3.2, measured 2026-12-14. Its own `libxess_fg.dll` 1.1.0.19 is what keeps it off.

### Forza Horizon 6

Built-in benchmark. From the game's result screen: the frame rate, the GPU frame rate in brackets, and the game's average latency.

| | SR | FG 2x | MFG 4x |
|---|---|---|---|
| SteamOS Mesa 26.1.2, without this project | 44 (GPU 46.9), 67.9 ms | —\*<sup>1</sup> | —\*<sup>1</sup> |
| Mesa 26.3.2, without this project | 47 (GPU 51.0), 62.8 ms | —\*<sup>1</sup> | —\*<sup>1</sup> |
| Stock 26.3.2 + layer, XMX | 50 (GPU 55.3), 58.1 ms | 85 (GPU 54.1), 69.0 ms | 137 (GPU 47.5), 87.3 ms |
| Perf 26.3.2, XMX | 50 (GPU 54.6), 58.8 ms | 84 (GPU 53.8), 69.4 ms | 138 (GPU 47.5), 86.0 ms |

\*<sup>1</sup> The game has no XeSS frame generation of its own.

All figures of the result screen (frame rates in fps, latency in ms):

| Configuration | Mode | Frame rate | GPU | CPU render | Stutters | GPU-limited (%) | Latency |
|---|---|---|---|---|---|---|---|
| SteamOS Mesa 26.1.2, without this project | SR | 44 | 46.9 | 55.9 | 96 | 86.2 | 67.9 |
| Mesa 26.3.2, without this project | SR | 47 | 51.0 | 57.8 | 99 | 84.9 | 62.8 |
| Stock 26.3.2 + layer, XMX | SR | 50 | 55.3 | 55.7 | 106 | 68.6 | 58.1 |
| Stock 26.3.2 + layer, XMX | FG 2x | 85 | 54.1 | 53.2 | 42 | 84.5 | 69.0 |
| Stock 26.3.2 + layer, XMX | MFG 4x | 137 | 47.5 | 51.5 | 6 | 25.1 | 87.3 |
| Perf 26.3.2, XMX | SR | 50 | 54.6 | 55.8 | 113 | 70.9 | 58.8 |
| Perf 26.3.2, XMX | FG 2x | 84 | 53.8 | 53.0 | 43 | 83.8 | 69.4 |
| Perf 26.3.2, XMX | MFG 4x | 138 | 47.5 | 52.0 | 2 | 20.8 | 86.0 |

### Death Stranding 2

At one spot. Fps, with the 1% low in brackets.

| | SR | FG 2x | MFG 4x |
|---|---|---|---|
| SteamOS Mesa 26.1.2, without this project | 27.4 (1% low 24.1) | 43.5 (1% low 26.4) | —\*<sup>1</sup> |
| Mesa 26.3.2, without this project | 29.3 (1% low 25.8) | 47.9 (1% low 32.8) | —\*<sup>1</sup> |
| Stock 26.3.2 + layer, XMX | 26.4 (1% low 19.3) | 51.5 (1% low 21.8) | 95.3 (1% low 27.9) |
| Perf 26.3.2, XMX | 26.5 (1% low 19.6) | 52.0 (1% low 22.5) | 94.8 (1% low 27.2) |

\*<sup>1</sup> Without this project XeSS frame generation runs at most at 2x.

- With super resolution alone this project is about 10% slower here. The cause is being investigated; it is not the driver build, vkd3d-proton's descriptor heap mode or the layer's three modes.
- The 1% lows with frame generation are lower: a known open issue, where the frames of a game's own XeSS frame generation are presented in pairs with a long gap after each.

### Wuthering Waves

At one spot. Fps, with the 1% low in brackets.

| | SR | FG 2x | MFG 4x |
|---|---|---|---|
| SteamOS Mesa 26.1.2, without this project | 43.5 (1% low 38.1) | 59.9\*<sup>1</sup> (1% low 28.0) | —\*<sup>2</sup> |
| Mesa 26.3.2, without this project | 43.3 (1% low 38.6) | 60.0\*<sup>1</sup> (1% low 26.1) | —\*<sup>2</sup> |
| Stock 26.3.2 + layer, XMX | 43.7 (1% low 33.7) | 75.4 (1% low 34.9) | 128.4 (1% low 40.4) |
| Perf 26.3.2, XMX | 41.4 (1% low 32.5) | 78.3 (1% low 36.0) | 144.5 (1% low 54.6) |

\*<sup>1</sup> On the Arc B390 the game limits the frame rate without frame generation to 60 fps at most (on some GPUs the limit differs, for example 120); without this project the game's own frame generation stays at that limit.<br>
\*<sup>2</sup> Without this project XeSS frame generation runs at most at 2x.

- Changes in the game's lighting and weather make its frame rate vary widely, so this table cannot tell stock and perf apart.

### Black Myth: Wukong Benchmark Tool

Average fps, and in brackets the tool's maximum, minimum and 95% figures.

| | SR | FG 2x | MFG 4x |
|---|---|---|---|
| SteamOS Mesa 26.1.2, without this project | 30 (35 / 20 / 26) | —\*<sup>1</sup> | —\*<sup>1</sup> |
| Mesa 26.3.2, without this project | 36 (43 / 22 / 30) | —\*<sup>1</sup> | —\*<sup>1</sup> |
| Stock 26.3.2 + layer, XMX | 37 (44 / 20 / 31) | —\*<sup>2</sup> | —\*<sup>2</sup> |
| Perf 26.3.2, XMX | 37 (43 / 22 / 31) | —\*<sup>2</sup> | —\*<sup>2</sup> |

\*<sup>1</sup> The game has no XeSS frame generation of its own.<br>
\*<sup>2</sup> Optical-flow frame generation (OFLOW_FG) does not reach this game's process yet: the game is started through a launcher executable.

### CONTROL Resonant

At one spot. Fps, with the 1% low in brackets; with frame generation also the real (rendered) frame rate and the latency ([section 4](#4-latency)).

| | SR | FG 2x | MFG 4x |
|---|---|---|---|
| SteamOS Mesa 26.1.2, without this project | —\*<sup>1</sup> | —\*<sup>1</sup> | —\*<sup>1</sup> |
| Mesa 26.3.2, without this project | —\*<sup>1</sup> | —\*<sup>1</sup> | —\*<sup>1</sup> |
| Stock 26.3.2 + layer, XMX | 40.5 (1% low 39.4) | 68.4 (1% low 28.1), real 34.08, 27.9 ms | 114.9 (1% low 38.4), real 28.72, 22.9 ms |
| Perf 26.3.2, XMX | 40.6 (1% low 39.4) | 65.9 (1% low 26.2), real 32.99, 22.6 ms | 114.3 (1% low 40.6), real 28.57, 23.7 ms |

\*<sup>1</sup> The game has no XeSS of its own: without this project it cannot run XeSS.

### Resident Evil Requiem

At one spot. Fps, with the 1% low in brackets; with frame generation also the real (rendered) frame rate and the latency ([section 4](#4-latency)).

| | SR | FG 2x | MFG 4x |
|---|---|---|---|
| SteamOS Mesa 26.1.2, without this project | —\*<sup>1</sup> | —\*<sup>1</sup> | —\*<sup>1</sup> |
| Mesa 26.3.2, without this project | —\*<sup>1</sup> | —\*<sup>1</sup> | —\*<sup>1</sup> |
| Stock 26.3.2 + layer, XMX | 41.5 (1% low 30.6) | 75.0 (1% low 36.1), real 37.48, 30.0 ms | 123.6 (1% low 39.7), real 30.87, 48.4 ms |
| Perf 26.3.2, XMX | 42.1 (1% low 31.9) | 75.6 (1% low 35.2), real 37.74, 29.4 ms | 126.1 (1% low 40.5), real 31.47, 47.3 ms |

\*<sup>1</sup> Without this project the game does not offer its own XeSS under Proton.

### Resident Evil 4

At one spot. Fps, with the 1% low in brackets; with frame generation also the real (rendered) frame rate and the latency ([section 4](#4-latency)).

| | SR (the game's FSR 2) | FG 2x | MFG 4x |
|---|---|---|---|
| SteamOS Mesa 26.1.2, without this project | —\*<sup>1</sup> | —\*<sup>1</sup> | —\*<sup>1</sup> |
| Mesa 26.3.2, without this project | —\*<sup>1</sup> | —\*<sup>1</sup> | —\*<sup>1</sup> |
| Stock 26.3.2 + layer, XMX | 55.7 (1% low 47.2) | 83.3 (1% low 38.3), real 41.69, 16.3 ms | 132.0 (1% low 42.4), real 32.99, 25.3 ms |
| Perf 26.3.2, XMX | 56.2 (1% low 45.3) | 84.9 (1% low 39.3), real 42.46, 16.7 ms | 131.5 (1% low 44.0), real 32.85, 26.4 ms |

\*<sup>1</sup> The game has no XeSS of its own: without this project it cannot run XeSS.

---

## 3. What the Tables Show

This project's rows include everything it turns on by default ([launch-options.md](launch-options.md#what-is-on-by-default)), not XMX alone.

- **Mesa 26.3.2 against SteamOS's own Mesa 26.1.2**, both without this project: 7% (Forza Horizon 6, Death Stranding 2) to 36% (Cyberpunk 2077) more frames; about the same in Wuthering Waves.
- **Super resolution on XMX against DP4a on Mesa 26.3.2**: about 5% more frames: 7% in Cyberpunk 2077, 6% in Forza Horizon 6 and 3% in the Black Myth: Wukong benchmark tool. Death Stranding 2 is the exception: super resolution alone runs about 10% slower there with this project ([section 2](#death-stranding-2)).
- **Frame generation**: without this project, XeSS frame generation runs at 2x at most, and only where the game's own XeSS frame generation works under Proton. With this project it runs at 2x to 6x; some games also need `XESS=latest`, such as Cyberpunk 2077, whose own XeSS-FG library is too old. A game with a suitable FSR can run XeSS frame generation through it ([frame-generation.md](frame-generation.md#how-different-fsr-versions-behave)), such as Forza Horizon 6 and CONTROL Resonant. Any D3D12 game can have frame generation from optical flow on the final image (`OFLOW_FG=1`), much like AMD Fluid Motion Frames or NVIDIA Smooth Motion.
- **Frames shown are not frames rendered**: with frame generation fewer frames are rendered. In stock mode Resident Evil 4 rendered 55.7 frames a second without it, 41.69 at 2x and 32.99 at 4x.
- **Stock and perf**: only this project's improvements to Mesa are perf's own. Its other improvements, such as the layer and the shim, raise the stock driver's frame rates as well, so the difference between the two drivers in these tables is much smaller than the gains in the [release notes of 20261213](https://github.com/HHHHanasak1/xess-xmx-linux/releases/tag/20261213).

---

## 4. Latency

The latency in the tables is the frame generation DLL's figure on the FSR routes and with `OFLOW_FG` (from the start of a frame to the end of its `Present`), and Forza Horizon 6's own average latency from its result screen. The other games give one only with debug logs, which these runs did not have. The two figures measure different things: compare a figure only with the same game's. The low latency was on in every run with frame generation and this project, as it is by default.

Resident Evil Requiem's higher latency at 4x comes with XeSS-FG's `Present` on a thread of its own, the default on the FSR routes; `XESS_ASYNC=0` keeps it on the game's thread ([launch-options.md](launch-options.md#common)).
