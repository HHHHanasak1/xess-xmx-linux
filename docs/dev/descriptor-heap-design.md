# Descriptor Heap Support in `VK_LAYER_XESS_xmx` (Design)

**Problem.** XeSS falls back to DP4a whenever vkd3d-proton binds D3D12 descriptors through `VK_EXT_descriptor_heap`, which is vkd3d-proton's default from 3.2 on, unless the layer serves that mode (section 8). To keep XMX, the package turned the extension off for every D3D12 game (`VKD3D_DISABLE_EXTENSIONS=VK_EXT_descriptor_buffer,VK_EXT_descriptor_heap,VK_KHR_present_wait2`; it still does by default, and `XESS_HEAP=1` in a game's launch options leaves the heap mode on for that game in perf and stock mode and with `xmx-stock.sh`, section 4.8). Those games then run on vkd3d-proton's older descriptor model. That model costs more CPU in vkd3d-proton and in Mesa ANV, and the difference matters most when the CPU or the power budget is the limit, for example a handheld at 35 W in a busy city scene. With XeSS off, heap mode measured +1.6% in Wuthering Waves even in a GPU-bound scene (Arc B390 at 22 W: 35.6 against 35.0 fps, 3+3 runs).

**Why the layer's classic path cannot serve heap mode.** The layer binds a kernel's surfaces through a descriptor set of its own. At every dispatch it copies (`VkCopyDescriptorSet`) the kernel's descriptors out of vkd3d-proton's classic descriptor heap, which is a `MUTABLE` descriptor set, into that set. In heap mode vkd3d-proton has no descriptor sets and no pipeline layouts: a placeholder pipeline arrives with `layout = VK_NULL_HANDLE`. Before the layer served heap mode (section 8), it logged `kernel ...: unknown pipeline layout` (or, for the self-test, `self-test placeholder NOT answered`), and XeSS fell back to DP4a.

**Result of this study.** On an unpatched ANV, a kernel that addresses its surfaces through binding-table indices (as XeSS's CM kernels are compiled today) cannot reach descriptors in a `VK_EXT_descriptor_heap` resource heap (sections 3.4 and 3.6). The way that works is the one ANV uses for its own shaders: compile the kernels with **bindless surfaces** and let the layer's prologue compute each surface's bindless handle from vkd3d-proton's push data, the heap offset ANV passes in the inline data, and constants from the pipeline's descriptor mapping. IGC 2.10.10 compiles XeSS kernels that way (section 4.2, checked offline). The CPU then does nothing per dispatch: no descriptor set, no copy, no bind. Estimated effort is 10–12 working days, with a first single-kernel spike after 3–4 days (section 4.10).

**Status (2026-12-11).** A capture from Wuthering Waves answered the open questions (section 5.1). Its main consequences: buffer surfaces must use the raw half of vkd3d-proton's descriptor; the push data has to be loaded because the table starts are not contiguous; and XeSS's only samplers are static ones. A spike serving all kernels this way (`XMX_LAYER_HEAP_SERVE`, section 7) ran on an Arc B390 on 2026-12-06: all 216 kernel pipelines of Wuthering Waves served in heap mode, correct images with XeSS SR and FG 4x, no GPU faults, and the same frame rates as the classic path. Since 2026-12-07 the layer serves heap mode whenever vkd3d-proton uses it, with no variable (section 8): it answers the shim's self-test in that mode only after a heap self-test, and lists a kernel it cannot bind in `compile_failed.txt` as the classic path does, on a line that ends in ` heap` (section 8, "Refusals"). Whether vkd3d-proton uses it stays opt-in per game, by the owner's decision (section 4.8): the package keeps turning `VK_EXT_descriptor_heap` off, and `XESS_HEAP=1` in a game's launch options takes it out of `VKD3D_DISABLE_EXTENSIONS` for that game (perf and stock mode, also `xmx-stock.sh`: the layer on a Mesa without the XMX patches). Heap mode saves CPU time (about 3% of the game's CPU time per rendered frame in Wuthering Waves, section 8), which raises the frame rate only where the CPU holds it, and costs GPU time in XeSS's kernels (2-4%); on the GPU-bound handheld measured it brought no frames. Since 2026-12-08 it also gives up two modes the layer has on by default on the classic heap: `XMX_LAYER_FSR=fixed` leaves heap pipelines as they are made, and `XMX_LAYER_FILL=cs` turns itself off (in Wuthering Waves 3.0% of the graphics pipelines' GPU time and about 0.6 ms of GPU time per rendered frame); the measurements of section 8 were made before both. `XMX_LAYER_HEAP_LOG` (section 6) and `XMX_LAYER_HEAP_DUMP` are developer tools, only in the layer of the debug archive (`XMX_LAYER_TOOLS=1`).

Sources read for this document: vkd3d-proton **v3.2** (`libs/vkd3d/state.c`, `command.c`, `vkd3d_private.h`, `include/vkd3d_shader.h`), Mesa **26.3.1** (`src/intel/vulkan/anv_*.c`, `genX_cmd_*.c`, `anv_va.c`, `src/vulkan/runtime/vk_nir_lower_descriptor_heaps.c`), Vulkan-Headers 1.4.350, the `VK_EXT_descriptor_heap` chapter and proposal in Vulkan-Docs. "Verified" below means read in that source, or measured where it says so. The capture build (`XMX_LAYER_HEAP_LOG`, section 6) is for the facts that only a real game shows.

---

## 1. Terms

| Term | Meaning here |
|---|---|
| table `t` | The `t`-th root descriptor table of a D3D12 root signature, counting only descriptor-table parameters (vkd3d-proton's `table_index`). XeSS uses one single-descriptor table per kernel surface. |
| `dto` | vkd3d-proton's `descriptor_table_offset`: the byte offset of table 0's start index in the push block. |
| `push[o]` | The 32-bit word at byte `o` of the push data (`vkCmdPushDataEXT`; on ANV the same storage as push constants). |
| RSS | `RENDER_SURFACE_STATE`, 64 bytes (`ANV_SURFACE_STATE_SIZE`). |
| CML | The layer's kernel image (`cmk.h`: 472-byte CMK header + `gc_off` + flags + code): `nsurf`, `bti[k]`, `table_idx[k]`, `elem[k]`, cross-thread data. |

---

## 2. (a) vkd3d-proton 3.2 in Heap Mode

### 2.1 When It Is On

`VK_EXT_descriptor_heap` is used when the device exposes it with `descriptorHeap`, `minStorageBufferOffsetAlignment <= 16`, no descriptor QA and no profiling build (`vkd3d_bindless_state_init_heap`, `state.c` ~7950). The extension can be turned off with `VKD3D_DISABLE_EXTENSIONS=VK_EXT_descriptor_heap` or `VKD3D_CONFIG=no_descriptor_heap` (`device.c:145`). With heap mode on, `bindless_state.flags` gets `VKD3D_BINDLESS_HEAP | VKD3D_BINDLESS_MUTABLE_EMBEDDED | VKD3D_BINDLESS_RAW_SSBO | ...` (`state.c:8122`).

### 2.2 Layout of the Resource Heap

From `vkd3d_bindless_state_init_heap` (verified), with ANV's sizes (section 3.1):

* `cbv_srv_uav_size` starts as `max(imageDescriptorSize, bufferDescriptorSize)` = 64. vkd3d-proton then wants a texel buffer **and** an SSBO in one D3D12 descriptor: `minimum_buffer_offset = align(max(texel buffer sizes), bufferDescriptorAlignment)` = 64 and the unified size `log2ceil(64 + ssbo_size)` = 128. That size is used when `128 * (2^20 - 2^15) <= maxResourceHeapSize` (ANV: 2 GiB). **One D3D12 CBV/SRV/UAV descriptor is therefore 128 bytes on ANV.**
* `packed_raw_buffer_offset = max(64, 128 / 2)` = **64**. Bytes `[0, 64)` of a descriptor hold the image or texel-buffer RSS, and bytes `[64, 128)` the raw SSBO RSS of the same resource. For a buffer UAV with a counter, the lower half is a texel buffer of the **counter** ("Has UAV counter: Texel buffer points to counter"). Without a counter it is a typed alias of the resource.
* `redzone_size = bufferDescriptorSize * 4` = **256** bytes of meta descriptors at the start of the heap (descriptor QA, robustness, raw-VA UAV counters). D3D12 index `i` lives at heap byte `256 + 128 * i`.
* `sampler_size` = `samplerDescriptorSize` = **32** (no redzone in the sampler heap).

### 2.3 Push Data Layout of a Root Signature

`d3d12_root_signature_init_push_constants` (`state.c:663`, the same layout as the classic path):

1. Root descriptors that become raw VAs: 8 bytes each, first.
2. Root constants (`constant_index` = byte offset / 4).
3. `dto` = the size so far; then one 32-bit start index per descriptor table: table `t` at `dto + 4t`.
4. Heap mode only: when the root cost is at most 60 dwords, an "inline redzone" of 12 bytes at `align(cost * 4, 8)`: the heap's VA after the redzone (`va + redzone`, 8 bytes) and the D3D12 heap's descriptor count (4 bytes). It is mapped as two `PUSH_DATA` uniform buffers (set 100, bindings 1 and 2).

`maxPushDataSize` is 256 on ANV. vkd3d-proton does not fall back to a push UBO in heap mode ("guaranteed to be at least 256").

### 2.4 Compute Pipeline Creation

`vkd3d_create_compute_pipeline` / `vkd3d_setup_shader_stage` (`state.c:3486`, `3182`):

* `VkComputePipelineCreateInfo.layout` = `root_signature->compute.vk_pipeline_layout`. In heap mode no pipeline layout is ever created (`d3d12_root_signature_init_global` skips `vkd3d_create_pipeline_layout_for_stage_mask`), so this is **`VK_NULL_HANDLE`**.
* `pNext` of the create info: `VkPipelineCreateFlags2CreateInfo` with **`VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT`** (`0x1000000000`), plus `FAIL_ON_PIPELINE_COMPILE_REQUIRED` when only a module identifier is passed (the layer hides `VK_EXT_shader_module_identifier`, so vkd3d-proton always gives SPIR-V) and `DISABLE_OPTIMIZATION` when the shader asks for it. `VkPipelineCreationFeedbackCreateInfo` is added only with `VKD3D_CONFIG=pipeline_library_log`.
* `stage.pNext` = the root signature's **`VkShaderDescriptorSetAndBindingMappingInfoEXT`** (asserted to be the chain's last element), with `VkPipelineShaderStageRequiredSubgroupSizeCreateInfo` prepended for wave-size shaders. `stage.module` is a real `VkShaderModule` from `vkCreateShaderModule`, so the layer's placeholder scan in `x_CreateShaderModule` works unchanged.

