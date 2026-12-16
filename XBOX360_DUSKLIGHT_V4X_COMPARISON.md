# Xbox 360: Dusklight / Vulkan4Xenon comparison

## Scope and verification

Read-only comparison. **No PPSSPP rendering source was edited, no Dusklight source was edited, and nothing was built or run.** No rendering claim here is presented as a fresh hardware measurement.

Repository given:

```text
https://github.com/xenosworks/dusklight-xenon.git
```

Inspected cloned revision:

```text
Dusklight-Xenon branch xenon: 5c3953c97a1dcb73f552e689b2f3e84d2b5ffac3
Aurora-Xenon branch xenon:    2b5dc011b2d6ccfcb361a58744f9f98d8b49cb3e
```

Relevant Dusklight source:

- `docs/README-xsdk.md`
- `CMakeLists.txt`, `if (XSDK)`
- `extern/aurora/lib/vulkan4xenon/`
- `extern/aurora/lib/gfx/render_worker.*`
- `extern/aurora/lib/gfx/frame.cpp`
- `extern/aurora/lib/vulkan4xenon/device.cpp`
- `extern/aurora/lib/vulkan4xenon/backend.cpp`
- `extern/aurora/lib/vulkan4xenon/pipeline.cpp`
- `extern/aurora/lib/vulkan4xenon/program.cpp`
- `extern/aurora/lib/vulkan4xenon/encoding.cpp`
- `extern/aurora/tools/build_glsl_pack.py`
- `<vulkan4xenon>/tools/build_shaders.py`; in PPSSPP the corresponding checkout is `ext/vulkan4xenon`
- `platforms/xenon/glsl_pack.c`
- `platforms/xenon/shaders`

Current PPSSPP revision inspected:

```text
ext/vulkan4xenon HEAD: 2901d33c153498bd91a7b9ea8dad546f5ef747a6
PPSSPP V4X path:      ext/vulkan4xenon
Xbox360 renderer:     GPU/Vulkan4Xenon
Xbox360 frontend:     Xbox360/main.cpp
Xbox360 thin3d:       Common/GPU/Vulkan4Xenon/thin3d_v4x.cpp
```

Current `ext/vulkan4xenon` working tree already has local changes in `src/descriptor.c` and `src/queue.c`. `Xbox360/main.cpp` and other PPSSPP files also have pre-existing working-tree changes. None are changes made by this check and none must be overwritten. Inspect current `git diff`. Current `HEAD` versus cloned upstream differs separately from current *working-tree* differences.

Separately cloned `xenosworks/vulkan4xenon` revision `077b5e2a6e1d2944922e1402c712b5e50bcc3740`. Between current `ext/vulkan4xenon` `HEAD` `src` and cloned upstream `src`, only a swapchain readback addition in `command_buffer.c` was found. Dusklight does **not** pin `vulkan4xenon` in its `.gitmodules`; `VULKAN4XENON_DIR` names a built sibling checkout. Therefore checked-in Dusklight shader packs do not, by themselves, prove which V4X commit generated them.

### Relevant Dusklight configuration

Dusklight's XSDK configuration contains, among other things:

```cmake
option(DUSK_XSDK_RECORD_GLSL ... OFF)
option(DUSK_XSDK_GLSL_PACK ... ON)
set(DUSK_XSDK_MSAA 4 ...)
```

`AURORA_FRAME_SLOT_COUNT=2` is in **Aurora's** `CMakeLists.txt`, not Dusklight's root `if (XSDK)`. Dusklight's XSDK block sets/forces these frame pools and caps:

```text
AURORA_VERTEX_POOL_SIZE
AURORA_UNIFORM_POOL_SIZE
AURORA_INDEX_POOL_SIZE
AURORA_STORAGE_POOL_SIZE
AURORA_TEXTURE_UPLOAD_POOL_SIZE
AURORA_INDEX_PATTERN_VERTICES
AURORA_TEXTURE_CONTENT_CACHE_BYTES
AURORA_TEXTURE_PRECONVERT_READY_BYTES
AURORA_TEXTURE_PRECONVERT_QUEUE_BYTES
```

**Aurora**, when `AURORA_GFX_BACKEND=vulkan4xenon`, forwards `AURORA_VULKAN4XENON_VERTEX_CACHE_BYTES`; Dusklight leaves it at Aurora's default unless configured separately.

Dusklight reports itself as 1280x720 with `DUSK_XSDK_MSAA` samples, default 4. Its documentation says 4 samples ran as fast as 1 or 2 once tiled passes stopped waiting, **for Dusklight**. It does not prove PPSSPP would benefit.

Dusklight's shader-pack path uses:

- `DUSK_XSDK_RECORD_GLSL=ON`: null backend; record programs under `game:\shaders`.
- `DUSK_XSDK_GLSL_PACK=ON`: link `platforms/xenon/glsl_pack.c`.
- `build_glsl_pack.py --optimize`.
- Checked-in pack says 152 programs; `v4x_shader_bundle` has 152 entries; `aurora_glsl_pack` has matching SPIR-V entries.
- Checked-in pack `V4xShader` entries include precompiled Xenos containers, pooled literals, resources, and clip planes.
- `aurora_glsl_pack` maps Aurora program hashes to offline SPIR-V.
- `v4x_shader_bundle` maps SPIR-V hash + size + instanced variant to offline Xenos microcode.
- `build_shaders.py --optimize` documentation says xost rewrites instructions for fewer instructions with identical results.
- `build_glsl_pack.py` documentation says **Xbox 360 pixel shading is most of a frame's GPU time**.

---

# Main findings

