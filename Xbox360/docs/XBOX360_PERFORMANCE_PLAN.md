# Xbox 360 slowdown investigation

## Status

- Read-only source inspection: complete.
- Findings and priorities narrowed to one testable iteration.
- No rendering or emulator source changes applied.
- No build, test, profiling, or Xbox 360 hardware run performed.
- No builds are authorized until explicitly requested.
- Preserve all existing working-tree changes; do not `git reset`, `git checkout`, or overwrite unrelated work.
- Only this plan file was created.

Relevant source inspected includes:

- `Xbox360/main.cpp`
- `Core/MIPS/MIPS.cpp`
- `Core/MIPS/MIPSTables.cpp`
- `Core/MIPS/JitCommon/JitCommon.cpp`
- `Core/MIPS/PPC/PPCJit.h`
- `Core/MIPS/PPC/PPCJit.cpp`
- `GPU/Vulkan4Xenon/DrawEngineVulkan4Xenon.cpp`
- `GPU/Vulkan4Xenon/TextureCacheVulkan4Xenon.cpp`
- `GPU/Vulkan4Xenon/ShaderManagerVulkan4Xenon.cpp`
- `GPU/Vulkan4Xenon/PipelineManagerVulkan4Xenon.cpp`
- `GPU/Vulkan4Xenon/GPU_Vulkan4Xenon.cpp`
- `GPU/Common/DrawEngineCommon.cpp`
- `GPU/Common/GPUStateUtils.cpp`
- `Common/GPU/Vulkan4Xenon/thin3d_v4x.cpp`
- `ext/vulkan4xenon/src/queue.c`
- `ext/vulkan4xenon/src/swapchain.c`
- `ext/vulkan4xenon/src/sync.c`
- `ext/vulkan4xenon/include/vulkan4xenon.h`
- `ext/vulkan4xenon/src/profile.h`

## What is known versus unmeasured

### Confirmed source configuration

`Xbox360/main.cpp` currently selects:

```cpp
coreParam.cpuCore = CPUCore::INTERPRETER;
coreParam.gpuCore = GPUCORE_VULKAN4XENON;
coreParam.renderScaleFactor = 1;
coreParam.renderWidth = 480;
coreParam.renderHeight = 272;
coreParam.pixelWidth = 1280;
coreParam.pixelHeight = 720;
coreParam.bUseVertexDecoderJit = false;
coreParam.fastForward = false;
```

Also:

```cpp
g_Config.bSoftwareRendering = false;
g_Config.bVertexDecoderJit = false;
g_Config.bFuncReplacements = true;
g_Config.iInternalResolution = 1;
```

Confirmed acceleration not currently selected on Xbox 360:

- No native MIPS JIT.
- No vertex-decoder JIT.
- No multi-frame pipeline in the Xbox 360 V4X frontend.
- No background pipeline compilation in `GPU_Vulkan4Xenon`; `IsLoadingShaderCache()` returns `false`.
- No rendering-scale upscaling; output is stretched to 1280x720.
- FIFO presentation.
- A PPC JIT backend exists in `Core/MIPS/PPC`, but Xbox 360 does not select it.

### Structural CPU costs

- MIPS instructions are interpreted.
- `MIPSInterpret_RunUntil()` has fast and slow interpreter loops, but both process instruction streams rather than native blocks.
- A `CPUCore::IR_INTERPRETER` path exists and has not been benchmarked on Xbox 360.
- `CPUCore::JIT` / `CPUCore::JIT_IR` can construct `PPCJit`, but currently cannot be tested until its source inconsistencies are resolved.
- PSP vertex decoding runs in C++.
- `DrawEngineVulkan4Xenon::Flush()` has hardware-transform and software-transform paths.
- Hardware transform is not available for every draw. Rejected cases include through mode, rectangles, line strips, flat shading, `SoftClipCull`, and other conditions in `DrawEngineVulkan4Xenon::Flush()` / `DrawEngineCommon::CanUseHardwareTransform()`.
- Software-transformed draws run `RunSoftwareTransform`, index/provoking-vertex fixes, expansion, CPU clipping/lighting work as applicable, and output uploads.
- `V4XPushBuffer::Sync()` uploads newly appended data per draw. Its earlier whole-buffer quadratic reupload appears fixed, but per-draw `memcpy` / `UpdateBuffer` remains.
- Per-draw descriptor-set allocation, five descriptor writes, UBO updates, binding, and Vulkan4Xenon replay remain.