### 2.5 The Mapping Entries

In heap mode, sets and bindings are only names that link SPIR-V to the mapping (`include/vkd3d_shader.h`): `VKD3D_SHADER_TABLES_VIRTUAL_DESCRIPTOR_SET_BASE = 0` ("binding encodes constant offset"), `GLOBAL_HEAP = 100`, `STATIC_SAMPLERS = 101`, `ROOT_CONSTANTS = 102`, `ROOT_DESCRIPTORS = 103`.

| Root signature element | `descriptorSet` | Bindings | `resourceMask` | Source and data |
|---|---|---|---|---|
| Descriptor table `t`: samplers | `t` | `0..UINT32_MAX` | `SAMPLER` | `HEAP_WITH_PUSH_INDEX`: `heapOffset 0`, `pushOffset dto + 4t`, `heapIndexStride = heapArrayStride = 32` |
| Table `t`: images and texel buffers | `t` | `0..UINT32_MAX` | `SAMPLED_IMAGE \| READ_ONLY_IMAGE \| READ_WRITE_IMAGE` | `HEAP_WITH_PUSH_INDEX`: `heapOffset 256`, `pushOffset dto + 4t`, strides 128 |
| Table `t`: raw buffers | `t` | `0..UINT32_MAX` | `UBO \| RO_SSBO \| RW_SSBO \| ACCEL` | as images, `heapOffset 256 + 64` |
| Root CBV/SRV/UAV (raw VA) `i` | 103 | `i` | `ALL` | `PUSH_ADDRESS`: `pushAddressOffset 8i` |
| Static sampler `i` | 101 | `i` | `SAMPLER` | `HEAP_WITH_CONSTANT_OFFSET` with `pEmbeddedSampler` |
| SM 6.6 heap (images / buffers / samplers) | 100 | 0 | per type | `HEAP_WITH_CONSTANT_OFFSET`, `heapOffset 256` (`+ 64` for buffers), stride 128 / 32 |
| Root constants read as a UBO | 102 | 0 | `UBO` | `PUSH_DATA`, offset 0 |
| Heap meta descriptors | 100 | 1..4 | `RO/RW_SSBO` | `HEAP_WITH_CONSTANT_OFFSET`, `heapOffset 0` |
| Inline redzone (cost ≤ 60) | 100 | 1 and 2 | `UBO` | `PUSH_DATA` at the redzone offset and +8 |

The Mesa runtime turns a `HEAP_WITH_PUSH_INDEX` access into the heap byte offset `heapOffset + push[pushOffset] * heapIndexStride + (binding - firstBinding + arrayIndex) * heapArrayStride` (`vk_build_descriptor_heap_offset`, verified). For XeSS's surface `k`, with `t = table_idx[k]` and `e = elem[k]`:

```
image / texel buffer RSS:  heap VA + 256 + (push[dto + 4t] + e) * 128
raw buffer (SSBO) RSS:     heap VA + 256 + (push[dto + 4t] + e) * 128 + 64
```

This is the same index the classic path uses (`pc[table_off / 4] + elem`). Only the descriptor's address and size differ.

### 2.6 Binding the Heaps and Pushing Data

* `d3d12_command_list_update_global_descriptor_heap` (`command.c` ~7860): once `SetDescriptorHeaps` has made the heaps dirty, before the next draw or dispatch, `vkCmdBindResourceHeapEXT({heapRange = {heap VA, heap size}, reservedRangeOffset = the heap's reserved_offset, reservedRangeSize = minResourceHeapReservedRange})`, and the same for the sampler heap with `minSamplerHeapReservedRangeWithEmbedded`. Both reserved sizes are 0 on ANV.
* `d3d12_command_list_update_descriptor_table_offsets`: one `vkCmdPushDataEXT(offset = dto, size = 4 * table count)` with every table's start index (a D3D12 descriptor index, without the redzone).
* `d3d12_command_list_update_root_constants`: one push per dirty root constant parameter. Root descriptors: their VAs at `8i`. Inline redzone: 12 bytes (`d3d12_command_list_update_inline_redzone`).
* Descriptors are written with `vkWriteResourceDescriptorsEXT` (an image is described by a `VkImageViewCreateInfo`, a buffer by an address range). `CopyDescriptors` into a shader-visible heap is a plain `memcpy` of the 128-byte payload.

---

## 3. (b) Mesa ANV 26.3.1

### 3.1 Properties (`anv_physical_device.c` ~2053, `anv_GetPhysicalDeviceDescriptorSizeEXT`)

| Property | Value |
|---|---|
| `imageDescriptorSize`, `bufferDescriptorSize` | 64 (`ANV_SURFACE_STATE_SIZE`), alignment 64 |
| `samplerDescriptorSize` | 32 (`ANV_SAMPLER_STATE_SIZE`), alignment 32 |
| Combined image sampler | 64 + 64 |
| `resourceHeapAlignment`, `samplerHeapAlignment` | 64 |
| `maxResourceHeapSize` | the dynamic-visible pool: 2 GiB on Gfx12.5+ |
| `min*ReservedRange*` | 0 |
| `maxPushDataSize` | 256 (`MAX_PUSH_CONSTANTS_SIZE`) |

### 3.2 What a Heap Descriptor Is (`anv_WriteResourceDescriptorsEXT`, `anv_descriptor_set.c` ~2992)

Every resource descriptor is a plain 64-byte RSS with nothing driver-private around it:
* Storage, sampled, and input-attachment images: `anv_image_fill_surface_state` with the view from the `VkImageViewCreateInfo`. Aux usage comes from the layout, and storage vs. texture usage from the descriptor type. Multi-plane formats take one RSS per plane at `+64 * plane`.
* Texel buffers: `anv_fill_buffer_surface_state` with the format.
* UBO and SSBO: `isl_buffer_fill_state` with the buffer format for the descriptor type (`RAW` for SSBOs), stride 1. UBO sizes are rounded up to 64.
* Null descriptors: `device->host_null_surface_state`.
* Samplers (`anv_WriteSamplerDescriptorsEXT`): a 32-byte `SAMPLER_STATE` whose border color points into the device's border color pool.

### 3.3 How a Shader Finds Descriptor N

`anv_nir_lower_descriptor_heap.c` (`build_surface_handle`, `build_sampler_handle`) takes the heap byte offset from 2.5 and adds a driver uniform:
* Surfaces: **bindless surface handle = `heap.surfaces_offset` + heap byte offset**. With extended bindless (`verx10 >= 125`, so Xe2 and Xe3) this is a byte offset relative to `STATE_BASE_ADDRESS::BindlessSurfaceStateBaseAddress` (BSSBA), not shifted.
* Samplers: `heap.samplers_offset` + offset, a pointer relative to `DynamicStateBaseAddress` (DSBA) that the sampler message carries in its header. Embedded samplers (static samplers) use a relocated constant instead (`BRW_SHADER_RELOC_EMBEDDED_SAMPLER_HANDLE`).
* In HEAP mode, `genX(flush_binding_mode)` sets `push->heap.surfaces_offset = resource heap VA - va.dynamic_visible_pool.addr` and `push->heap.samplers_offset = sampler heap VA - dynamic_state_pool.addr` before each draw or dispatch.

### 3.4 Base Addresses and the Virtual Address Layout (`anv_va.c`, `fill_state_base_addr`)

Gfx12.5+ with direct descriptors (Xe2, Xe3; not the "efficient 64-bit" Xe3P path):

| Range | Address |
|---|---|
| binding table pool | 3–4 GiB |
| `internal_surface_state_pool` = **SurfaceStateBaseAddress** (all modes) | 4–5 GiB |
| bindless surface state pool | 5–7 GiB |
| shader heap | 8–11 GiB |
| `dynamic_state_pool` = **DynamicStateBaseAddress** | 11–12 GiB |
| `dynamic_visible_pool` (descriptor heaps and descriptor buffers live here) = **BSSBA in HEAP mode** | 12–14 GiB |
| push descriptor buffer pool | 14–15 GiB |

A binding-table entry is a 32-bit offset from SurfaceStateBaseAddress, so it reaches 4–8 GiB. vkd3d-proton's heap, at 12–14 GiB, is out of its reach.

### 3.5 Binding Modes

ANV tracks `pending_binding_mode`: `vkCmdBindResourceHeapEXT` sets HEAP, and `vkCmdBindDescriptorSets` sets LEGACY (or BUFFER). A change between LEGACY and HEAP re-emits `STATE_BASE_ADDRESS`, preceded by an HDC + render target cache flush with a stall (`genX(cmd_buffer_emit_state_base_address)`). The extension spec makes the two exclusive: recording any heap command (binds, `vkCmdPushDataEXT`) invalidates all descriptor set and push constant state, and the reverse (`descriptorheaps.adoc`, "descriptorheaps-invalidate-sets"). On ANV, push data and push constants share `push_constants.client_data`.