1. **Dusklight is not a drop-in replacement.** Its Vulkan4Xenon rendering pipeline uses patterns current PPSSPP Xbox360 V4X does not have; shader inventory, rendering semantics, correctness, cache versions, `eDRAM`, render targets, and measurements must match before adapting anything.
2. **Per-texture uploads are serialized in PPSSPP.** Every `UploadTexture()` immediate copy ends in `vkQueueWaitIdle`; staging + command resources are temporary. Conditional adaptation: queued uploads, pooled/reused staging, completion tracking, deferred `retire()`, correct ordering, safe destruction/free.
3. **PPSSPP uses a serialized one-frame pipeline.** Current Xbox360 emulation/render/present + V4X `BeginFrame` / `EndFrame` share one command buffer + fence + shared streams. Dusklight uses `render_worker`, **two frame slots**, separate per-slot command/fence/stream/descriptor resources, and `FrameSlotCount=2`. Conditional adaptation after `beginN` / `end` + headroom is measured; don't add `FrameSlotCount` alone.
4. **Dusklight has an offline optimized shader pack.** `DUSK_XSDK_RECORD_GLSL`, `DUSK_XSDK_GLSL_PACK`, `platforms/xenon/glsl_pack.c`, generated `v4x_shader_bundle`, optional `aurora_glsl_pack`, `build_glsl_pack.py --optimize`, precompiled Xenos + SPIR-V, offline `xost` instruction optimization, warm disk caches. Current PPSSPP generates shaders dynamically; conditional adaptation is a **PPSSPP-specific** recorded + optimized `v4x_shader_bundle`, not Dusklight's GX pack.
5. **Per-draw cost is verified in both.** PPSSPP per draw allocates/writes descriptors, updates UBOs, appends streams, emits draws; Vulkan4Xenon replays all commands at `vkQueueSubmit`. Per submit `xsdk_gpu_invalidate(0, ALL_MEMORY_BYTES)`. Profile `V4X_PROFILE_DISPATCH`, `PIPELINE`, `CONSTANTS`, `RESOURCES`, `CHECKS`, `DRAWS`, `COMMANDS`, `SUBMIT`, `V4X_PROFILE_WAIT_*`, GPU time. Candidates only after measurement: reduce draws/state/pipeline churn, pooled persistent caches, prebuilt indices, batching, UBO/descriptor reduction, `PM4_LOAD_ALU_CONSTANT`, etc.
6. **Render-pass / `eDRAM` optimization is conditional.** Dusklight has `Load` / `Clear` / `DontCare`, color/depth clear/load, `DepthStore`, `fromRead`, `multisampled`, render-pass caches, `clear_resolves`, `drawn_back`, `resolves_put_off`, `late_resolves`, `tiled_*`. Current PPSSPP V4X has simpler render passes + `LOAD` / `STORE`. Copy only after `V4X_PROFILE_PASS_*`, `V4X_EDRAM`, `end`, `prep`, `copy`, `beginP`, `beginH`, `COMMANDS`, `RESOURCES` measurements + correctness tests.
7. **MSAA is available in Dusklight but hardcoded off in PPSSPP V4X.** Dusklight defaults 4 samples; Vulkan4Xenon supports 1/2/4 where possible. Current PPSSPP uses `VK_SAMPLE_COUNT_1_BIT`, ignores `multiSampleLevel`, `InvalidateMSAAPipelines()` no-op. Conditional 1/2/4 test requires implementing image/depth/render-pass/pipeline/resolve/cache changes; **setting PPSSPP `iMultiSampleLevel` alone does nothing.**
8. **Mips / formats / memory pooling are conditional.** Dusklight has mips, BC1/R8/RG8/R32/RGBA8 options, pooled memory, preconverted caches, bounded texture caches, frame pools. Current PPSSPP `TextureCacheVulkan4Xenon` uses RGBA8 + `mipLevels=1`; V4X itself has some format support. Conditional only after bandwidth/fill-rate/memory + rendering checks.
9. **CPU compiler differences aren't conclusions.** Dusklight says Xenon has VMX128 but not POWER7 VSX. PPSSPP uses `-mcpu=cell`, `-mno-altivec`, `-fno-pic`, reserved registers; generated `CXX_FLAGS` has `-O3 -DNDEBUG`. No generated instruction inspection or compiler test was run. `RelWithDebInfo`, `-mcpu`, vectorization, `VMX128`, `mcpu=xenon`, etc. need measurement; don't guess.
10. **Measurement comes first.** Current PPSSPP `V4XTIME`: `run`, `prep`, `beginP`, `copy`, `end`, `beginH`, `beginN`. Current logs can themselves hurt; Iteration 1 tests quiet logging. Rebuild Vulkan4Xenon `V4X_PROFILE=1`; find dominant field/stage before choosing adaptation.

## Verified correctness / incoherence blockers

- PPC JIT `PPCJit.h/.cpp` matching `CompIR_*` `override` inconsistency + stale comments; optional JIT currently disabled.
- Xbox360 `g_graphicsContext` null checks on boot-failure cleanup; “continuing headless” isn't configured.
- `GPU_USE_SHADER_BLENDING` advertised vs `pipelineState_.Convert(..., false)`; `BindShaderBlendTex` no-op; `BoundFramebufferTexture` not wired.
- `V4XPushBuffer` host growth vs `V4XBuffer` silent rejection; no `vkAllocateDescriptorSets` error path.
- `CreatePipelineImpl` logic-op `state` passed but `logicOpEnable=VK_FALSE`, `logicOp=VK_LOGIC_OP_COPY`.
- `cpuLitBuf`, `plan.hardwareScaling`, `cpuLit`, other bring-up incompleteness.
- `sampleFrame_` currently `(f%60)==0 || f>=2000`, then `V4XDRAW`, `V4XSKIPSW`, `LogDrawSample`; per-texture `V4X: buildtex`, CLUT, pipeline, `V4XTIME`, `frame`, shader-cache logs remain; `xsdk_log_set_dbgprint(false)` doesn't suppress `xsdk_log_write`.
- `SYSPROP_CAN_JIT=true` + Xbox360 “no JIT” comment + actual `CPUCore::INTERPRETER`.
- `numVertsDrawn`, `numSoftTransformedDraws`, `numTexturesDecoded`, `numPipelinesCreated`, shader-cache hits, pipeline hits, `V4X` `commands` / `draws`, GPU time are measurement targets; don't infer all are currently exposed.
- Existing working-tree changes in `Xbox360/main.cpp`, `ext/vulkan4xenon`, etc. are not ours; inspect `git diff`; don't reset/overwrite.

---

# Verified differences

## 1. Frame scheduling and frames in flight

### Dusklight

Dusklight does not call V4X `BeginFrame` / `EndFrame` directly in game rendering. It uses Aurora `render_worker`.

Verified:

- `render_worker::FrameSlotPool`.
- `FrameSlotCount`, default **2**.
- Separate `VkCommandBuffer` per slot (`g_commands[FrameSlotCount]`).
- Separate `VkFence` per slot (`g_fences[FrameSlotCount]`).
- `g_slotFree`; `acquire_slot()`, `release_slot()`.
- `render_worker` queues `BeginFrame`, `EncodePass`, `EndFrame`, `Sync`, `Shutdown`.
- `submit_frame(slot, ...)`.
- Separate `FrameState` per slot in `encoding.cpp`.
- Per-slot streaming pools.
- `VertexCache` constructed with `FrameSlotCount`.
- `g_retired` / `retire()` / `run_retired()` for deferred release.
- `g_completed` / `g_submitted`, with a separate GPU-waiter thread.

This permits recording/drawing multiple frames at once instead of always waiting for the previous frame before starting the next.

### PPSSPP Xbox360 / V4X

Current PPSSPP Xbox360 uses a serialized one-frame pipeline in `Xbox360/main.cpp`:

```text
PSP_RunLoopFor
PrepareCopyDisplayToOutput
EndHostFrame
BeginFrame(present)
CopyDisplayToOutput
EndFrame
BeginHostFrame
BeginFrame(next)
```

`PSP_RunLoopFor`, GPU work, output preparation, rendering, submission, and `BeginFrame(next)` all run on the Xbox360 frontend loop. `BeginFrame(next)` waits for `fence_` before command-buffer reset/recording. Only audio has a separate Xbox360 feeder thread.

`Common/GPU/Vulkan4Xenon/thin3d_v4x.cpp` has:

- one `VkCommandBuffer cmd_`;
- one `VkFence fence_`;
- one `recording_` / `inFrame_`;
- no `FrameSlotCount`;
- no render-worker queue;
- no per-slot `V4XPushBuffer`;
- `EndFrame()` submits but does not wait;
- `BeginFrame()` on the next frame waits.