### Structural texture costs

`TextureCacheVulkan4Xenon::BuildTexture()`:

- Runs `PrepareBuildTexture`.
- Applies `TexDecodeFlags::EXPAND32`.
- Calls `DecodeTextureLevel`.
- Produces tightly packed `R8G8B8A8_UNORM`.
- Sets `plan.hardwareScaling = false`.
- Sets `plan.slowScaler = true`.
- Creates one mip level; `mipLevels=1`, `generateMips=false`, only level 0.
- Texture-cache hits do not pay decode cost; rebuilds are the concern.
- `iTexScalingLevel` is separate from `iInternalResolution`; repo default is 1, but runtime value still needs checking on hardware.

### GPU / presentation details

`DrawEngineVulkan4Xenon::Flush()` records draws into a command buffer. Vulkan4Xenon `vkQueueSubmit`, not PPSSPP itself, translates/replays recorded commands into Xenos submissions.

`Common/GPU/Vulkan4Xenon/thin3d_v4x.cpp::EndFrame()`:

1. Ends render pass.
2. Ends command buffer.
3. Calls `vkQueueSubmit`.
4. Calls `vkQueuePresentKHR`.

`vkQueueSubmit` in `ext/vulkan4xenon/src/queue.c` verified to:

- Execute `sync`.
- Call `xsdk_gpu_invalidate(0, ALL_MEMORY_BYTES)`.
- Replay commands in order.
- Resolve unresolved render-pass output.
- Kick the GPU ring with `xsdk_gpu_fence`.
- Attach `fence_`.

Thus `end` is **not merely “record commands” or “wait for GPU rendering.”** It can include substantial synchronous CPU work. It need not itself mean GPU completion.

`BeginFrame(next)`, called `beginN` in `Xbox360/main.cpp`, verified to include:

- `vkWaitForFences(device_, 1, &fence_, VK_TRUE, UINT64_MAX)`.
- `vkResetFences`.
- `vkAcquireNextImageKHR(..., UINT64_MAX, ..., ..., &curImageIndex_)`.
- `vkResetCommandBuffer`.
- `vkBeginCommandBuffer`.

On Vulkan4Xenon, `vkAcquireNextImageKHR` waits on the CPU for a swapchain buffer to leave the screen. `vkWaitForFences` waits for previously submitted GPU work. `vkAcquireNextImageKHR` may be waiting for GPU completion, a free buffer, or normal FIFO vblank; source inspection alone cannot distinguish these.

Presentation uses FIFO. If rendering, emulation, replay, and GPU work all fit in 1/60 s, FIFO can cap output at refresh rate. If not, `beginN` remains backpressure.

### Existing measurements are not conclusive

A pre-existing local Xenia diagnostic log contains `V4XTIME`, but it is not a fresh hardware benchmark and cannot establish Xbox 360 performance. Bundled Vulkan4Xenon instructions say Xenia canary runs are for crash/smoke checks, **not performance numbers**.

Steady Xenia samples in that log show `run` + `beginN` as the largest printed fields, with `end`, `copy`, `prep`, `beginP`, `beginH` smaller. This selects fields to investigate; it does not prove root cause. `run` itself is not purely MIPS time.

### No verified root cause yet

No measurement currently proves whether the Xbox 360 is primarily:

- MIPS-interpreter bound;
- CPU vertex/transform bound;
- texture-decode bound;
- display-list bound;
- per-draw submission/replay bound;
- render-pass / framebuffer bound;
- GPU-render bound;
- `vkWaitForFences` bound;
- swapchain-vblank bound;
- shader-compilation bound;
- memory-pressure bound;
- or logging bound.

---

## Verified correctness / incoherence issues to fix first or park separately