A shader's own `bind_map.binding_mode` is a different thing. `anv_shader_compile.c` (~2302, `set_layouts_get_layout_type`) takes it from the first non-null descriptor set layout of the shader. A pipeline created with `VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT` has no set layouts, so its shaders keep **`ANV_SHADER_BINDING_MODE_UNKNOWN` (0)**. That holds for vkd3d-proton's pipelines and for the layer's heap template, and was measured on the device on 2026-12-06 (the template's exported bind map: binding mode 0). The value is serialized (`anv_shader.c`, `blob_write_uint16` after the three BLAKE3 hashes). It only goes into `compute.base->binding_mode` at bind time (`anv_cmd_buffer.c` ~1488). Its one effect there is the size of the graphics push constants (`anv_push_constants_size`, where 0 falls into the heap case). The command buffer's mode, which decides `STATE_BASE_ADDRESS` and the `heap.*_offset` driver dwords (`genX(flush_binding_mode)`), comes only from the API calls above, or from `anv_cmd_buffer_ensure_valid_binding_mode`: HEAP when the device enabled `VK_EXT_descriptor_heap`.

### 3.6 Binding Tables in Heap Mode

`emit_binding_table` (`genX_cmd_buffer.c` ~2716) knows the null surface, color attachments, descriptor-set buffers and set-based entries (`bind_state->descriptors[set]`). It has no heap entry type, and heap pipelines get `surface_count = 0`, because every access is bindless. `emit_samplers` likewise reads only descriptor sets. **A kernel that addresses its surfaces by binding-table index therefore cannot get vkd3d-proton's heap descriptors on an unpatched ANV.** Section 3.4 shows that the entries could not point at them anyway.

### 3.7 Compute Push Constants and Inline Data (Gfx12.5+)

* `COMPUTE_WALKER` inline data holds up to 8 dwords. Each one is taken at dispatch time from `bind_map->inline_dwords[i]` (`fill_inline_param`, `genX_cmd_compute.c` ~536): `ANV_INLINE_DWORD_PUSH_ADDRESS_LDW/UDW` (255/254) give the address of this dispatch's push buffer, and any other value is a dword index into `struct anv_push_constants`. The inline data arrives in **r1**, as `num_workgroups` does today.
* The push buffer (`anv_cmd_buffer_cs_push_constants`) is the slice `[push_ranges[0].start * 32, + push.cross_thread.size)` of `struct anv_push_constants`. ANV's own shaders with 8 or more push dwords get inline data `[PUSH_LDW, PUSH_UDW, up to 6 driver dwords]` and load the rest themselves (`anv_nir_compute_push_layout.c` ~604).
* `struct anv_push_constants` in 26.3.1, computed from the struct definitions: `client_data` at 0..255 (dwords 0–63), `drv_data` at 256, `cs.num_workgroups` at dwords **66–68** (the ids in `layouts.h`), `heap.surfaces_offset` at dword **76**, `heap.samplers_offset` at dword **77**. The layer does not need to hard-code these: a heap-mode template shader that uses the heaps makes ANV write the ids into its bind map (section 4.4).

### 3.8 What the Prologue Has to Do, Compared With Today

| Step | Classic mode (today) | Heap mode (proposed) |
|---|---|---|
| Where surface `k` comes from | vkd3d's `MUTABLE` heap set: `pc[table_off[k] / 4] + elem[k]` | vkd3d's resource heap: `256 + (push[dto + 4t] + e) * 128` (`+64` for raw buffers) |
| Per dispatch on the CPU | allocate a set, `nsurf` `VkCopyDescriptorSet`, write the sampler, bind the set | **nothing** |
| How the kernel addresses a surface | BTI → binding table built by ANV from the layer's set | bindless handle in its cross-thread argument → `bss[a0]` send |
| What the prologue writes | constants of the cross-thread data, `group_count`, local ids | the same, plus a load of the push buffer and one handle per surface: `r1.surfaces_offset + C_k + push[...] * 128` |
| Sampler | the layer's set, binding 32 (static, heap, or default sampler) | a `SAMPLER_STATE` pointer relative to DSBA in the kernel's sampler argument (section 4.5) |

---

## 4. (c) Plan for the Layer

Sections 4.1 to 4.10 are the plan of 2026-12-06, written before the spike, with a few later notes. Sections 7 and 8 describe what was built, which differs from the plan in places: surface `k` is taken from set `k`, binding 0 of the stage's mapping (the capture found `table_idx[k] = k` and `elem[k] = 0` for every kernel, section 5.1, Q3); the bindless flags are internal options (section 4.2); a bindless kernel is a `CMLB` image of its own (`cmk.h`, a 512-byte header), not a version 2 of the CML; `layouts.h` got `layout_type_heap`, `dyn_state_base` and `dyn_visible_base`; a heap kernel's inline list is `[num_workgroups x, y, z, surfaces_offset, push address lo, hi]`; the prologue is laid out differently (sections 7 and 8); and the static samplers use S3, not S1 (section 4.5).

### 4.1 Options That Do Not Work on an Unpatched ANV