`DrawEngineVulkan4Xenon` has one `V4XPushBuffer` for vertices and one for indices. `V4XPushBuffer::BeginFrame()` resets `used_`, `synced_`. One `descPool_` is reset per frame after the fence condition described in source; no per-slot descriptor pools are present.

**Should it adapt?** Conditional, after `beginN`, `end`, and `run` measurements. **Not a drop-in change.** A two-slot version needs per-slot:

- command buffer;
- fence;
- `V4XPushBuffer` vertex/index/uniform storage;
- `ShaderManagerVulkan4Xenon::baseUBO_`, `lightUBO_`, `baseOffset_`, `lightOffset_`;
- `descPool_`;
- render-pass targets only if same targets are concurrently read/written;
- `V4X` eDRAM assumptions;
- last-pipeline / render-pass invalidation state;
- pending shader/texture/framebuffer invalidation;
- shader-cache writes;
- ordered queue ownership;
- deferred `vkDestroy*` / `vkFree*` release.

The **first measured test** should be profiling current `beginN`, not implementing two slots. If `beginN::vkWaitForFences` is high while `end`, `run`, `copy`, `prep`, `beginP`, `beginH` leave headroom, test `FrameSlotCount=2`; do not assume it helps if CPU emulation (`run`) or GPU rendering (`end` / GPU time) is already saturated.

## 2. Per-draw work and batching

### Dusklight

Verified in `render_worker`, `encoding.cpp`, `pipeline.cpp`, `record.cpp`, and `decode.cpp`:

- frame slots;
- per-frame vertex / uniform / index / storage pools;
- persistent `decode::VertexCache`, sized `AURORA_VULKAN4XENON_VERTEX_CACHE_BYTES`, one cache area per `FrameSlotCount`;
- `AURORA_INDEX_PATTERN_VERTICES`: prebuilt quad/strip/fan index patterns up to 4096 vertices;
- merged draw counts exposed as `mergedDrawCount` versus `drawCallCount`;
- sampler cache keyed by sampler config;
- pipeline cache keyed by pipeline config/render target layout;
- generated shader cache;
- `retire()` for deferred resource release;
- pooled texture uploads;
- per-draw pipeline/resource processing profiler fields.

### PPSSPP

`DrawEngineVulkan4Xenon::Flush()`, hardware-transform path, per draw:

1. Decode or obtain vertices.
2. Process indices.
3. Apply texture / sampler if dirty.
4. Create/get pipeline if shader / raster / vertex / transform key changed.
5. `ConvertStateToVulkanKey` if relevant state dirty.
6. `shaderManager_->UpdateUniforms`.
7. `UpdateUBOs`, pushing base and light UBOs if dirty.
8. `vkAllocateDescriptorSets`.
9. Fill three image descriptors + two dynamic-uniform descriptors.
10. `vkUpdateDescriptorSets(..., 5, ...)`.
11. `BindGameDescriptorSet`.
12. `V4XPushBuffer::Sync`.
13. `vkCmdBindVertexBuffers`.
14. `vkCmdBindIndexBuffer` if indexed.
15. `vkCmdDraw` / `vkCmdDrawIndexed`.
16. Vulkan4Xenon replays those commands at `vkQueueSubmit`.

Software-transform path per emitted draw decodes, runs `RunSoftwareTransform`, fixes provoking vertices, applies texture, gets/creates pipeline, updates UBOs, allocates/writes descriptors, pushes transformed vertices/indexes, calls `vkCmdDrawIndexed`. Both paths have per-draw diagnostic calls, although diagnostic output is gated by `sampleFrame_`.

Vulkan4Xenon `vkQueueSubmit`, per submit, verified to:

```c
__asm__ volatile("sync" ::: "memory");
xsdk_gpu_invalidate(0, ALL_MEMORY_BYTES);
...
replay_commands(...);
...
xsdk_gpu_fence();
```

It replays **all** recorded commands on CPU. `vkQueueSubmit` profiling includes `DISPATCH`, `PUSH`, `PIPELINE`, `CONSTANTS`, `RESOURCES`, `CHECKS`, `DRAWS`, `COMMANDS`, `SUBMIT`. Uniform buffers are copied into float constants at replay; push constants are float constants; one queue means semaphores do nothing.

**Should it adapt?** Only after `V4X_PROFILE` identifies which per-draw stage dominates. Candidates:

- reduce `numDraws`, `numCommands`, render-state changes, pipeline changes;
- reduce per-draw descriptor writes / UBO updates;
- persistent per-slot pools;
- prebuilt index patterns;
- reuse vertex data where cache hits are possible;
- batch compatible draws;
- evaluate `PM4_LOAD_ALU_CONSTANT`, explicitly listed as later Vulkan4Xenon work requiring a probe; don’t remove partial constant writes without hardware verification;
- evaluate `V4X_PROFILE_RESOURCES`, `CONSTANTS`, `PIPELINE`, `DRAWS`, `COMMANDS`, `SUBMIT`, `V4X_PROFILE_WAIT_*`.

Do not infer all Dusklight batching applies. PPSSPP's `DrawEngineCommon` already has deferred draw accumulation and merging, but per `Flush()` costs remain. Dusklight's checked-in rendering pipeline and PPSSPP's PSP GE rendering have different shader inventories, draw types, render targets, and framebuffer rules.

## 3. Texture uploads and memory allocation

### Current PPSSPP V4X

Verified `Common/GPU/Vulkan4Xenon/thin3d_v4x.cpp::CreateTexture()`:

- `vkCreateImage`;
- `vkGetImageMemoryRequirements`;
- `vkAllocateMemory`;
- `vkBindImageMemory`;
- `vkCreateImageView`;
- optional `UploadTexture...`;
- image `vkFormat` conversion;
- one `VkImage`, one `VkDeviceMemory`, one `VkImageView` per `V4XTexture`;
- `mipLevels=1`;
- `samples=VK_SAMPLE_COUNT_1_BIT`;
- `tiling=VK_IMAGE_TILING_OPTIMAL`;
- memory type chosen with `VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT`.

Verified `UploadTexture()` per upload:

```c
vkCreateBuffer(... staging ...);
vkGetBufferMemoryRequirements(...);
vkAllocateMemory(...);
vkBindBufferMemory(...);
vkMapMemory(...);
memcpy(...);
vkUnmapMemory(...);

BeginImmediate();
vkCmdCopyBufferToImage(...);
EndImmediate(cmd);
```

with `EndImmediate()`:

```c
vkEndCommandBuffer(cmd);
vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE);
vkQueueWaitIdle(queue_);       // full queue drain per immediate upload
vkFreeCommandBuffers(...);
```

The staging `VkBuffer`, staging `VkDeviceMemory`, temporary packed `std::vector`, command buffer, command submission, and `vkQueueWaitIdle` are per upload. `UploadTextureWithCallback` can create a packed temporary. Staging memory uses `HOST_VISIBLE | HOST_COHERENT`. The source also has per-call allocation in `V4XBuffer`; framebuffer/image creation uses separate `vkAllocateMemory`; release paths free separately.