Do not combine these with a logging-only performance A/B test unless rendering correctness or draw counts are affected.

### High priority verified issues

1. **PPC JIT does not match its class declaration**
   - `Core/MIPS/PPC/PPCJit.cpp` defines but `Core/MIPS/PPC/PPCJit.h` does not declare `override`s for:
     - `CompIR_Basic`
     - `CompIR_Arith`
     - `CompIR_Logic`
     - `CompIR_Assign`
     - `CompIR_Shift`
     - `CompIR_Compare`
     - `CompIR_Load`
     - `CompIR_Store`
     - `CompIR_Exit`
     - `CompIR_ExitIf`
   - Base pure virtuals exist in `Core/MIPS/IR/IRNativeCommon.h`.
   - `PPCJit.h` comments saying every `CompIR_*` falls back to `CompIR_Generic` contradict `PPCJit.cpp`.
   - Constructor `jo.enableBlocklink = true` contradicts comments saying block linking is disabled.
   - **Fix:** add matching `override;` declarations and wire in implementations, or remove orphaned implementations; reconcile comments. Compile and test before benchmarking PPC JIT.
   - This blocks optional PPC JIT testing; it does not explain current slowness because PPC JIT is not selected.

2. **Xbox360 boot-failure null dereference**
   - `g_graphicsContext` may be `nullptr` after `InitFromRenderThread()` fails.
   - `PSP_InitStart()` failure calls `g_graphicsContext->Shutdown()` unconditionally.
   - `PSP_IsInited()` failure also calls `g_graphicsContext->Shutdown()` unconditionally.
   - The `PSP_InitStart` failure path does not call `PSP_Shutdown`.
   - **Fix:** null-guard shutdown/delete; explicitly select `GPUCORE_NULL` / headless, `GPUCORE_SOFTWARE`, or `GPUCORE_VULKAN4XENON`, or treat graphics failure as fatal.
   - Current message “continuing headless” is not backed by `coreParam.headLess=true` or `GPUCORE_NULL`.

3. **Shader blending advertised but framebuffer read disabled**
   - `GPUCommonHW::CheckGPUFeatures()` can set `GPU_USE_SHADER_BLENDING`.
   - `DrawEngineVulkan4Xenon::ConvertStateToVulkanKey()` calls `pipelineState_.Convert(..., false)`.
   - `pipelineState_.Convert(bool shaderBitOpsSupported, bool fbReadAllowed)` disables framebuffer reads when `fbReadAllowed` is false.
   - `DrawEngineVulkan4Xenon::BindShaderBlendTex()` is a no-op bring-up stub.
   - `TextureCacheVulkan4Xenon::BoundFramebufferTexture()` says framebuffer-read textures are not wired up.
   - Desktop Vulkan passes `gstate_c.Use(GPU_USE_SHADER_BLENDING)` and implements `BindShaderBlendTex`.
   - **Fix:** implement framebuffer-read copy + secondary binding + `fbReadAllowed`, or clear `GPU_USE_SHADER_BLENDING`.
   - Correctness is verified; speed impact is not.

4. **`V4XPushBuffer` host growth does not grow GPU storage**
   - `V4XPushBuffer::Allocate()` can resize `host_`.
   - `buf_` retains original capacity.
   - `V4XBuffer::Write()` silently returns if `offset + size > size_`.
   - Source comment explicitly says `buf_` is not recreated.
   - **Fix:** recreate `buf_`, preserve existing contents, and resize; or explicitly reject/flush overflow. At minimum log/reject instead of silently dropping.
   - A bigger `host_.size()` check alone is insufficient.

5. **Descriptor-set allocation failure silently omits draws**
   - Hardware and software paths draw only inside `if (vkAllocateDescriptorSets(...) == VK_SUCCESS)`.
   - No `else`, error log, fallback, or `ResetAfterSkippedDraw()` on allocation failure.
   - `lastDs_` can retain an earlier descriptor set, but no draw is emitted on allocation failure.
   - **Fix:** check `VkResult`, log, choose explicit recovery, or propagate failure.