* **A. A "legacy island" (bind the layer's own descriptor set for each XeSS dispatch).** The set would have to hold descriptors equivalent to vkd3d-proton's heap entries. The heap only holds RSS bytes, which vkd3d-proton writes with `vkWriteResourceDescriptorsEXT` from view create infos and then copies with `memcpy`, so the layer never sees a resource to build a `VkImageView` or buffer descriptor from. In addition, binding sets invalidates vkd3d-proton's heap binds and push data (spec), forcing a rebind and a re-push after each run, and two `STATE_BASE_ADDRESS` switches with stalls per run of dispatches.
* **B. Binding-table entries pointing into vkd3d-proton's heap.** They are out of range (section 3.4), and ANV has no such entry type (section 3.6).
* **C. Handles computed on the CPU and pushed.** The per-dispatch channel is push data, and vkd3d-proton may use all 256 bytes. The handles need `heap.surfaces_offset` (driver-internal), and with more than 5 surfaces they do not fit the 8 inline dwords, so the prologue would need the memory load of D anyway.

### 4.2 Chosen: Bindless Kernels That Read vkd3d-proton's Heap Directly

Checked offline (2026-12-06, WSL, the bundle's ocloc 25.18 + IGC 2.10.10, `-device ptl`, `-noLoadPayload`, 128 GRF):
* `-vc-use-bindless-buffers -vc-use-bindless-images` compiles XeSS-FG's `87ad2c5082697db4` (`cm_main_013`, 19 surfaces) and SR's `0f9a01d718db584d` (with a sampler).
* `.ze_info`: each surface argument becomes `arg_bypointer, size 8, addrmode: bindless` in the cross-thread data at offsets 24, 32, …, 168 (`local_size` at 0, `private_base_stateless` at 16), with `addrspace: image` or `global`. The sampler becomes a bindless `addrspace: sampler` argument.
* Code: every surface access is `send ... bss[a0.x]` with `a0.x` loaded from the argument's low dword (`mov a0.0 r2.6` = byte 24). Sampler messages take the sampler argument as header DW3 (`mov r10.3 r4.10` = byte 168), where Mesa's own compilers put a bindless sampler handle too ("an absolute pointer relative to dynamic state base address", `brw_lower_logical_sends.cpp`, `jay_from_nir.c`).
* Size: 1810 → 1853 instructions (+2.4%) for `87ad2c50` and 755 → 799 (+5.8%) for `0f9a01d7`, nearly all of it one `mov a0` per send. On the device the kernels' GPU time per present was the same as the classic path's within the run-to-run spread (sections 7 and 8).
* Kernels with options embedded in their SPIR-V (`-vc-payload`, 14 of the 220 kernel files in Wuthering Waves' prefix, 8 of 242 in Cyberpunk 2077's, none of them used by the current game versions) ignore what `-options` says, so given there, the bindless flags were lost and those kernels kept binding-table surfaces. As internal options (`-ze-opt-use-bindless-buffers -ze-opt-use-bindless-images`, the form `tools/cm-compile.sh` uses since 2026-12-07) they work for every kernel, and for the others the code and `.ze_info` are byte for byte those of the `-options` form (only `.misc.buildOptions` differs). Two of the 14 then have 4-byte image handles (at 8-byte aligned offsets); the packer accepts 4 and 8 bytes, the handle being the low dword either way.

The handle a bindless argument expects (an RSS byte offset from BSSBA) is the one ANV's own NIR computes for extended bindless (3.3). The layer computes it the same way, from values ANV puts into the inline data.

### 4.3 Recognising Placeholders in Heap Mode

* Placeholder scan: unchanged (`x_CreateShaderModule`, the same SPIR-V).
* Heap pipeline: `VkPipelineCreateFlags2CreateInfo` contains `DESCRIPTOR_HEAP_BIT_EXT` (or `layout == VK_NULL_HANDLE` with a mapping in the stage chain): `heap_pipeline()` in `layer.c` does this.
* Instead of the layout, the layer reads the stage's `VkShaderDescriptorSetAndBindingMappingInfoEXT`. For each surface `k`, it takes the mapping of `(set table_idx[k], binding elem[k])` whose mask covers the surface's kind: `HEAP_WITH_PUSH_INDEX` gives `pushOffset`, `heapOffset` and both strides. Any other source for a table surface refuses the kernel (`compile_failed.txt`, reason `heap`). Because the numbers come from the mapping, vkd3d-proton's sizes (128, 256, 64) are never hard-coded.
* Surface kind: `addrspace: image` takes the image mapping (lower half). `addrspace: global` (a buffer) takes the **raw-buffer mapping (upper half, `+64`)**. The capture settled this (Q4, section 5.1): in 172 of 588 buffer descriptors the lower half was all zero and only the `RAW` SSBO RSS was written, and no XeSS kernel reaches a buffer through typed or sampler messages, which would need the typed alias.
* Sampler: a static sampler is the `(101, i)` mapping with `pEmbeddedSampler`, and a sampler table (patch 0005's case) is the sampler mapping of the table after the surfaces.

### 4.4 The Replacement Pipeline

* **Kernel compile:** `tools/cm-compile.sh` gets `CM_BINDLESS=1`, which adds `-vc-use-bindless-buffers -vc-use-bindless-images`. Separate cache names (`-bl`) and a packer version bump keep stateful and bindless images apart. The CML gets a version 2 header: cross-thread data up to 256 bytes (19+ surfaces × 8 bytes no longer fit in 128), and per surface the argument's cross-thread offset and kind (image, global, sampler), parsed from `.ze_info` `payload_arguments` in `cmk.c`.
* **Template:** a second GLSL template compiled with `VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT` and a mapping. It reads all 64 push dwords (so ANV gives it the push address in the inline data and a push range over `client_data`), one image through a resource-heap mapping (so ANV puts dword 76 `heap.surfaces_offset` inline), one sampler through a sampler-heap mapping (dword 77), and `gl_NumWorkGroups` (dwords 66–68). That gives an inline list of 7 dwords, all ids measured from the template. Export it through `VK_KHR_pipeline_binary` as today. `layouts.h` gains the heap template's fields: its `layout_type` is the bind map's `binding_mode`, which is 0 (UNKNOWN) here, measured, and 1 (LEGACY) for today's template (section 3.5), plus `push.cross_thread` in `brw_cs_prog_data`. (The spike's template has no sampler; its measured inline list is `[255, 254, 66, 67, 68, 76]`, section 7.)
* **`anvbin_kernel_heap`:** prog_data as today (`program_size`, `grf_used`, `local_size`, `prog_mask` ...). The bind map keeps the template's `binding_mode` (0, as every heap pipeline's), and gets `surface_count = 0`, `sampler_count = 0`, and the template's inline dwords and push range. Option S1 for static samplers adds one embedded sampler entry and one relocation (section 4.5).
* **Pipeline:** `vkCreatePipelineBinariesKHR` + `vkCreateComputePipelines` with `flags2 = DESCRIPTOR_HEAP_BIT_EXT` and `layout = VK_NULL_HANDLE`. The bind map in the binary decides how ANV treats it.
* **Prologue** (new IGA tables per platform, generated offline as now):
  1. Copy from r1 into scratch registers: the push address (dwords of `PUSH_LDW/UDW`), `surfaces_offset`, `samplers_offset`, and `num_workgroups` when `group_count` is used. r1 is cleared later for the local ids, as today.
  2. One `send.ugm` A64 transposed load of 64 dwords (256 bytes) from the push address into 4 scratch GRFs.
  3. Per surface `k`: `h = (push_dw[pushOffset_k / 4] + elem_k) << log2(stride) + (heapOffset_k + surfaces_offset)`, then `mov` into the cross-thread slot (r2 + `slot_k`). Three ALU instructions per surface.
  4. The cross-thread constants, `group_count`, and local ids as today. The scratch registers move from r4 to above the cross-thread registers (r2–r4 or r5 hold 176–200 bytes).
* **Per dispatch:** nothing. `x_CmdDispatch` passes straight through for heap kernels. Profiling (`XMX_LAYER_PROF`) and pacing are unaffected.

### 4.5 Samplers

Only a few kernels use real sampler messages: in the 218-kernel CP2077 set, 7 declare a sampler type, among them `0f9a01d7` (SR, ~0.6 ms per frame). `ld_lz` texel fetches need no sampler state. The kernel's sampler argument is a `SAMPLER_STATE` pointer relative to DSBA.
* **Sampler table** (`HEAP_WITH_PUSH_INDEX` sampler mapping): `samplers_offset + heapOffset + push[...] * 32`, computed in the prologue exactly as for surfaces.
* **Static (embedded) sampler**, the usual XeSS case. There are two ways:
  * **S1:** the heap template declares the same `pEmbeddedSampler`. ANV creates the embedded sampler for the pipeline and patches its handle through a relocation, and the layer adds one relocation of that id to the immediate of a prologue `mov` (`anvbin` already reads and writes relocations and embedded-sampler entries). This needs no address constants, but it depends on ANV's relocation ids.
  * **S3:** the layer writes the sampler with `vkWriteSamplerDescriptorsEXT` into a small buffer of its own with descriptor-heap usage, which ANV places in the dynamic-visible pool inside DSBA's range. The pointer is then `buffer VA - dynamic_state_pool` (11 GiB on Gfx12.5+), a per-version constant in `layouts.h`.

  The spike (section 7) uses **S3**. It needs no relocation, and the capture confirmed the address layout: vkd3d-proton's heap buffers sit at `0x300000000` and up, the dynamic-visible pool's base. Only two WuWa kernels sample, both through one static sampler (Q7). The layer checks that its buffer lies in the dynamic-visible pool before it uses the pointer. S1 remains the option that needs no address constant.

### 4.6 Self-Test and Canary

* The shim's self-test root signature (one table of one UAV) in heap mode arrives with `layout = VK_NULL_HANDLE` and a mapping whose set 0 has `HEAP_WITH_PUSH_INDEX` entries. `canary_layout()` gets a third answer: "heap with push-index tables" (3: set 0 binding 0 maps buffers through a push-index table whose push offset is a dword of the 256 bytes and whose stride is a power of two, `heap_push_index_ok`). `anv_canary` is answered when the device's **heap self-test** (`heap_self_test`, implemented 2026-12-07) has passed: the heap template round-trips through `anvbin`, its `binding_mode` is the heap pipelines' one (`layouts.h`: 0 on 26.3), its inline list holds the push address and `surfaces_offset`, a pipeline can be created from a kernel binary written by `anvbin_kernel_heap` (the template's code standing in for a kernel's, one work item of 128 GRF; it is never dispatched), and the layer's buffer for the static samplers' states (section 4.5, S3) lies in the dynamic visible pool. It is not answered with `XMX_LAYER_HEAP_SERVE=0`, and not when the layer puts back a marker of kernels that failed in heap mode in an earlier run (unless `IGDEXT_IGNORE_FAILED` is set; section 8).
* Optional, later: a GPU check with a tiny hand-assembled bindless program (IGA, no IGC at run time) that writes `surfaces_offset`-based handles into a buffer. It would need a queue submission of the layer's own, as `pace.c` already makes, so it is left out of v1. The classic path does not run a GPU test either.
* A kernel the layer cannot bind in heap mode (no mapping, a non-push-index table, a sampler that is not a static one, no prologue, a pipeline the driver does not create from the binary) goes to `compile_failed.txt`, as in the classic path, and so does a failed bindless compile; both lines end in ` heap` (not in ` layer`), so that the failure only counts for this mode (section 8, "Refusals"). Nothing is listed on a device whose classic or heap self-test failed: the shim got no answer there and uses DP4a anyway.

### 4.7 What Stays as It Is

The placeholder scan, the compile driver and parallel jobs (with one more flag), the cache, the vkwrap (Vulkan XeSS) path, the classic path (vkd3d-proton with heap off, and older vkd3d-proton), `XMX_LAYER_PROF`, `XMX_LAYER_PACE`, and the patched driver's own D3D12 path. That path still needs the heap off, so the hook keeps `VK_EXT_descriptor_heap` off on that driver (section 4.8). (`compile_failed.txt` got lines of its own for heap mode, section 8, "Refusals". Two of the layer's modes added on 2026-12-08, `XMX_LAYER_FSR=fixed` and `XMX_LAYER_FILL=cs`, do not act in heap mode: see the Status at the top.)

### 4.8 Package Changes: Opt-In per Game (`XESS_HEAP=1`)

The plan was to drop `VK_EXT_descriptor_heap` from the stock-mode list (`XMX_VKD3D_OFF` in `tools/steam-libraries.sh`, `VKD3D_OFF` in `tools/proton-hook.py`, `xmx-stock.sh`, `install.sh`), keeping `VK_EXT_descriptor_buffer` (no plan for it) and `VK_KHR_present_wait2`, and the patched mode's list as it was.