PPSSPP texture cache `TextureCacheVulkan4Xenon::BuildTexture()` creates a new `Draw::Texture` for each prepared cache build after `ReleaseTexture(entry,true)`. Before `CreateTexture`, it builds a `std::vector<uint8_t>` RGBA8 image. `DecodeTextureLevel`, `EXPAND32`, source PSP texture-format conversion, and alpha analysis run on CPU. Only level 0 is created; no generated or loaded mip chain. `plan.hardwareScaling=false`; `plan.slowScaler=true`. Rebuild rate versus cache hit rate must be measured.

### Dusklight

Dusklight `make_texture()` uses `allocate()`, a mutex-protected shared memory pool, not per-image `vkAllocateMemory`. `allocate()` searches `MemoryPool` blocks, uses aligned free ranges, adds blocks, reuses/frees ranges, has cached/video/main/UI pools, tracks `mapped`, offsets, `pool`, and `size`; frees with `free_allocation`. It also creates `mipLevels` for `TextureUsage::Sampled`. `retire()` defers release until safe. `stage_upload()` creates a staging `VkBuffer`, takes memory from a pool, copies rows, returns an `UploadBuffer`; it does not `vkQueueWaitIdle`. Texture caches and conversion-ahead caches are explicitly bounded. Dusklight also supports additional formats when available, including BC1, R8, RG8, R32, etc.; PPSSPP V4X currently uploads tightly packed RGBA8 for the PPSSPP texture path.

**Should it adapt?** **Yes for measurement first; implementation is higher effort.** Concrete checks:

```text
numTexturesDecoded
V4X: buildtex count
V4X_PROFILE_CALL_IDLE_WAIT
V4X_PROFILE_UPLOAD_BYTES
V4X_PROFILE_UPLOAD_UNCACHED_BYTES
V4X_PROFILE_BUFFER_BYTES
V4X_PROFILE_WAIT_DRAWS
V4X_PROFILE_WAIT_USED
rendered output correctness
memory pressure
```

Conditional implementation:

- Replace `BeginImmediate` + `EndImmediate` + `vkQueueWaitIdle` per `UploadTexture` with a queued immediate-copy submission on the same ordered queue.
- Keep staging buffer + memory + command buffer + packed data alive until transfer completion.
- Add `PendingUpload` records containing `VkCommandBuffer`, `VkBuffer`, `VkDeviceMemory`, optional `VkFence`, and any temporary data ownership.
- Poll `vkGetFenceStatus`; on completion `vkFreeCommandBuffers`, `vkDestroyBuffer`, `vkFreeMemory`.
- Or implement Dusklight-style `retire()`, `run_retired(completed)`, `g_submitted`, `g_completed`, `g_retired`, and a GPU-waiter/fence signaling path.
- Reuse a staging ring or per-frame upload pool. Because V4X `vkCmdCopyBufferToImage` and render-pass ordering depend on `eDRAM`, verify `image_written`, cache invalidation, render-pass `Load` / `Clear` / `DontCare`, `eDRAM` state, output correctness, and source/destination synchronization.
- Separately test a `MemoryPool` for `V4XBuffer`, staging, `V4XTexture`, `V4XFramebuffer`, not just remove `vkQueueWaitIdle`.

**Correctness constraint:** `vkQueueWaitIdle` is simple serialization. Removing it requires retaining staging until copy completion, ordering later sampling against copy completion, and deferring destruction/free. Vulkan4Xenon has one ordered queue, which can help, but it does not eliminate resource-lifetime requirements.

## 4. Offline shader packing and optimization

### Current PPSSPP V4X shader path

PPSSPP shader manager `CompileV4XModule()` calls `Draw::CreateShaderModule`, **not** a checked-in PPSSPP `v4x_shader_bundle` pack. `Draw::CreateShaderModule`:

1. Receives generated GLSL.
2. Converts `data` / `dataSize` to `std::string`.
3. Calls `GLSLtoSPV(...)`.
4. Calls `vkCreateShaderModule`.
5. Returns `V4XShaderModule`.

PPSSPP `GLSLtoSPV` uses glslang `EShMsgSpvRules | EShMsgVulkanRules`, `GlslangToSpv`, `options.disableOptimizer=false`, `options.optimizeSize=false`, `options.generateDebugInfo=false`. Its `cache` argument is `(void)cache`. It does not implement a disk `SPIRVCache` itself.

Shaders are generated dynamically by `GenerateVertexShader` / `GenerateFragmentShader`, keyed by `VShaderID`, `FShaderID`, rendering feature bits, clip flags, shader language capabilities, driver bugs, etc. `V4XVertexShader`, `V4XFragmentShader`, `PipelineManagerVulkan4Xenon`, and `GPU_Vulkan4Xenon` have caches. PPSSPP `GPU_Vulkan4Xenon` can load/save shader/pipeline cache. PPSSPP does not currently call `v4x_shader_counts`, but Vulkan4Xenon itself has `v4x_shader_counts`.

Vulkan4Xenon `vkCreateShaderModule`, when SPIR-V isn't in `v4x_shader_bundle`, `cached_or_compiled()`:

1. `read_cached()` from `v4x_set_shader_cache()` directory, versioned `xsc-*`.
2. `compile()` via `xsdk_xsc_compile`.
3. `options.optimize=true`.
4. `keep_on_disk`.
5. Keep per-device shader.

Current PPSSPP `thin3d_v4x.cpp` calls `v4x_set_shader_cache("game:\ppsspp\v4xcache")`. **If SPIR-V wasn't in the offline bundle, runtime GLSL→SPIR-V still has to run**, but Xenos recompilation can be avoided on warm Vulkan4Xenon cache. A warm PPSSPP pipeline cache can avoid some shader/pipeline recreation, but isn't the same as an offline SPIR-V + Xenos pack.

### Dusklight

Dusklight's offline pack avoids **both** runtime GLSL→SPIR-V **and** runtime Xenos compilation for recorded shaders. `from_pack()` returns packed SPIR-V; Vulkan4Xenon `in_bundle()` returns packed Xenos. Programs not in pack fall back to disk SPIR-V, runtime glslang, disk Xenos cache, or runtime xost. `--optimize` adds offline Xenos instruction rewriting. Dusklight says pixel shading is most of a frame's GPU time, which makes optimized shader instructions a candidate, not a promised PPSSPP win.

### Required PPSSPP adaptation

1. **Record PPSSPP-generated shader inventory.**  
   At `CompileV4XModule`, record `stage`, generated GLSL `code`, stable name/hash, `tag`, shader ID, and any required variant. Capture both vertex and fragment shaders, hardware versus software transform, CLUT/depal, shader blending, clear, presentation, `Draw2D`, framebuffer, output, and any other `CreateShaderModule` caller—not only `GPU/Vulkan4Xenon`.
2. **Generate source shader files** `.vert` / `.frag`, or already embedded SPIR-V `.spv` / `.inc` accepted by `build_shaders.py`. Do not link Dusklight `platforms/xenon/glsl_pack.c`; its shaders are Aurora GX programs, not PPSSPP shaders.
3. **Run Vulkan4Xenon `tools/build_shaders.py`, or Dusklight `build_glsl_pack`.**  
   Conditional form for recorded GLSL:
   ```sh
   python3 ext/vulkan4xenon/tools/build_shaders.py \
       --xost <xsdk>/xenos-toolchain \
       --output generated/ppsspp_v4x_shader_pack \
       recorded_shaders/*.vert recorded_shaders/*.frag
   ```
   Add `--optimize`, available in `build_shaders.py`, after correctness testing.  
   Dusklight's `build_glsl_pack.py` also emits `aurora_glsl_pack`, which PPSSPP does not need; a PPSSPP pack can retain only generated `v4x_shader_bundle` if PPSSPP keeps using runtime glslang.