6. **Logging/comment mismatch**
   - `Xbox360/main.cpp` says per-frame logging was disabled.
   - `Xbox360Vulkan4XenonContext::EndFrame` says per-frame logging disabled.
   - Actual logging remains active.
   - `DrawEngineVulkan4Xenon::sampleFrame_` currently enables `V4XDRAW` / `V4XSKIPSW` every 60th frame and every frame after frame 2000.
   - `V4XTIME` prints every 300 frames.
   - Xbox360 `frame` logs print every 60 frames and early frames.
   - Per-texture logs and pipeline-creation logs remain.
   - `xsdk_log_set_dbgprint(false)` does not suppress `xsdk_log_write`.
   - Source itself says per-draw logging on Xenia adds slowdown.

7. **JIT capability contradictions**
   - `Xbox360/main.cpp` comment says no JIT.
   - `coreParam.cpuCore` forces interpreter.
   - `SYSPROP_CAN_JIT` returns `true`.
   - Actual `GPU/CMakeLists.txt` has Xbox360 Vulkan4Xenon GPU backend; actual CPU selection is separate.
   - Reconcile meaning of `SYSPROP_CAN_JIT`, `CPUCore`, comments, and verified PPC JIT status.

8. **Unimplemented draw paths**
   - `DrawEngineVulkan4Xenon::Flush()` `cpuClip.cpuLit` can set `cpuLitBuf=VK_NULL_HANDLE`; comment says zero stream not implemented.
   - `DrawEngineVulkan4Xenon::BindShaderBlendTex()` no-op.
   - `TextureCacheVulkan4Xenon::BoundFramebufferTexture()` no-op-style return of `nullptr`.
   - `plan.hardwareScaling=false`.
   - Other explicitly marked bring-up stubs exist.
   - Park for correctness; don’t assume these are slowdowns.

### Minor stale comments / inactive diagnostics

- `V4XDrawStep()` body is empty, but comment says only first few draws are logged.
- `DrawEngineVulkan4Xenon::forceIndexed` reads `verySlowShaderCompiler`, then discards it; no forced indexed drawing.
- `Xbox360::CheckArenaReport` returns without scanning; scan code after return is unreachable.
- `Xbox360::CheckMallocArena` returns `CheckArenaReport`, which returns 0.
- `Xbox360::PSPPCheckArena` calls inactive checks.
- `__wrap_malloc`, `__wrap_free`, `__wrap_calloc`, `__wrap_realloc` are defined, but no `--wrap` linker option was found in repo source or checked local generated link line.
- `Xbox360` comment claims allocator `--wrap`, apparently stale.
- `CheckArenaReport`, `CheckMallocArena`, `__wrap_*`, `PSPPCheckArena` diagnostic scaffolding is not evidence of active slowdown.
- `V4XPushBuffer::Sync()` source comment says upload only not-yet-synced tail; that part is true.
- Previously disabled diagnostics include per-allocation arena checks, per-frame arena checks, per-iteration `PSP_RunLoopFor` logging, per-frame present logging, `DumpSourceBmp`, and `vkQueueWaitIdle` readback in periodic frame capture.

---

# Execution plan

## Iteration 1 — isolate hot-path logging

**Goal:** measure whether per-draw and per-texture diagnostic logging materially reduces Xbox 360 speed.

**Only change rendering logging. Do not combine with CPU-core, rendering, shader, correctness, or build-flag changes.**

### 1A. Smallest possible temporary test patch

**File:** `GPU/Vulkan4Xenon/DrawEngineVulkan4Xenon.cpp`

Find current `BeginFrame()`:

```cpp
void DrawEngineVulkan4Xenon::BeginFrame() {
    DrawEngineCommon::BeginFrame();
    ++frameCount_;
    sampleFrame_ = (frameCount_ % 60) == 0 || frameCount_ >= 2000;
```

Actual PPSSPP indentation uses tabs. Replace only this assignment:

```diff
-	sampleFrame_ = (frameCount_ % 60) == 0 || frameCount_ >= 2000;
+	sampleFrame_ = false;
```

No other source change is required for test B.

