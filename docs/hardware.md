# Supported Hardware

An Intel GPU with **XMX** engines (Xe Matrix Extensions, hardware matrix units) on the Linux `xe` or `i915` kernel driver. `lspci -nn | grep -E "VGA|Display"` shows your GPU and its PCI ID: `[8086:e20b]` is `0xE20B`.

"Tested" means that XeSS ran on XMX on that GPU. The others are detected, but nobody has reported a result yet; post yours in [Game reports](https://github.com/HHHHanasak1/xess-xmx-linux/discussions/categories/game-reports).

## Xe3 (Panther Lake, Wildcat Lake)

| GPU | PCI ID | Tested |
|---|---|---|
| Arc B390 | `0xB080`, `0xB082` | Yes, the project's own device (ONEXPLAYER 3, SteamOS) |
| Arc B370 | `0xB081`, `0xB083` | No |
| Arc Pro B390 | `0xB084`, `0xB086` | No |
| Arc Pro B370 | `0xB085`, `0xB087` | No |
| Intel Graphics (Panther Lake) | `0xB08F`, `0xB090`, `0xB0A0`, `0xB0B0` | No |
| Intel Graphics (Wildcat Lake) | `0xFD80`, `0xFD81` | No |

## Xe2 (Battlemage, Lunar Lake)

| GPU | PCI ID | Tested |
|---|---|---|
| Arc B580 | `0xE20B` | By users ([#16](https://github.com/HHHHanasak1/xess-xmx-linux/issues/16), [#117](https://github.com/HHHHanasak1/xess-xmx-linux/issues/117)) |
| Arc B570 | `0xE20C` | By a user ([#110](https://github.com/HHHHanasak1/xess-xmx-linux/issues/110)) |
| Arc Pro B50 | `0xE212` | No |
| Arc Pro B60 | `0xE211` | No |
| Arc Pro B65 | `0xE222` | No |
| Arc Pro B70 | `0xE223` | No |
| Arc 130V, 140V (Lunar Lake) | `0x64A0` | By users: 130V ([#122](https://github.com/HHHHanasak1/xess-xmx-linux/issues/122)), 140V in an MSI Claw 8 AI+ ([Reddit](https://www.reddit.com/r/MSIClaw/comments/1yjuwjh/msi_claw_8_ai_on_steamos_310_xessxmx_works_but/)) |
| Intel Graphics (Lunar Lake) | `0x6420`, `0x64B0` | No |
| Other Battlemage | `0xE202`, `0xE209`, `0xE20D`, `0xE210`, `0xE215`, `0xE216`, `0xE220`, `0xE221` | No |

## Xe-HPG (Alchemist)

| GPU | PCI ID | Tested |
|---|---|---|
| Arc A770 | `0x56A0` | By a user ([#89](https://github.com/HHHHanasak1/xess-xmx-linux/issues/89)) |
| Arc A750 | `0x56A1` | By a user ([#113](https://github.com/HHHHanasak1/xess-xmx-linux/issues/113)) |
| Arc A580 | `0x56A2` | No |
| Arc A380 | `0x56A5` | No |
| Arc A310 | `0x56A6` | By a user ([#28](https://github.com/HHHHanasak1/xess-xmx-linux/issues/28)) |
| Arc A770M, A730M, A570M, A550M, A530M, A370M, A350M | `0x5690`, `0x5691`, `0x5696`, `0x5692`, `0x5697`, `0x5693`, `0x5694` | No |
| Arc Pro A60, A60M, A40/A50, A30M | `0x56B3`, `0x56B2`, `0x56B1`, `0x56B0` | No |
| Arc A750E, A580E, A380E, A370E, A350E, A310E | `0x56BE`, `0x56BF`, `0x56BA`, `0x56BC`, `0x56BD`, `0x56BB` | No |

## Xe-LPG+ (Arrow Lake-H)

| GPU | PCI ID | Tested |
|---|---|---|
| Arc 130T, 140T | `0x7D51` | No |
| Intel Graphics | `0x7DD1` | No |

## Default Driver

* **The Xe2 and Xe3 GPUs above:** the package's unpatched Mesa 26.3.3 with its Vulkan layer (stock mode).
* **Xe-HPG, Xe-LPG+, and an Xe2 or Xe3 PCI ID that is not listed above:** the patched Mesa 26.3.3.

How to switch is in [drivers.md](drivers.md#choosing-a-driver).

## Not Supported

* **GPUs without XMX units:** Iris Xe, UHD Graphics, Meteor Lake, and every Arrow Lake except Arrow Lake-H. XeSS stays on DP4a there.
* **Nova Lake:** not detected yet.