4. **Link generated C source** containing `v4x_shader_bundle`. PPSSPP Xbox360 currently links no PPSSPP pack. `Xbox360/v4x_bringup_shaders.c` is only for `PPSSPPXbox360Bringup`, not `PPSSPPXbox360`. Vulkan4Xenon has a weak empty `v4x_shader_bundle`.
5. **Add shader-pack build flag**, e.g. `PPSSPP_V4X_SHADER_PACK`, add generated source to `PPSSPPXbox360` in `CMakeLists.txt`, and rebuild.
6. **Check exact SPIR-V match.** Precompiled Xenos containers are keyed by `spirv_hash` + `spirv_size_bytes` + `instanced`. Any generated shader difference, shader-ID difference, glslang version difference, generated source difference, optimization difference, or `instanced` variant is a cache miss. `instanced` variants may also be requested.
7. **Measure** `v4x_shader_counts()` `compiled` / `read`, Vulkan4Xenon shader-cache hits/misses, `numPipelinesCreated`, `V4X_PROFILE_SUBMIT`, GPU time, `V4XTIME`, rendering correctness, `V4X` cache version, available registers, xost refusal, Xenos register pressure.
8. **No shader rendering key change unless needed.** Packing shaders doesn't itself change PPSSPP shader source or rendering keys, so no PPSSPP shader `CACHE_VERSION` bump is inherently needed. But changing generated shader instructions/source, shader key bits, pipeline key fields, or V4X cache serialization requires checking repo cache-version rules; `V4X_CACHE_VERSION`, `V4X`, OpenGL, Vulkan, and PPSSPP cache requirements are not automatically interchangeable.

**Should it adapt?** Conditional **yes** if profiling shows runtime shader compilation, cold shader cache, `SUBMIT`, or GPU shader cost. Conditional **no** if shaders are already warm/cached, steady state is CPU `run`, or `numPipelinesCreated` is zero after warmup. Offline optimized shaders target GPU/pipeline cost, not interpreter cost.

## 5. Shader correctness limitations

Vulkan4Xenon's documented shader subset is narrower than full Vulkan. Current PPSSPP V4X explicitly sets `compat_.bitwiseOps=false`. Vulkan4Xenon documentation says no bitwise operations, data-dependent branches inside loops, 16 registers per pixel shader, weaker vertex lowering, etc. Current PPSSPP must keep generated shaders inside the actual `xost` subset; copying Dusklight shaders doesn't solve PPSSPP incompatibilities.

Verified PPSSPP inconsistency in `CreatePipelineImpl`, independent of Dusklight performance:

- `Vulkan4XenonPipelineState::logicOpEnable` and `logicOp` are passed in.
- `DrawEngineVulkan4Xenon::ConvertStateToVulkanKey` can set `logicOpEnable=true`, `logicOp`, blend replacements, `GPU_USE_LOGIC_OP`, etc.
- `CreatePipelineImpl`, however, hardcodes `VkPipelineColorBlendStateCreateInfo.logicOpEnable=VK_FALSE` and `logicOp=VK_LOGIC_OP_COPY`, with comment “The v4x layer refuses logic ops; never request them.”
- Whether PPSSPP can reach `logicOpEnable=true` depends on `GPU_USE_LOGIC_OP`, `pipelineState_.Convert`, caps, and shader blending; source matching does not prove runtime reachability.

Do not adapt Dusklight logic-op paths unless runtime checks show `GPU_USE_LOGIC_OP`, source mapping, and rendering correctness. Even Dusklight's `GX_BM_LOGIC` handling uses blend tricks for some logic ops, not blanket Vulkan logic-op support. This is correctness, not a measured speed issue.

## 6. Rendering-state and render-pass differences

### Dusklight render-pass machinery

Dusklight creates many explicit render-pass variants in `create_render_passes()` / `create_scene_passes()`, keyed by:

```text
multisampled
DepthStore
fromRead
Load color / Clear color
Load depth / Clear depth
DontCare / Load / Clear
Clear / DontCare output
UI
```

It exposes `scene_pass`, `color_pass`, `present_pass`, `ui_pass`. Vulkan4Xenon tracks `eDRAM`, `used_serial`, `drawn_back`, `clear_resolves`, `resolves_put_off`, `late_resolves`, `tiled_passes`, `tiled_dwords`, `tiled_waits`, `tiled_wait_ticks`, etc. It has `V4X_PROFILE_PASS_*`, `V4X_PROFILE_DRAWN_BACK`, `V4X_PROFILE_CLEAR_RESOLVE`, `V4X_PROFILE_END_RESOLVE`, `V4X_PROFILE_PASS_EVENTS`, `V4X_PROFILE_PASS_*` diagnostics.

### PPSSPP V4X render-pass setup

Current `V4XFramebuffer::CreateFramebuffer()` creates one render pass per framebuffer, sample count 1, color + optional depth/stencil, `LOAD` + `STORE`, `VK_ATTACHMENT_LOAD_OP_LOAD`, `VK_ATTACHMENT_LOAD_OP_DONT_CARE` stencil variants only for swapchain separate pass, explicit clears at render-target binding. `renderPass_` is used for pipelines. It is not the Dusklight matrix of scene render-pass variants. `CreatePipelineImpl` uses member `renderPass_`, not per-render-pass-variant pipelines. `BindFramebufferAsRenderTarget`, `Clear`, render-target changes, `PrepareCopyDisplayToOutput`, `CopyDisplayToOutput`, and `FramebufferManagerCommon` add output/framebuffer work.

**Should it adapt?** Conditional after `prep`, `copy`, `beginP`, `beginH`, `end`, `V4X_PROFILE_COMMANDS`, `V4X_PROFILE_PASS_*`, `V4X_EDRAM` measurements. Candidates from Dusklight:

- `Load` vs `Clear` vs `DontCare` color/depth;
- `DepthStore::Kept`, `DepthStore::Read`, `DepthStore::Dropped`;
- `fromRead`;
- `multisampled`;
- `resolves_put_off`, `late_resolves`, `clear_resolves`, `drawn_back`;
- render-pass cache variants;
- output-pass optimization.

Don't claim `DontCare` / `Dropped` are safe for PPSSPP; rendering correctness depends on what later reads color/depth/output. Requires hardware correctness tests.

## 7. Multisample antialiasing

### Dusklight

Dusklight `DUSK_XSDK_MSAA=4` by default. Vulkan4Xenon `pick_efb_samples()` accepts 1, 2, or 4 when hardware format checks pass; creates multisampled render-pass variants; pipelines accept sample count 1 or `efb_samples`; `D24_UNORM_S8_UINT` + `R8G8B8A8_UNORM`, 1280x720 color/depth; render-pass resolves produce single-sample output. Its docs say as fast at 4 as at 1/2 for tested Dusklight scene once tiled passes stopped waiting.