Effect:

- No `V4XDRAW`.
- No `V4XSKIPSW`.
- No `LogDrawSample`.
- No per-draw `LogDrawSample` bounding scan.
- Rendering remains unchanged.
- `frameCount_` still increments.
- `V4XTIME`, `buildtex`, `clutbind`, pipeline logs, and errors remain.
- No shader key, render-state key, pipeline key, cache version, serialized state, HLE, CPU, audio, or build-system change.

### 1B. Permanent version

Instead of hardcoding `false`, add at the top of `DrawEngineVulkan4Xenon.cpp`:

```cpp
#ifndef V4X_VERBOSE_DRAW_LOGS
#define V4X_VERBOSE_DRAW_LOGS 0
#endif
```

Then:

```cpp
sampleFrame_ = V4X_VERBOSE_DRAW_LOGS != 0 &&
    ((frameCount_ % 60) == 0 || frameCount_ >= 2000);
```

Build normal tests with `V4X_VERBOSE_DRAW_LOGS=0`.  
Restore diagnostics with `V4X_VERBOSE_DRAW_LOGS=1`, or revert to original expression.

### Optional follow-up only if 1A/1B helps

Add separate `V4X_VERBOSE_TEXTURE_LOGS`, default `0`, and wrap **only diagnostic `xsdk_log_write` calls**.

In `GPU/Vulkan4Xenon/TextureCacheVulkan4Xenon.cpp`:

- `BindAsClutTexture()` diagnostic log around `V4X clutbind`, lines approximately 143-144.
- `BuildTexture()` diagnostic log around `V4X buildtex`, lines approximately 178-179.

Preserve:

```cpp
drawEngine_->SetDepalTexture(clutTexture, smooth);
```

and all texture decode, upload, release, creation, and `SetDepalTexture` work.  
Preserve `CreateSamplerState failed`, `CreateTexture failed`, and other error logs.

Do not add another log filter if Iteration 1A shows no improvement.

## 2. Build instructions for when builds are explicitly allowed

1. Confirm current branch; do not write code on `master`.
2. Check existing modifications.
3. Apply only the Iteration 1 patch.
4. Rebuild only `PPSSPPXbox360`, not `PPSSPPXbox360Bringup`.
5. Use existing `build-xbox360`, or your normal XDK Xbox 360 build environment.
6. Generic conditional command; **not executed**:

```sh
cmake --build build-xbox360 --target PPSSPPXbox360
```

On this checkout, generated Xbox360 linking uses the XSDK `powerpc-xsdk-elf-g++` toolchain, potentially inside WSL; use the environment used for `build-xbox360`, not an arbitrary native Windows PPSSPP build. `docs/building.md` does not replace Xbox360-specific XDK instructions.

## 3. A/B measurement

### Conditions

Keep identical:

- real Xbox 360 hardware for performance claims;
- game and exact scene;
- controller inputs;
- rendering settings;
- PSP rendering scale;
- output resolution;
- audio settings;
- shader cache;
- Vulkan4Xenon shader cache;
- pipeline cache;
- texture cache;
- FIFO presentation;
- warmup duration.

Xenia canary can verify build/startup/render correctness and log disappearance; it cannot validate performance.

### Runs

**Run A — baseline**  
Original `sampleFrame_` expression, currently plus logging.

**Run B — test**  
Only `sampleFrame_=false`, or `V4X_VERBOSE_DRAW_LOGS=0` in permanent form.

**Run C — instrumented quiet**  
Run B + `V4XTIME`; no per-draw/per-texture verbose logs.  
Keep `V4XTIME` for measurement.  
Do not infer final speed from a run whose output scene differs.

### `V4XTIME` format

```text
V4XTIME f=N run=... prep=... beginP=... copy=... end=... beginH=... beginN=... ms/frame
```