Done on 2026-12-07 that way, then changed the same day by the owner's decision: **the package's lists stay as they were** (`install.sh`, `enable.sh`, `xmx-stock.sh` and the hook turn `VK_EXT_descriptor_heap` off in every mode, with one list, so nothing changes for a game without the new option), and **heap mode is opt-in per game**. `XESS_HEAP=1` (or `on`, in any case) in a game's launch options makes the hook (`vkd3d_extensions`, `heap_mode`) take `VK_EXT_descriptor_heap` out of `VKD3D_DISABLE_EXTENSIONS` for that game, keeping `VK_EXT_descriptor_buffer` and `VK_KHR_present_wait2`, from the session's list or one of the launch options; `xmx-stock.sh` reads `XESS_HEAP` itself and does the same, so it works on a Proton without the hook too. Only where the layer runs on a Mesa without the XMX patches (perf mode, stock mode, `xmx-stock.sh`): on a patched driver (`patched_driver`: no layer, or the package's ICD in `VK_DRIVER_FILES` with a `MESA` that names neither a `stock-` nor a `perf-` build nor a prefix of one such as `stock` or `perf`, e.g. `MESA=26.3` for one game in a perf-mode or stock-mode session) the extension stays off, as that driver binds the kernels in the classic heap only, and the hook says why. `XESS_HEAP=0` (or `off`) or none: as before; another value is ignored, with an `unknown value` line in the hook's log. Why opt-in: heap mode saves about 3% of the game's CPU time per rendered frame (Wuthering Waves at a capped frame rate, section 8), which becomes frame rate only where the CPU holds it, while XeSS's kernels take 2-4% more GPU time in their bindless form; on the GPU-bound handheld measured it gained nothing, and the classic heap is the path every game has run on so far. Since 2026-12-08 heap mode also gives up the gain of `XMX_LAYER_FSR=fixed` and `XMX_LAYER_FILL=cs`, which do not act in it (Status at the top). Tests (2026-12-11): `tools/tests/hook-sandbox.py` section 5 (22 checks: stock, perf and patched sessions, lists and `MESA` with its prefixes in the launch options, `xmx-stock.sh`, a refused value, no package); `tools/tests/install-sandbox.sh` runs `xmx-stock.sh` with `XESS_HEAP=1`, `0` and an unknown value, and checks that `install.sh` and `enable.sh` remove `compile_failed_heap.txt`.

### 4.9 Risks

* **ANV internals the layer would depend on** (on top of today's serialized-binary layout): `binding_mode` in the serialized bind map, the inline-dword mechanism (an id = a dword of `anv_push_constants`, 255/254 = push address), and the push buffer being the `push_ranges[0]` slice of that struct. Mesa 27.0's `!45002` (prog_data moved into `intel_shader_bin::info`) changed the serialized layout; `layouts.h`'s 27.0 entry follows it since `a180d3f`, and the heap path writes its binaries through the same code (section 8). Mitigation: the id of `heap.surfaces_offset` is read from ANV's own template; the push address ids (255/254) and those of `num_workgroups` (`layouts.h`) are constants that the heap self-test checks against the template, and it refuses a template whose bind map differs. The driver with the performance series (`patches/mesa-26.3-perf`) is a case of such a change: its `struct anv_push_range` is 12 bytes in place of 8, so the template check reads push range 0 through the layout (`anv_layout_perf` in `layouts.h`, since `8bca0cf`).
* **Handle and pointer conventions:** a surface handle is a byte offset from BSSBA (as ANV's NIR computes it for extended bindless), and the sampler pointer in header DW3 is relative to DSBA. Both are confirmed in source and, since 2026-12-06, on an Arc B390 (correct images with SR, whose large kernel samples, and FG; section 7).
* **vkd3d-proton internals:** `table index = set number` and `binding = offset in the table` (from `vkd3d_shader.h`; the capture confirmed both for all 216 kernel pipelines). The 128/256/64 sizes come from the mapping, so they are not a risk.
* **Kernel speed:** bindless adds 1.4–9% instructions (one `mov a0` per send, section 8), and the heap prologue is 27–58 instructions for WuWa's kernels (18–58 over XeSS's 106 with vkd3d-proton's mapping; 29–75 before the second series of section 8) instead of 10–19 (mostly 13–14), including one push-data load per thread. Measured per kernel on 2026-12-07 (section 8): +2.2 to +2.5% for WuWa's largest kernels, +4 to +5% for small ones, +2.7% for all of XeSS's kernels (0.033 ms per present at FG 4x). The shorter prologue with a smaller, earlier push data load did not change that measurably: the cost is in the bindless kernel bodies.
* **UAV counters:** settled by Q4: buffer surfaces use the upper (raw) half, which is never a counter.
* **Xe2:** the same prologue, assembled per platform. Checked offline on 2026-12-07 (`layer/tests/build.sh`, the 106-kernel `KSET` of Wuthering Waves, IGC 2.10.10): every kernel compiles bindless at 128 GRF without scratch for Battlemage (`0xe20b`) and Lunar Lake (`0x64a0`) as for Panther Lake, packs into its `CMLB` image with the stateful build's surface arguments in the same order, and its C-built heap prologue is byte for byte IGA's for Xe2 (106 + 106, and 106 for Xe3). The code is the Xe3 code's shape: LSC surface messages `bss[a0.0]`, sampler messages with `ExBSO` and the sampler pointer in the header, no binding-table sends (726 instructions for kernel `dyn_2` on all three targets). What only an Xe2 device can show: ANV's binding mode, inline dword ids and virtual address layout there (the same code path, `verx10 >= 125`, as on Xe3; the heap self-test checks the first two on the device, and the sampler pointer's pool check the third), and the kernels' speed. The layer serves Xe2 only on an unpatched driver.

### 4.10 Effort Estimate

| Work | Days |
|---|---|
| `cm-compile.sh` bindless mode, `.ze_info` parsing for bindless arguments, CML v2, cache naming, unit tests | 1.5 |
| Heap template (GLSL + mapping), `layouts.h` heap fields, `anvbin_kernel_heap`, round-trip test | 2 |
| Prologue: push load, handle arithmetic, sampler (S1), IGA tables for Xe3 and Xe2, reference tests | 2 |
| Layer: heap pipeline path from the mapping, canary, refusals, logs | 1.5 |
| Deck validation: image vs. classic (WuWa, CP2077, FH6), `XMX_LAYER_PROF` per kernel, A/B at 35 W in a CPU-bound scene | 2–3 |
| Optional GPU self-test | 1–2 |
| **Total** | **10–12** (spike with one kernel end to end: 3–4) |

---

## 5. (d) Open Questions for a Capture From the Real Game

| # | Question | Where the capture shows it |
|---|---|---|
| Q1 | Does the game's vkd3d-proton (GE-Proton11-16, `020fc944`; Proton Experimental) create the placeholders with `flags2 = DESCRIPTOR_HEAP`, `layout 0`, and which `pNext` structures? | `heap: pipeline ...` and `stage ... chain` lines |
| Q2 | XeSS root signatures in heap mode: number of tables, root constants or root CBVs before the tables (`dto`), inline redzone offset, static sampler parameters | `map[...]` lines and `push data the mappings read` |
| Q3 | Does `table_idx[k]` select mapping set `t` with `binding = elem[k]`, and do the computed offsets land on real descriptors (2D surfaces for textures, `BUFFER` for buffers)? | `surface k (bti, table + elem): image ... buffer ...` lines with descriptor dumps |
| Q4 | Buffer surfaces: what do `+0` (typed or counter) and `+64` (raw) hold: format, base, size, same base? | descriptor dumps of the buffer surfaces |
| Q5 | One resource heap per command list, how large, reserved range 0? Does XeSS switch heaps? | `resource heap ... (n binds)` |
| Q6 | Are all table words written in the command buffer before each XeSS dispatch (no `--------`)? Are a kernel's table starts contiguous, which would let them fit the inline data without the memory load? | `push data written ...` |
| Q7 | Which kernels sample, and do they use static (embedded) samplers or sampler tables? | `sampler map[...]` lines, `sampler yes` in the kernel line |
| Q8 | Indirect dispatches? `group_count` used? | `dispatch ... Dispatch/DispatchIndirect`, kernel line |
| Q9 | Is the heap memory host-mapped by vkd3d-proton? (Debugging only: the design does not need it.) | `not readable` vs. decoded descriptors |
| Q10 | ANV's values on the device (64/64/32, 256, reserved 0) | the `device:` lines |
| Q11 | Placeholder SPIR-V in heap mode: set and binding of its `u0` (expected: set = table, binding = offset) | `SPIR-V resources` |

### 5.1 Answers From the Capture (2026-12-06)

Wuthering Waves, XeSS SR + FG 4x, about 60 s in the world. Arc B390, stock Mesa 26.3.1, GE-Proton11-16 with vkd3d-proton 3.2 in heap mode (`VK_EXT_descriptor_heap ENABLED by the application`), `XMX_LAYER_HEAP_LOG=2`, `XMX_LAYER_HEAP_LOG_N=20`. The log has 217 placeholder pipelines (216 for kernels, 90 distinct hashes, plus the self-test) and 328 logged dispatches of 30 kernels. Every kernel was in the layer's cache, so all surfaces were resolved.

| # | Answer |
|---|---|
| Q1 | As in section 2.4, for all 217 pipelines: `layout 0`, `flags 0`, `flags2 0x1000000000` (only `DESCRIPTOR_HEAP`), create info chain `[PipelineCreateFlags2]`, stage flags 0, stage chain `[ShaderDescriptorSetAndBindingMappingInfo]` only, a real `VkShaderModule`. |
| Q2 | Every XeSS kernel root signature is **one root constant** (dword 0, always 0 in the capture) followed by **one single-descriptor table per surface** (3 to 19). So `dto = 4`; the self-test's has `dto = 0` and one table. There are no root descriptors (no set 103) and one inline redzone (set 100 bindings 1–2 at `align(cost * 4, 8)`). The mappings read push data bytes 0..20 up to 0..92 and number 10–64 entries. |
| Q3 | For all 216 pipelines, surface `k` is binding-table index `k + 1`, table `k` (= mapping set `k`), element 0, and every surface has both an image and a buffer mapping. No computed offset fell outside the heap. |
| Q4 | Images: a 2D (array) RSS at `+0` with plausible sizes and formats (for example 1920×1200, 1284×804), and `+64` all zero. Buffers: in 416 of 588 dumped descriptors, `+0` is an `R32_UINT` typed alias (`fmt 0xd7`) and `+64` the `RAW` SSBO (`fmt 0x1ff`), same base address. In the other 172, **`+0` is all zero** and only `+64` is filled. No UAV counter was seen. Buffer surfaces must therefore use `+64` (section 4.3). |
| Q5 | XeSS's dispatches run on XeSS's **own** resource heap (847,232 bytes = 256 + 6,617 × 128, at `0x306523000`), not the game's 64.5 MB heap (`0x300012000`). The heap is bound twice in those command buffers, with reserved offset = heap size and size 0. Sampler heaps are 64 KiB (`0x300002000`, `0x303e12000`). All heap buffers lie at `0x300000000` and up, the dynamic-visible pool (section 3.4). |
| Q6 | All table words are written before all 328 dispatches. The table starts are **not** contiguous (for example `[0, 1, 2, 8, 6, 7]`, `[14 … 20, 9, 10]`), so the prologue loads the push data (section 4.4). Before every dispatch vkd3d-proton pushes three things again: the root constant (+0, 4 bytes), the tables (+4) and the redzone (12 bytes). |
| Q7 | Two kernels sample: `0c29fb0769f27ac4` (15 surfaces, SR's large `120×304` dispatch) and `ed2fcf5392ed63b3` (4 surfaces). Both use one **static** sampler, embedded at set 101 binding 0: linear/linear/linear, clamp to edge, no anisotropy, LOD 0..FLT_MAX, normalized. No sampler tables. |
| Q8 | All 328 are plain `vkCmdDispatch`. `group_count` is used by one kernel (`d5aa1c42127053ba`, 2 pipelines). |
| Q9 | The heap memory is host-mapped: every descriptor dump was readable. |
| Q10 | As predicted: image and buffer descriptors 64 bytes, samplers 32, alignments 64/64/32, heaps up to 2 GiB with alignment 64, reserved ranges 0, `maxPushDataSize` 256, 2048 embedded samplers. Descriptor sizes per type: sampler 32, combined image sampler 128, the rest 64. |
| Q11 | The placeholder's `u0` is a `StorageBuffer` at set `t` (the table that holds it: 0, 2, 3, 4, 5 or 13), binding 0, next to a set 100 binding 2 uniform buffer (the inline heap size) and a push-constant block. |

Offline check of the same 90 kernels (WSL, IGC 2.10.10, ptl, 128 GRF): all compile in both modes, and the bindless build has the same surfaces in the same order as the stateful one (surface `k` = binding-table index `k + 1`). In the stateful ISA no buffer surface is reached through a typed (`tgm`) or sampler message, so the `RAW` half is right for every buffer argument. The bindless cross-thread data is 64–192 bytes, at most 4 registers.

---

## 6. The Capture Build (`XMX_LAYER_HEAP_LOG`)

`layer/src/heaplog.c`, hooked from `layer.c`: a developer tool, built only into the layer of the debug archive (`XMX_LAYER_TOOLS=1` to `layer/build.sh`, as the profiling tools); the regular layer has constant stubs in its place (`heaplog.h`) and logs one line if the variable is set. It does nothing unless the variable is set. Its lines go to the layer log (`XMX_LAYER_LOG`), or to `stderr` when that is off, and all start with `heap:`.

| Variable | Effect |
|---|---|
| `XMX_LAYER_HEAP_LOG=1` | Logs vkd3d-proton's heap path around the placeholders. Placeholder pipelines created in heap mode are logged. Before 2026-12-07 they were **left as they are** (not replaced, and not listed in `compile_failed.txt`); since the layer serves heap mode by default (section 8), they are served as without the capture, or left as they are with `XMX_LAYER_HEAP_SERVE=0`. |
| `XMX_LAYER_HEAP_LOG=2` | As `1`, and the self-test placeholder is answered in heap mode where the layer does not serve it (`XMX_LAYER_HEAP_SERVE=0`, or a failed heap self-test), so that XeSS takes its XMX path and creates its kernels. Those kernels run as the shim's no-op placeholders, so the image is wrong by design. |
| `XMX_LAYER_HEAP_LOG_N=<n>` | Dispatches logged per kernel (default 50). |
| `XMX_LAYER_HEAP_LOG_DESC=<n>` | Of those, how many also dump the 64-byte descriptors (default 4). |

What it hooks only while on: `vkCmdBindResourceHeapEXT`, `vkCmdBindSamplerHeapEXT`, `vkCmdPushDataEXT` (a copy of the push data per command buffer), and `vkCreateBuffer`, `vkDestroyBuffer`, `vkBindBufferMemory(2)`, `vkGetBufferDeviceAddress*`, `vkMapMemory(2)`, `vkUnmapMemory(2)`, `vkFreeMemory`. The last group finds the host address of a descriptor heap buffer so that descriptors can be dumped. The kernel's surfaces are resolved only when the kernel is already in the layer's cache (`~/.cache/xess-xmx/kernels`: its stateful build, or since 2026-12-07 its bindless one, which a served kernel has by the time it is logged). The capture never compiles anything.

Smoke-tested 2026-12-06 on Mesa 26.3.1 lavapipe in WSL with a vkd3d-proton-style mapping (three tables, a static embedded sampler, the global heap, root constants), heap binds and pushes. The placeholder's store went through the pushed indices. Pipelines, mappings, push data, per-surface offsets and the descriptor bytes read through the host mapping were logged. With the variable unset, the log had no `heap:` lines and behaviour was unchanged.

---

## 7. The Spike (`XMX_LAYER_HEAP_SERVE`, 2026-12-06)

An experiment behind a variable, off by default, in the same worktree. With `XMX_LAYER_HEAP_SERVE` unset, the layer behaved as before. (Section 8 made it the default; `XMX_LAYER_HEAP_SERVE=0` now turns it off, and the list of hashes and the "never marked failed" rule below are gone.)

| Variable | Effect |
|---|---|
| `XMX_LAYER_HEAP_SERVE=all` | Serves every kernel placeholder that vkd3d-proton creates in heap mode, and answers the self-test in heap mode once the heap template is usable. |
| `XMX_LAYER_HEAP_SERVE=<hash>,<hash>,...` | Serves only these kernels; the others stay the shim's no-op placeholders. |
| `XMX_LAYER_HEAP_DUMP=1` | Diagnostics: logs the heap template's exported binary as hex (`heap dump template +<offset>: ...`, 64 bytes a line). For the first kernel served, it also logs its prologue and every byte after its code (prog_data and bind map, `heap dump kernel <hash> ...`). |

A kernel is never written to `compile_failed.txt` in this mode (bindless compiles included), so a test run cannot change the next normal launch.

What was built:
* **`tools/cm-compile.sh`:** `CM_BINDLESS=1` adds `-vc-use-bindless-buffers -vc-use-bindless-images` (the spike's form; internal options since 2026-12-07, section 4.2) and records `-bindless` in `CM_OUT_DIR/info`.
* **`layer/src/cmk.c`:** `xmx_pack_bindless` packs the zebin into a **CMLB** image (`cmk.h`). It holds up to 256 bytes of cross-thread data, and per surface the slot of its 8-byte handle and its kind (image or buffer), in argument order; it also holds the sampler slot. `xmx_cmlb_parse` checks it.
* **`layer/src/compile.c`:** `struct xmx_dev_info.bindless` compiles with `CM_BINDLESS=1` into separate cache files (`*-bl_*.cml`).
* **`layer/src/template_heap.comp`:** the heap template. `heap_self_test()` in `layer.c` creates it with `DESCRIPTOR_HEAP | CAPTURE_DATA`, exports it, round-trips it, and checks the bind map with `anvbin_heap_template`. The checks: binding mode `layouts.h`'s `layout_type_heap` (0 on 26.3, section 3.5); the push address inline and, besides `num_workgroups`, exactly one more driver dword; push range 0 = the 256 bytes of client data. It takes that driver dword as the id of `heap.surfaces_offset`. Heap support on a driver version is keyed on `layouts.h`'s `dyn_state_base` (non-zero), because 0 is a valid binding mode.
* **`anvbin_kernel_heap`:** the kernel's binary. It has the template's prog_data with the kernel's fields (shared with the classic writer), no binding or sampler table, and inline dwords `[num_workgroups x, y, z, surfaces_offset, push address lo, hi]`. Pipelines are created from it with `DESCRIPTOR_HEAP_BIT_EXT` and no layout.
* **Heap prologue:** `xmx_heap_full_code`, with tables in `heap_prologue_table.inc` (`layer/tools/gen_heap_prologue_table.py`, forms in `layer/tools/prologue_asm.py`). It clears r2–r5 and writes the constants and `group_count`. It loads the 64 push dwords (`load.ugm.d32x64t.a64`) from the inline push address into r20–r23. Per surface it computes `(push[pushOffset / 4] << log2(stride)) + r1.3 + heapOffset` (`+64` for buffers, from the raw-buffer mapping) into the surface's slot, writes the sampler pointer, and builds the local ids with r28 as scratch.
* **Samplers (S3):** a 1 KiB `DESCRIPTOR_HEAP` buffer of the layer's, filled with `vkWriteSamplerDescriptorsEXT` from the mapping's embedded sampler. The pointer is `VA - 0x2c0000000` (`layouts.h`), used only when the buffer lies in the dynamic-visible pool.
* **`layer.c`:** `replace_heap()` takes the surfaces from the stage's mapping (set `k`, binding 0, `HEAP_WITH_PUSH_INDEX`, power-of-two stride). Heap kernels skip `prepare_dispatch`, so nothing happens per dispatch; `XMX_LAYER_PROF` times them as usual.

Checked offline: the 90 WuWa kernels compile and pack in both modes with matching surfaces (`layer/tests/test_heap.c`), and the C-built heap prologues of all 90 are byte-identical to the IGA-assembled reference (`layer/tests/heap_check.py`). On lavapipe, the build passes the heap smoke test (a test program kept outside the repository, section 8) in all modes, and its classic path is unchanged. Not tested offline: everything that needs ANV on the device, namely pipeline creation from the heap binary, the handles, the sampler pointer, and speed (all of it covered by the second run below).

**First run on the device (2026-12-06, Wuthering Waves, B390, Mesa 26.3.1, `XMX_LAYER_HEAP_SERVE=all`).** No crash and no xe page fault. Nothing was served, and XeSS took its DP4a path. The classic self-test passed. The heap template was created and exported (853 bytes), but `anvbin_heap_template` refused it: `binding mode 0, 0 surfaces, 0 samplers, inline [255,254,66,67,68,76], push range 0: set 253 start 0 length 256, binding mask 0`. Everything matched the design except the binding mode, which the code expected to be 4 (section 3.5 explains the 0). Without the template, the self-test placeholder was not answered either. Fixed: `layout_type_heap = 0` for 26.3 and 27.0, with heap support keyed on `dyn_state_base`. With the measured bind map, the template check gives `surfaces_offset` = inline id 76, and `anvbin_kernel_heap` gives inline `[66, 67, 68, 76, 255, 254]` with binding mode 0. Mesa's binary import (`vk_pipeline_load_shader_from_binary`) does not look at the pipeline layout, so the kernel binaries load the way the template's did.

**Second run on the device (2026-12-06 22:22, run `heapv2`, the same setup with the fix).** 114 kernels compiled bindless, all 216 kernel pipelines replaced in heap mode, the self-test answered, no xe faults, SR and FG images correct (end screenshots against the DP4a reference), kernel GPU time 1.68 ms per present against about 1.72 ms on the classic path. A/B against the classic path at 35 W: without frame generation 48.9 / 48.4 / 49.9 fps (classic) against 49.0 / 48.5 / 54.4 (heap; the last pair a day/night scene change), FG 4x 149.0 / 149.8 against 148.8 / 148.6; CPU and GPU power the same. Heap mode works and costs nothing, and gave no measurable gain in this GPU-bound game. What it is finished for: the package had to turn vkd3d-proton's heap mode off for every D3D12 game whenever the layer was on.

---

## 8. The Layer Serves Heap Mode by Default (2026-12-07)

The spike, rebased onto the Mesa 27.0 support (`layer-mesa27`, `a180d3f`): `anvbin_kernel_heap` fills the kernel's `prog_data` through the same function as the classic writer (`kernel_prog_data`), so 27.0's `intel_shader_info` in front of the code (`info_first`, `masks_u8`, no `program_size` / `num_relocs` in it) is written for heap kernels as for classic ones. On top of it:

| Part | Change |
|---|---|
| Serving | The layer serves the placeholders vkd3d-proton creates in heap mode by default (`replace_heap`). `XMX_LAYER_HEAP_SERVE=0` leaves them as they are, not replaced and not marked, and leaves the self-test unanswered in heap mode (debugging). The spike's list of hashes is gone. |
| Self-test | `heap_self_test` (section 4.6), after the classic `self_test`: the heap template's round trip and bind map, and a pipeline created from a kernel binary written by `anvbin_kernel_heap`. The shim's self-test in heap mode (`canary_layout` 3: set 0's buffer through a usable push-index table) is answered only after it has passed. It also makes the buffer of the static samplers' states (`heap_sampler_buffer`) and checks that the driver put it into the dynamic visible pool, within reach of a sampler pointer (section 4.5): on a driver whose address layout is not the one of `layouts.h`, the self-test fails and the shim gets no answer in heap mode, instead of every kernel that samples being refused after the answer. The address the pointers are relative to (`DynamicStateBaseAddress`) cannot be checked without a dispatch. |
| Refusals | As in the classic path, a kernel the layer cannot bind in heap mode is listed in `compile_failed.txt` (`mark_failed`), and so is a failed bindless compile; nothing is listed where a self-test failed. Both lines end in ` heap`, not in ` layer`: the shim only looks whether the file exists, so a heap-mode failure would otherwise keep the game on DP4a on the classic heap and on the patched driver as well (nothing retries in perf or stock mode, and the patched driver keeps a ` layer` line). When vkd3d-proton creates a device without `VK_EXT_descriptor_heap`, which is before XeSS asks the shim, the layer sets a marker of such lines alone aside as `compile_failed_heap.txt` (`xmx_failed_heap_aside`); a marker that also lists a kernel of the classic heap stays. The failure still holds in heap mode: when the shim's self-test arrives in that mode again, the layer puts the lines back into `compile_failed.txt` with the time they had (`xmx_failed_heap_back`) and does not answer, so that XeSS stays on DP4a there without another start on no-op placeholders, and the marker is again where the shim's game-update check, `install.sh` and the patched driver's retry find it. That retry compiles a ` heap` kernel its own way and drops the line. |
| Compile script | `CM_BINDLESS=1` passes the bindless flags as internal options (section 4.2). |
| Packer | Bindless handles of 4 bytes are accepted, and `test_heap` compares the surface arguments of both builds instead of expecting binding-table index `k + 1` (kernels with embedded options bring their own). |
| Capture | `XMX_LAYER_HEAP_LOG` logs heap-mode pipelines while they are served, and resolves a kernel's surfaces from its bindless build as well. `XMX_LAYER_HEAP_LOG=2` answers the self-test only where the layer does not serve heap mode. |
| Logs | `heap self-test passed/FAILED: ... (heap template <n> bytes: binding mode ..., inline [...], push range 0: ...)`, `self-test placeholder in vkd3d-proton's VK_EXT_descriptor_heap mode: heap self-test passed` or `... NOT answered: <why>`, `kernel <hash>: replaced in heap mode (...)` or `kernel <hash> (heap mode): not replaced (<why>)`. |
| Package | Section 4.8: the package keeps `VK_EXT_descriptor_heap` off; `XESS_HEAP=1` opts a game in (perf and stock mode, `xmx-stock.sh`). |

**Tests** (2026-12-07; WSL, IGC 2.10.10 + ocloc 25.18, the 106-kernel `KSET`, `layer/tests/build.sh`): everything passes, including `test_heap` for Panther Lake, Battlemage and Lunar Lake (106 of 106 each, heap prologues byte for byte IGA's: 106 for Xe3, 2 x 106 for Xe2), the classic prologues (3 x 106), the Xe2 compile at 128 GRF (106 of 106), `test_compile` (Xe3 and Xe2), `test_compile_parallel`, `test_anvbin` on the exports of 26.3 and 27.0 (26 of 26 each). `tools/tests/install-sandbox.sh`: 143 checks; `tools/tests/hook-sandbox.py`: 435 checks (13 of them for `XESS_HEAP`). The lavapipe smoke test (Mesa 26.3.1 lavapipe with `VK_EXT_descriptor_heap`, a vkd3d-proton-style placeholder kernel and self-test, heap binds and push data) passes without the layer and with it by default, with `XMX_LAYER_HEAP_SERVE=0`, and with `XMX_LAYER_HEAP_LOG=1` and `2`; lavapipe is not a GPU the layer serves, so this checks that a heap-mode application keeps working and that the capture logs. Since the capture is a developer tool (section 6), the same runs pass with the regular layer as well, where `XMX_LAYER_HEAP_LOG` only adds the line `XMX_LAYER_HEAP_LOG ignored: the developer tools are only in the layer of the debug package (or one built with XMX_LAYER_TOOLS=1)` to the log; the layer built with `XMX_LAYER_TOOLS=1` logs the capture (65 `heap:` lines). Both generated prologue tables are reproduced byte for byte by their generators. Since 2026-12-10 `layer/tests/build.sh` also runs `test_synth`, in CI as well: it checks the heap path's code (the `CMLB` parser, the bindless packer, heap kernel binaries in every layout of `layouts.h`, the marker that is set aside and put back) on input it makes itself, without IGC, a kernel set or a device.

**On the device** (2026-12-07; Arc B390 / Panther Lake, the package's Mesa 26.3.1 stock driver, GE-Proton11-16 with vkd3d-proton 3.2, Wuthering Waves with XeSS SR + FG 4x as the user plays it, the user's TDP profile (35 W PL1), standing still after login). The layer and compile script of this tree came from a folder of their own; the installed hook was kept from changing `VKD3D_DISABLE_EXTENSIONS` (layer glob, empty `ANV_CM_KERNEL_DIR`), and heap mode was on through the list `XESS_HEAP=1` now gives, `VK_EXT_descriptor_buffer,VK_KHR_present_wait2`, with no other variable:
* In each of the 4 heap runs: `heap self-test passed (heap template 853 bytes: binding mode 0, 0 surfaces, 0 samplers, inline [255,254,66,67,68,76], push range 0: set 253 start 0 length 256, binding mask 0; surfaces offset inline id 76)`, the self-test placeholder answered in heap mode, 216 of 216 kernel pipelines replaced in heap mode, none `not replaced`. 114 kernels were compiled bindless at the first run, none failed; `compile_failed.txt` was never written. The classic runs (the same layer, `VK_EXT_descriptor_heap` off) replaced 216 of 216 the classic way. No `xe` or `drm` lines in `journalctl -k` in any of the 8 runs.
* Images: the end screenshots of the heap runs show the same scene as the classic runs next to them, with no corruption (night, XeSS SR + FG 4x; one heap run in an idle animation with effects).
* A/B, interleaved classic / heap, login + 60 s, a 20 s window (fps from the layer's `XMX_LAYER_PROF` lines, RAPL, GPU busy):

| Pair | Classic fps | Heap fps | XeSS kernels, ms per present (classic / heap) | Package W | CPU cores W | GPU W, MHz |
|---|---|---|---|---|---|---|
| 1 | 149.2 | 144.5 | 1.221 / 1.238 | 34.3 / 33.8 | 8.05 / 8.25 | 20.2, 2200 / 19.5, 2156 |
| 2 | 151.2 | 149.4 | 1.210 / 1.252 | 34.3 / 34.7 | 8.03 / 7.91 | 20.2, 2210 / 20.6, 2195 |
| 3 | 150.5 | 151.4 | 1.214 / 1.254 | 34.3 / 34.4 | 8.02 / 7.95 | 20.2, 2214 / 20.3, 2210 |
| Mean | 150.3 | 148.4 | 1.215 / 1.248 | 34.3 / 34.3 | 8.03 / 8.04 | |

  The heap kernels took 2.7% more GPU time, 0.033 ms per present (about 0.5% of a present interval): +2.2 to +2.5% for the three largest kernels, +4 to +5% for small ones, the fixed cost per thread of the push data load and the handle arithmetic plus one `mov a0` per send. The frame rate difference (−1.2% on average; −3.2%, −1.2%, +0.6% per pair, the first heap run at a lower GPU clock and 91% GPU busy against 95%) lies within the spread of these runs and of the spike's (section 7). CPU and package power were the same. In this GPU-bound scene at 35 W heap mode gains nothing, and what it costs (1.2% on average) is within the spread of the runs.

* **`XMX_LAYER_HEAP_SERVE=0`** (one run, heap mode on in vkd3d-proton): `self-test placeholder in vkd3d-proton's VK_EXT_descriptor_heap mode NOT answered: heap mode is off (XMX_LAYER_HEAP_SERVE=0). XeSS uses its DP4a path`, no kernel created or replaced, nothing written to `compile_failed.txt`.
* **Mesa 27.0** (a build of main, `MESA=zz-main`, one heap run after the A/B): `self-test passed: Mesa 27.0.0-devel`, `heap self-test passed (heap template 1609 bytes: binding mode 0, 0 surfaces, 0 samplers, inline [255,254,66,67,68,76], push range 0: set 253 start 0 length 256 ...; surfaces offset inline id 76)`, the self-test answered, 216 of 216 kernels replaced in heap mode, no kernel messages, a correct image; 151.9 fps, XeSS kernels 1.236 ms per present. The heap path writes 27.0's binaries (`intel_shader_info` in front of the code) through the shared `kernel_prog_data`, and ANV 27.0 lays out the heap template's bind map as 26.3 does.

* **Cyberpunk 2077**, built-in benchmark (`--launcher-skip -skipStartScreen -benchmark`) with the user's settings (XeSS SR + XeSS-FG, `XESS=latest XESS_FG=3`, 1920×1200), the same layer, two runs per mode in the order heap, classic, heap, classic: average 132.20 / 132.37 fps in heap mode against 132.74 / 132.77 classic (−0.35%), minimum 113.3 / 112.8 against 112.7 / 112.8. 153 of 153 kernel pipelines replaced in heap mode (among them SR's sampling `0f9a01d718db584d`, 18 surfaces and a static sampler), none refused or failed; XeSS kernels about 2% longer per present than classic (the last 5 s profile of each run: 1.244 / 1.239 against 1.218 / 1.215 ms). A screenshot during the heap benchmark shows a correct image. `journalctl -k` had no GPU fault, reset or hang; every start of the game, in both modes, logged a failed display modeset check (`[CRTC:153:pipe A] mismatch in vsc dp vsc sdp`: BT.2020 at 10 bpc expected, sRGB found), unrelated to the layer.

**A cheaper prologue (second series, 2026-12-07).** The heap prologue now loads only the push dwords the kernel's tables use (the smallest transposed load, `d32x{1,2,3,4,8,16,32,64}t`, that holds the highest one: 8, 16 or 32 dwords for WuWa's kernels instead of 64), issues that load first and waits for it only after the cross-thread data and the local ids are built, and adds `surfaces_offset` to each distinct constant once (two bases for vkd3d-proton: images, raw buffers), so that a handle takes a shift and an add instead of three instructions. Prologue sizes for WuWa's kernels: 19 surfaces 75 → 58 instructions, 8 surfaces 41 → 34, 5 surfaces 31 → 27 (the classic prologue has 13–14); over XeSS's 106 kernels with vkd3d-proton's mapping 3673 → 3143 instructions (−14%). The C tables match IGA for all 106 kernels on Xe3 and Xe2, and IGA decodes each load as the intended `load.ugm.d32xNt.a64`. Measured on the device with a build that could also emit the earlier forms (GPU-bound, the user's settings, 2 runs each, interleaved; XeSS kernel time per present, measured and scaled to 2200 MHz with each run's mean GPU clock, because the clock varied between runs from 2164 to 2235 MHz):

| Prologue | ms per present | at 2200 MHz |
|---|---|---|
| Classic path | 1.216 | 1.207 |
| Heap, all 64 dwords, waited for at once (before) | 1.250 (+2.8%) | 1.259 (+4.3%) |
| Heap, only the dwords needed | 1.247 (+2.5%) | 1.264 (+4.7%) |
| Heap, also reordered and with bases (now) | 1.238 (+1.8%) | 1.255 (+4.0%) |

The smaller load changes nothing measurable, and the reordering with the bases saves 0.3–1%, within the spread of the runs. What remains is in the kernel bodies: a bindless send needs its handle in `a0`, so the compiler puts a `mov a0` in front of every send. The bodies have 1.4–9% more instructions than their stateful builds (`87ad2c50` 1810 → 1853, `0ed5ac15` 1432 → 1452, `0c29fb07` 667 → 702, `d807ff63` 370 → 404). Per kernel at 2200 MHz the heap kernels take +3.8 to +4.9% (the large ones) and up to +7% (small ones, where the sends are a larger share of the instructions); the layer cannot change that without a compiler option that hoists those moves. Every prologue instruction still waits for the one before it (`{A@1}`); an exact dependency annotation would shorten it further, but the prologue is too small a part of the time for that to show. One more run with the final build (without the switch between the three forms): the heap self-test passed, 216 kernel pipelines were replaced in heap mode, the image was correct, and the XeSS kernels took 1.241 ms per present.

**CPU time per frame (second series, 2026-12-07).** Heap mode is about CPU time: vkd3d-proton writes descriptors into the heap instead of into descriptor sets. The runs above were GPU-bound (95% busy), so the A/B was repeated with headroom on the GPU, without touching power limits, TDP, the governor (performance, EPP performance and PL1 35 W in every run) or the TDP plugin. The game's settings alone did not get there: with XeSS Performance (`Xess2Quality=6`; the game logs `r.XeSS.Quality = 1`) and lower image, shadow and effect quality the frame rate rose, but the GPU stayed 86–93% busy (one heap run each: 172, 183 and 212 presents per second), and the game's frame rate option (`CustomFrameRate`) did not cap it. Two states were measured, 3+3 runs each, interleaved (classic, heap, classic, …), with the CPU time of all of the game's threads (`/proc/<pid>/task/*/stat`, user + system) over the same 20 s window as GPU busy and RAPL:

| XeSS Performance + FG 4x | presents/s | GPU busy | GPU MHz | package / core / uncore W | CPU (cores) | CPU ms per rendered frame |
|---|---|---|---|---|---|---|
| `CustomFrameRate=0`, classic | 162 (154–173) | 80% | 2225 | 31.0 / 8.1 / 17.3 | 3.78 | 93.3 (89.0–97.8) |
| `CustomFrameRate=0`, heap | 171 (159–181) | 84% | 2260 | 32.1 / 8.3 / 18.1 | 3.76 | 87.9 (84.6–92.2) |
| `VKD3D_FRAME_RATE=120`, classic | 120 | 62% | 1966 | 24.9 / 7.0 / 13.0 | 2.88 | 96.1 (95.2–97.6) |
| `VKD3D_FRAME_RATE=120`, heap | 120 | 63% | 2004 | 24.7 / 7.0 / 12.6 | 2.79 | 93.0 (92.6–93.7) |

The uncapped pair is not a clean comparison: each mode's frame rate spread over 12–14%, and the game's threads used about the same CPU time per second at any frame rate (3.7–3.8 cores), so their time per frame mostly follows the frame rate. With the presents capped at 120 per second (vkd3d-proton's frame limiter: 30 rendered frames per second at FG 4x) both modes render the same frames, and every heap run used less CPU time per frame than every classic run: −3.1% on average, 3.0 ms per rendered frame or 0.09 of a core at 30 fps. The saving is spread over the threads that build and record the rendering work (ms per rendered frame, classic → heap): game thread 15.1 → 14.6, RHI thread 13.3 → 12.8, render thread 9.3 → 9.1, the task graph workers together 37.0 → 35.3. vkd3d-proton's queue thread (1.6), its swapchain thread (9.2, the frame limiter) and XeSS-FG's present thread (5.7) are the same in both modes, and so are the package and core power (24.9 / 24.7 W, 7.0 W). On the GPU side the XeSS kernels took 3.3% longer per present in these runs as well (1.224 → 1.264 ms). On this handheld the GPU is close to the limit at every setting, so the saving does not become frame rate here; it would where the CPU limits the frame rate.

**Open:**
* The kernel bodies' bindless addressing (+1.4–9% instructions, the remaining +2–5% GPU time of XeSS's kernels in heap mode; see above). Only the compiler can remove it.
* Sampler tables in heap mode (a sampler in a descriptor table, patch 0005's case, e.g. FSR 4 builds on CM kernels) are not served: such a kernel is listed in `compile_failed.txt` (section 4.5 has the way: the sampler heap's offset in the inline data, like `surfaces_offset`).
* Xe2 is checked offline only (section 4.9).
* Heap mode on the driver with the performance series (perf mode, the default on Xe3) has been checked only on the no-op DRM shim (all 106 kernels of the test set replaced in heap mode, `8bca0cf`), not on a device.
* The optional GPU self-test (section 4.6).
* The lavapipe smoke test is not in the repository (a test program kept outside it), so neither `layer/tests/build.sh` nor CI runs it (it needs a lavapipe with `VK_EXT_descriptor_heap`, Mesa 26.3 or newer).