### PPSSPP V4X

PPSSPP passes `multiSampleLevel` into `PipelineManagerVulkan4Xenon::GetOrCreatePipeline`, but PipelineManager discards it. `multiSampleLevel` comment says “Single-sample only on v4x.” `InvalidateMSAAPipelines()` is no-op. `V4X` `CreatePipelineImpl`, `V4XTexture`, `V4XFramebuffer`, framebuffer render passes, swapchain, `CreateRenderPass`, and `CreateFramebuffer` use `VK_SAMPLE_COUNT_1_BIT`. `Xbox360` doesn't enable MSAA. PPSSPP `msaaLevel_` plumbing alone cannot enable it.

**Should it adapt?** Conditional test, not drop-in. Required:

```text
VkSampleCountFlagBits for framebuffer color + depth + render pass + pipeline + resolve target
VkAttachmentDescription.samples
VkPipelineMultisampleStateCreateInfo.rasterizationSamples
VkAttachmentReference resolve + output
render-pass resolve logic
multisampled render-pass cache keys
multiSampleLevel pipeline key
format checks
eDRAM size checks
PPSSPP msaaLevel_ source
rendering correctness
```

Given Xenos/eDRAM constraints and PPSSPP rendering semantics, measure only after `beginN` / GPU `end` profiling shows headroom or rendering artifacts justify correctness. Dusklight evidence doesn't prove PPSSPP speedup.

## 8. Texture mips, formats, and memory details

### Dusklight

Dusklight `make_texture()` supports `mipLevels`, `TextureUsage::Sampled`, `maxLod`, `linearMips`, anisotropy, filtering, mip filtering. It can produce BC1 for supported opaque CMPR, R8, RG8, R32, RGBA8, etc. `stage_upload`, image copy/upload, render-target copies, `image_written`, `eDRAM`, `render`/`conv`/`copy` paths, cached/preconverted textures, and texture-cache caps are explicitly implemented.

### PPSSPP V4X

V4X `CreateTexture` can create supported `vkFormat` single-layer 2D images; it doesn't require only RGBA8. But current PPSSPP `TextureCacheVulkan4Xenon::BuildTexture` uses tightly packed `R8G8B8A8_UNORM`. `mipLevels=1`, `generateMips=false`, `mipFilter`, sampler state, etc. are set; `TextureCacheVulkan4Xenon` sets `Draw::TextureDesc::mipLevels=1`. No PSP mip data is uploaded by `TextureCacheVulkan4Xenon::BuildTexture`. Sampler `mipFilter` doesn't create mips. `ToVkDataFormat`, `V4XTexelBytes`, and `CreateTexture` include some format support, but this PPSSPP cache path doesn't use it.

**Should it adapt?** Separate correctness + GPU-bandwidth test. First verify which PSP textures need mips, filtering correctness, rendering output, `GPU_USE_*`, texture format support, `V4X` `mip_tail`, `eDRAM`, memory pressure. Source supports investigation; current PPSSPP V4X gap doesn't prove slowdown. Don't copy Dusklight BC1 without PPSSPP source-format and output checks.

## 9. Build, CPU, and other Dusklight Xbox360 findings

### Verified Dusklight Xbox360 notes

- Built in WSL with XSDK; Xbox360 through `xsdk.cmake`.
- `RelWithDebInfo` recommended in Dusklight XSDK build instructions.
- `VULKAN4XENON_DIR` / `GLSLANG_XENON_DIR`.
- **Xenon has VMX128 but not POWER7 VSX.** `PNG_POWERPC_VSX=off`.
- `AURORA_DIAGNOSTICS` optional diagnostics.
- Dusklight itself says logs to disk cost; log level Info and per-line writes are expensive on Xbox360. It trims diagnostic logging.
- Dusklight places game threads and Aurora workers on separate hardware threads; not a simple PPSSPP mapping.
- Xbox 360 has shared 512 MB; Dusklight bounds frame pools, vertex cache, texture caches, memory pools. Current PPSSPP `V4XBuffer::EnsureUpBuffer` comments also cite 512 MB; PPSSPP `V4X` rendering + PSP RAM + shader caches + texture caches share memory.
- Dusklight `render_worker` uses a separate render thread.
- Dusklight has `V4X_PROFILE` periodic output, per-pass tracing, per-call `ACQUIRE`, `FENCE_WAIT`, `SUBMIT`, `PRESENT`, GPU time, `log_counts`, `log_waits`, `log_commands`, `log_gpu`.
- Dusklight shader pack says `--optimize` targets pixel shading.

### PPSSPP Xbox360

PPSSPP Xbox360 uses XDK `powerpc-xsdk-elf-g++`, not stock Windows PPSSPP. Current generated `build-xbox360` is WSL-oriented. PPSSPP toolchain verified `-mcpu=cell`, `-mno-altivec`, `-fno-pic`, reserved registers, `-ffunction-sections`, `-fdata-sections`. Existing generated `CXX_FLAGS` contains `-O3 -DNDEBUG`. No claim was verified about which `-mcpu` values XSDK supports or which instructions were actually emitted. No compiler test was run.

Potential compiler checks, only when builds are allowed:

```text
compiler-supported -mcpu target
actual generated PowerPC instructions
VMX128 vs compiler VMX vectorization
whether -mno-altivec blocks beneficial compiler vectorization
mcpu=cell vs Xenon-specific target if supported
RelWithDebInfo vs Release
section gc + code size vs memory pressure
```

Dusklight's VMX128 note does **not** prove PPSSPP `-mno-altivec` causes slowdown. Avoid guessing `-mcpu=xenon`. Measure. Compiler flags are lower priority until `V4X_PROFILE`, CPU `run`, and GPU time show where time is spent.

---

# Narrowed adaptation checklist

Ordering assumes current Iteration 1 logging baseline has already been measured. Dusklight findings are candidates, **not proof current PPSSPP is slow for these reasons**. Finish correctness blockers separately; don't mix with perf A/B.

## Fix-first correctness / incoherence already verified in PPSSPP

- [ ] PPC JIT `PPCJit.h/.cpp` matching `CompIR_*` `override` inconsistency; reconcile stale comments. Only blocks optional JIT testing; Xbox360 currently uses interpreter.
- [ ] Xbox360 `g_graphicsContext` null checks on `PSP_InitStart` / `PSP_IsInited` failure; current “continuing headless” isn't configured.
- [ ] `GPU_USE_SHADER_BLENDING` advertised while `pipelineState_.Convert(..., false)` disables framebuffer reads; `BindShaderBlendTex()` no-op; `BoundFramebufferTexture()` not wired. Implement or stop advertising.
- [ ] `V4XPushBuffer::Allocate` host growth vs `V4XBuffer::Write` silently rejects out-of-capacity; resize preserving data or reject/flush loudly.
- [ ] `vkAllocateDescriptorSets` failure silently skips draws; check `VkResult`, log, recover, or propagate.
- [ ] `CreatePipelineImpl` logic-op `state` passed but `logicOpEnable=VK_FALSE`, `logicOp=VK_LOGIC_OP_COPY`; verify reachability before changing.
- [ ] `cpuLitBuf` unimplemented path; `plan.hardwareScaling=false`; MSAA stubs; `BoundFramebufferTexture` stubs; other bring-up incompleteness.
- [ ] Hot-path logging contradicts disabled-logging comments; `sampleFrame_` currently `(f%60)==0 || f>=2000`, then per-draw logs every frame after 2000. Correct comments or gating.
- [ ] `SYSPROP_CAN_JIT=true`, Xbox360 “no JIT” comment, and actual `CPUCore::INTERPRETER` disagree; clarify whether PPC JIT works.
- [ ] Current `ext/vulkan4xenon` local `descriptor.c` / `queue.c` changes; inspect diffs before adapting upstream code. Don't overwrite or reset.