- `f`: rendered frame number.
- `run`: `PSP_RunLoopFor`.
- `prep`: `PrepareCopyDisplayToOutput` + `EndHostFrame`.
- `beginP`: `g_graphicsContext->BeginFrame()` for output/swapchain.
- `copy`: `CopyDisplayToOutput`.
- `end`: `g_graphicsContext->EndFrame()`, including `vkQueueSubmit` replay + `vkQueuePresentKHR`.
- `beginH`: `gpu->BeginHostFrame`.
- `beginN`: `g_graphicsContext->BeginFrame()` for next frame, including `vkWaitForFences`, `vkAcquireNextImageKHR`, reset, begin.
- Each value: accumulated **milliseconds per rendered frame** over 300-frame intervals.
- Discard early/loading intervals and first shader/pipeline/texture creation unless testing cold start.
- Compare multiple steady-state intervals, not frame number `f`, because speed changes frame numbering.
- `V4XTIME` does not print a total; optionally sum printed sections.
- Approx `total_ms_per_frame = run + prep + beginP + copy + end + beginH + beginN`.
- Approx `FPS = 1000 / total_ms_per_frame`, but use external FPS too.
- `run` includes more than MIPS; `end` includes more than GPU completion; `beginN` combines multiple waits.

## 4. Result routing

### Logging test result

If Run B is faster and rendering is unchanged, per-draw/per-texture logging contributes.  
Apply permanent `V4X_VERBOSE_DRAW_LOGS`, then test `V4X_VERBOSE_TEXTURE_LOGS` separately.  
Keep `V4XTIME` for benchmarking; it is not per-draw logging.

If Run B is unchanged, revert test B.  
Choose **one** remaining dominant field.

| Highest field | Exact next investigation |
|---|---|
| `run` | Split `PSP_RunLoopFor` into MIPS, HLE/syscalls, display-list processing, GPU `Flush`, textures, framebuffer work. |
| `end` | Build Vulkan4Xenon `V4X_PROFILE=1`; inspect `DISPATCH`, `PIPELINE`, `CONSTANTS`, `RESOURCES`, `CHECKS`, `DRAWS`, `COMMANDS`, `SUBMIT`. |
| `beginN` | Split `vkWaitForFences`, `vkAcquireNextImageKHR`, reset, begin; distinguish GPU backpressure from vblank/free-buffer. |
| `copy` | Profile `CopyDisplayToOutput`. |
| `prep` | Profile `PrepareCopyDisplayToOutput`, `EndHostFrame`, framebuffer reads/resolves, render-pass transitions. |
| `beginP` | Profile output render-pass setup. |
| `beginH` | Profile `BeginHostFrame`, dirty state, framebuffer setup, shader invalidation. |

### If `run` dominates

**Single first CPU test**, only after logging is settled:

```diff
-	coreParam.cpuCore = CPUCore::INTERPRETER;  // no JIT on Xbox360
+	coreParam.cpuCore = CPUCore::IR_INTERPRETER;
```

Leave all other variables unchanged.  
Benchmark `CPUCore::INTERPRETER` vs `CPUCore::IR_INTERPRETER`.  
Test `CPUCore::JIT` / `CPUCore::JIT_IR` only after fixing PPC JIT matching; test separately.  
If `run` remains high after core test, profile instruction mix, VFPU, memory accesses, HLE, vertex decoding, software transform, texture rebuilds, clipping, rendering commands generated per frame.

Renderer counters to collect:

```text
V4XDRAW HW/SW
numSoftTransformedDraws
numVertsDrawn
numTexturesDecoded
numPipelinesCreated
draws/frame
vertices/frame
decoded_verts/frame
texture cache hits vs rebuilds
render passes / render targets
framebuffer reads / resolves
pipeline key changes
shader IDs
V4X shader compiled/read counts
memory use
```

### If `end` dominates

Profile `V4X_PROFILE_SUBMIT` first.  
Candidate checks:

- per-draw pipeline state differences;
- per-draw constants;
- per-draw resources;
- texture rebinds;
- vertex/index stream updates;
- render-pass count;
- clear/resolve count;
- full-memory `xsdk_gpu_invalidate(0, ALL_MEMORY_BYTES)` per submit;
- `V4X_PROFILE_DRAWS` vs `V4X_PROFILE_COMMANDS`.