## Priority performance checklist

### P1 — Measure current bottleneck; don't adapt blindly

- [ ] Complete `XBOX360_ITERATION1_EXECUTION_PLAN.md`: quiet per-draw logs, baseline A/B, `V4XTIME`, rendering correctness.
- [ ] **Rebuild Vulkan4Xenon with `V4X_PROFILE=1`.**
- [ ] Capture periodic `V4X_PROFILE_*`, `log_gpu`, `log_waits`, `log_counts`, `log_commands`, `V4X_EDRAM` output.
- [ ] Capture PPSSPP `V4XTIME`: `run`, `prep`, `beginP`, `copy`, `end`, `beginH`, `beginN`.
- [ ] Split `beginN`: `vkWaitForFences` vs `vkAcquireNextImageKHR`; vblank/free-buffer vs GPU backpressure.
- [ ] Split `end`: `DISPATCH`, `PUSH`, `PIPELINE`, `CONSTANTS`, `RESOURCES`, `CHECKS`, `DRAWS`, `COMMANDS`, `SUBMIT`.
- [ ] Split `run`: MIPS, HLE/syscalls, display-list, `Flush`, textures, framebuffer.
- [ ] Record `V4X` `draws` / `commands`, `numVertsDrawn`, `numSoftTransformedDraws`, `numTexturesDecoded`, `numPipelinesCreated`, shader cache `compiled/read`, pipeline cache hits, draw merging.
- [ ] Record `V4X_PROFILE_UPLOAD_BYTES`, `V4X_PROFILE_BUFFER_BYTES`, `V4X_PROFILE_CALL_IDLE_WAIT`, `V4X_PROFILE_WAIT_DRAWS`, `V4X_PROFILE_WAIT_USED`.
- [ ] Record render-pass, clear/resolve, `drawn_back`, `clear_resolves`, `resolves_put_off`, `late_resolves`, `tiled_*` counts.

### P2 — Per-texture upload serialization (strong verified source difference)

- [ ] **Currently every `UploadTexture()` immediate copy ends in `vkQueueWaitIdle`.** Confirm with `V4X_PROFILE_CALL_IDLE_WAIT`, `numTexturesDecoded`, `V4X: buildtex`, rebuild rate, rendering.
- [ ] Replace per-upload full queue drains with queued copies.
- [ ] Retain staging memory/buffer + command buffer until completion; release deferredly. Reuse per-frame / persistent staging pool.
- [ ] Track `VkFence`, `VkResult`, submission order, `eDRAM`, `image_written`, `xsdk_gpu_invalidate`, render-pass `Load` / `Clear` / `DontCare`, later sampling order, output correctness.
- [ ] Use Dusklight `retire` / `run_retired`, pooled `stage_upload`, render-worker patterns only after verifying PPSSPP requirements.
- [ ] Test batching multiple texture uploads per frame.
- [ ] Test separate `V4XBuffer`, `V4XTexture`, `V4XFramebuffer`, staging, render-target memory pooling if memory pressure or allocation overhead is measured. Dusklight verified `allocate`, `free_allocation`, `MemoryPool`; copying it wholesale is not a patch.

### P3 — Offline optimized shader pack (Dusklight difference; conditional)

- [ ] First check `v4x_shader_counts`, shader cache `compiled/read`, `numPipelinesCreated`, `V4X_PROFILE_SUBMIT`, GPU time. Warm cache + no pipeline creation + CPU-bound `run` means skip.
- [ ] Record all PPSSPP V4X generated GLSL programs + stage + variants + rendering IDs + output + `Draw2D` + presentation + framebuffer + CLUT/depal + shader blending + clear + hardware/software transform.
- [ ] Generate `v4x_shader_bundle` with `build_shaders.py`, `--optimize`, exact `xost`, `glslang`, shader source, generated `SPIR-V`, `instanced` variants.
- [ ] Preserve exact PPSSPP generated shader source; don't reuse Dusklight GX shaders.
- [ ] Link generated C into `PPSSPPXbox360`; add CMake flag/source; `v4x_set_shader_cache`.
- [ ] Verify `spirv_hash`, `spirv_size_bytes`, `instanced`, `xsc-*`, shader register limits, Xenos container resources/literals/clip planes, shader correctness, output, cache versions.
- [ ] `aurora_glsl_pack` is Dusklight/Aurora-specific; PPSSPP needs it only if adopting Aurora-style `find_program`, which it doesn't use.
- [ ] `DUSK_XSDK_RECORD_GLSL` / `DUSK_XSDK_GLSL_PACK` are Dusklight switches, not current PPSSPP switches.
- [ ] Test GPU instruction cost + CPU `end`, rendering correctness, cold/warm caches, game-specific shader set.

### P4 — Reduce per-draw submission cost (condal on `V4X_PROFILE_*`)

- [ ] Reduce draws, commands, render-state changes, pipeline changes, shader/raster/vertex key churn.
- [ ] Batch/merge compatible draws; check PPSSPP `mergedDrawCount` equivalent / `DrawEngineCommon` results.
- [ ] Reuse persistent vertex/index caches; test Dusklight `VertexCache` pattern per `FrameSlotCount`.
- [ ] Test `AURORA_INDEX_PATTERN_VERTICES`-style prebuilt quad/strip/fan index patterns.
- [ ] Reduce per-draw `vkAllocateDescriptorSets`, `vkUpdateDescriptorSets`, descriptor rewrites, UBO `PushBaseBuffer` / `PushLightBuffer`, `V4XPushBuffer::Sync`, `memcpy`.
- [ ] Cache immutable pipeline descriptor data where safe.
- [ ] Conditional `PM4_LOAD_ALU_CONSTANT`, only after `V4X_PROFILE_CONSTANTS`, verifying no partial constant writes or hangs.
- [ ] Per-draw optimizations must preserve PSP state correctness, framebuffer reads, CLUT, shader blending, render targets, output.

### P5 — Two-frame / render-worker pipeline (conditional; not drop-in)