If `V4X_PROFILE_SUBMIT` dominates, test narrowing invalidation to actual touched ranges.  
**Do not remove GPU cache invalidation or cache flushes blindly; correctness must remain intact.**

### If `beginN` dominates

Separate `vkWaitForFences` from `vkAcquireNextImageKHR`.  
If `vkWaitForFences` dominates, previous GPU work exceeds frame budget; reduce rendering work based on `end` breakdown.  
If `vkAcquireNextImageKHR` waits for vblank while all other work fits, `beginN` reflects FIFO pacing.  
If `vkAcquireNextImageKHR` waits for a free buffer because GPU work is slow, reduce GPU submission/rendering work.  
Do not claim a vblank cap means a rendering bottleneck.  
Only consider additional frames in flight after proving current one-frame serialization is limiting and correctness can be preserved.

### If output-preparation fields dominate

Profile render-pass breaks, framebuffer copies, `Draw2D`, output scaling, `PrepareCopyDisplayToOutput`, `CopyDisplayToOutput`, `EndHostFrame`, `BeginHostFrame`, clear/load/store actions, render-pass invalidation, target selection, and output format conversion.  
Do not jump directly to CPU JIT.

## 5. Required validation

- Rendered output unchanged.
- Draws still occur; reduced logging is not reduced rendering.
- Textures still upload and update.
- CLUT / palette rendering still works.
- Dynamic textures still rebuild.
- Render targets and framebuffer effects still work.
- Output copy / stretch still works.
- Shader and pipeline caches still hit when conditions match.
- Pipeline creation still works on cache misses.
- No shader source changed.
- No shader cache key changed.
- No render-state key changed.
- No pipeline key changed.
- No `CACHE_VERSION` bump required for logging-only changes.
- No HLE table / `Register_*` changes.
- No serialized/savestate changes.
- No build file changes for Iteration 1.
- Error logging remains visible.
- `V4XTIME` remains available in instrumented runs.
- Regression test `PPSSPPXbox360`, not just `PPSSPPXbox360Bringup`.
- Run relevant unit/render regressions when builds are allowed.
- Confirm no `git diff --stat` whole-file rewrites; preserve existing line endings.
- Revert logging test if it doesn’t improve speed.

## 6. Explicitly deferred

Do not start these while isolating Iteration 1:

- PPC JIT completion / acceleration
- `CPUCore::JIT`, unless separately testing after PPC JIT correctness
- `CPUCore::JIT_IR`, unless separately testing after PPC JIT correctness
- PPC compiler flag changes
- `-mcpu=cell` replacement
- `-mno-altivec` changes
- optimized vs unoptimized rebuilding, unless baseline itself is uncertain
- `GPUCORE_SOFTWARE` / `GPUCORE_NULL`, unless a CPU-only isolation run is requested
- frame skipping
- fast forward
- multi-frame rendering
- rendering-scale changes
- output-resolution changes
- `iTexScalingLevel` changes
- `g_Config.bHardwareTransform` changes, except as the next single-variable renderer test after logging
- `GPU_USE_SHADER_BLENDING` changes until correctness issue is resolved
- `xsdk_gpu_invalidate` narrowing until `V4X_PROFILE_SUBMIT` says it matters
- shader-key redesign
- pipeline-cache redesign
- texture-format changes
- mipmap generation
- hardware scaling
- render-pass redesign
- `V4XPushBuffer` resizing
- `V4XPushBuffer` overflow correctness
- silent `vkAllocateDescriptorSets` failure
- `cpuLitBuf` completion
- `BoundFramebufferTexture` completion
- framebuffer-read blending completion
- Xbox360 boot-failure cleanup, unless testing failure paths
- `SYSPROP_CAN_JIT` reconciliation
- stale comment cleanup
- memory optimization
- audio profiling
- controller-polling optimization
- `FindIso` scan optimization; boot-time only

## Recommended next message

When ready, say **`apply Iteration 1`**.  
Say **`apply Iteration 1 and build`** only if builds are explicitly allowed.  
Otherwise this plan remains on disk with no rendering changes and no build/test claims.