- [ ] Only if `beginN::vkWaitForFences` dominates and `end` / GPU / `run` have headroom.
- [ ] Start with **two slots**, matching Dusklight `FrameSlotCount=2`.
- [ ] Separate per-slot `VkCommandBuffer`, `VkFence`, `V4XPushBuffer`, shader UBO, descriptor pool, render-pass state; don't reset shared buffer/fence before previous slot retires.
- [ ] Move `vkQueueSubmit`, `vkQueuePresentKHR`, rendering, output preparation, `PSP_RunLoopFor` scheduling, or full render-worker only after basic two-slot V4X test.
- [ ] Verify `eDRAM`, render-pass `Load` / `Clear`, render-target reuse, swapchain acquisition, output, descriptor reset, shader dirty state, `V4XPushBuffer`, `ShaderManager` offsets, deferred `retire`, invalidation, shader cache, thread safety, real Xbox360 correctness + speed.
- [ ] Don't call current source’s deferred-reset comment proof multi-frame safety.

### P6 — Render-pass optimization (conditional)

- [ ] If `prep`, `copy`, `beginP`, `beginH`, `end`, `COMMANDS`, `RESOURCES`, `V4X_PROFILE_PASS_*`, `V4X_EDRAM` dominate:
- [ ] Evaluate `Load` / `Clear` / `DontCare`, color + depth `Clear` / `Load`, `DepthStore`, `fromRead`, `multisampled`, `render-pass` cache variants.
- [ ] Evaluate `resolves_put_off`, `late_resolves`, `clear_resolves`, `drawn_back`, `tiled_passes`, `tiled_waits`, `tiled_dwords`.
- [ ] Verify which later passes read color/depth/output before choosing `DontCare` / `Dropped`.
- [ ] Keep output `PrepareCopyDisplayToOutput`, `CopyDisplayToOutput`, `EndHostFrame`, `BeginHostFrame`, `BeginFrame` output scaling/stretch correctness.

### P7 — MSAA test (conditional; currently not implemented in PPSSPP V4X)

- [ ] Dusklight defaults 4 samples; current PPSSPP V4X hardcodes 1; `multiSampleLevel` ignored; `InvalidateMSAAPipelines` no-op; no Xbox360 `iMultiSampleLevel` forcing.
- [ ] Implement `VkSampleCountFlagBits` for image + depth + render-pass + pipeline + resolve + target; wire `multiSampleLevel`; add cache key; verify `Xenos` `eDRAM`; verify output correctness.
- [ ] Test 1 vs 2 vs 4 on real hardware if correctness permits. **Don't set an ignored PPSSPP `iMultiSampleLevel`.** Dusklight's result isn't automatic PPSSPP evidence.

### P8 — Mips / formats / memory (separate conditional)

- [ ] Current PPSSPP V4X `mipLevels=1`; current PPSSPP cache uses RGBA8; no generated/loaded mip chain. V4X itself has some format support. Evaluate PSP mipmapped textures, `mipFilter`, rendering correctness, bandwidth, fill rate, memory.
- [ ] Consider Dusklight-style mips / BC1 / R8 / RG8 / R32 / pooled conversion / preconverted caches only with source-format and rendering tests.
- [ ] Check Xbox360 512 MB shared memory; PPSSPP `iInternalResolution=1`, render targets, shader caches, `V4X` caches, `V4XBuffer`, `V4X_UBO_PUSH_SIZE`, `V4XPushBuffer`, texture cache size. Current PPSSPP `iInternalResolution=1` reduces rendering scale; don't change output scale without measurement.
- [ ] Use real Xbox360 hardware for performance; Xenia canary can check build/correctness/log output only.

---

# What should *not* be adapted blindly

- **Dusklight `platforms/xenon/glsl_pack.c`.** It contains Aurora/GX shaders, not PPSSPP shaders. Generate a PPSSPP-specific pack.
- **Dusklight `aurora_glsl_pack`.** PPSSPP currently supplies generated GLSL, not Aurora's `find_program`; only `v4x_shader_bundle` is relevant for runtime Xenos lookup.
- **Dusklight render passes.** Copy variant tables only after identifying render-pass churn; PPSSPP rendering semantic differs.
- **Dusklight render-worker class.** Needs per-slot resources and correctness analysis; not a one-line `FrameSlotCount=2`.
- **Dusklight memory pool.** Requires allocation alignment, `bufferImageGranularity`, `used_serial`, `retire`, `eDRAM`, lifetime handling; current checkout already has local V4X differences.
- **`vkQueueWaitIdle` removal.** Requires fence + staging retention + ordered queue + cache correctness. Can't just delete line.
- **`xsdk_gpu_invalidate(0, ALL_MEMORY_BYTES)`.** Can't narrow invalidation without verifying which CPU writes require GPU cache invalidation and which rendered images require `eDRAM` state changes.
- **MSAA flags.** Can't set `multiSampleLevel`; currently ignored.
- **Mipmaps / new formats.** Can't assume source PSP formats map; verify rendering output + `xost` + hardware.
- **`logicOp`.** Current PPSSPP V4X `CreatePipelineImpl` discards it; verify `GPU_USE_LOGIC_OP`.
- **`render_pass` / `render_target` tuning.** Without per-pass `V4X_PROFILE` data and correctness checks.
- **`V4X` cache replacement.** Dusklight caches don't automatically match PPSSPP `V4X_CACHE_VERSION`, PPSSPP shader `CACHE_VERSION`, generated source, pipeline key shape, `V4X`, OpenGL, Vulkan, or shader-cache checksum requirements.
- **Dusklight build flags.** `-mcpu=cell`, `-mno-altivec`, `RelWithDebInfo`, VMX128 notes, PNG VSX etc. need measurement; no unsupported `-mcpu=xenon`.
- **`V4X` upstream new readback** in cloned `command_buffer.c`. Unrelated to PPSSPP slowdown.
- **CPU JIT.** PPC JIT source inconsistency and actual `CPUCore::INTERPRETER`; test `CPUCore::IR_INTERPRETER` first after logging, PPC JIT only after source incoherence is resolved.
- **Frame skipping / multi-frame / rendering-scale / output-resolution changes.** Require separate correctness + perf tests; currently not part of measured Iteration 1.

---

# Recommended order for PPSSPP

1. **Current `XBOX360_ITERATION1_EXECUTION_PLAN.md`** logging A/B + `V4XTIME`.
2. `V4X_PROFILE=1` + per-stage / per-pass GPU + CPU replay profile.
3. If `run`: test `CPUCore::IR_INTERPRETER`, then PPC JIT only after fixing PPC source matching; profile MIPS + GPU `Flush` + software transform + texture work.
4. If `end`: use `V4X_PROFILE_*`; first address measured `DRAWS`, `RESOURCES`, `CONSTANTS`, `PIPELINE`, `COMMANDS`, `SUBMIT`.
5. If per-texture `vkQueueWaitIdle`: implement async upload + deferred release + staging reuse. This is source-verified serialization, but still must be measured.
6. If shader compile / GPU shader cost: test offline optimized `v4x_shader_bundle` generated specifically for PPSSPP.
7. If `beginN` + `end` + headroom: test two-frame per-slot rendering; don't start render-worker before basic two-slot V4X correctness.
8. If render-pass `eDRAM` / resolve costs: test Dusklight render-pass patterns only after correctness verification.
9. If GPU rendering bound + correctness permits: test MSAA 4; requires implementation, not config only.
10. Consider mips / formats / memory pools / compiler tuning only when profile identifies them.

**No rendering changes have been applied. No builds or tests were run.**
