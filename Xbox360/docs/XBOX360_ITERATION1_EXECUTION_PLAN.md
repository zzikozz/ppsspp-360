# Xbox 360 — Iteration 1 full execution plan

## Direct answer

The broader `XBOX360_PERFORMANCE_PLAN.md` is **not a claim that all slowdowns are known or that execution is guaranteed to improve speed**. It is a source-based roadmap. No Xbox 360 build, rendering test, or hardware profile was run, and no original slowdown has been conclusively identified.

**What can be narrowed to a fully explicit, low-risk test:** one-line disabling of `DrawEngineVulkan4Xenon::sampleFrame_`. The source inspection verifies that this disables diagnostic logging only, not rendering.

### Honest difficulty assessment

- **Code-change difficulty: low.** One existing boolean assignment changes; no API, header, shader, pipeline, build-system, rendering, or CPU changes. No new includes. No other call sites need adjustment.
- **Build difficulty: environment-dependent.** Rebuild requires the original Xbox 360 XDK / Vulkan4Xenon / XSDK environment. This checkout’s `build-xbox360` was configured inside WSL for `powerpc-xsdk-elf-g++`, with `XSDK_ROOT=/home/zakar/xsdk`, `XSDK_TOOLCHAIN=/home/zakar/xsdk-gcc`, repo at `/mnt/c/Users/zakar/Desktop/ppsspp-xsdk`, and Unix Makefiles. A stock native Windows PPSSPP build is not a substitute. No Xbox360-specific build command was found in `docs/building.md`.
- **Validation difficulty: moderate.** Rebuilding is insufficient. Reliable comparison needs two otherwise identical runs and `V4XTIME`. Determining whether the Xbox 360 is actually faster requires real hardware; Xenia canary can check build/render correctness and log removal but cannot prove performance.
- **Outcome certainty: unknown.** This test can establish whether per-draw diagnostic logging contributes measurable slowdown. It cannot establish that logging is the dominant bottleneck without measurement, and it cannot prove overall Xbox 360 speedup.

**No builds are authorized until explicitly requested.**

---

## 1. Scope

### Change exactly one rendering source line

**File:** `GPU/Vulkan4Xenon/DrawEngineVulkan4Xenon.cpp`

**Function:** `DrawEngineVulkan4Xenon::BeginFrame()`

**Current source, approximately line 280:**

```cpp
void DrawEngineVulkan4Xenon::BeginFrame() {
	DrawEngineCommon::BeginFrame();
	++frameCount_;
	sampleFrame_ = (frameCount_ % 60) == 0 || frameCount_ >= 2000;
```

**Replace only this assignment:**

```diff
-	sampleFrame_ = (frameCount_ % 60) == 0 || frameCount_ >= 2000;
+	sampleFrame_ = false;
```

### Exact `edit` operation

Use the repository `edit` tool, **not a shell heredoc or whole-file rewrite**.

```json
{
  "path": "GPU/Vulkan4Xenon/DrawEngineVulkan4Xenon.cpp",
  "oldString": "\tsampleFrame_ = (frameCount_ % 60) == 0 || frameCount_ >= 2000;",
  "newString": "\tsampleFrame_ = false;"
}
```

Matching checks performed read-only:

- `oldString`, including one leading tab, occurs **exactly once** in the file.
- `oldString` and `newString` differ.
- No trailing whitespace is added.
- `sampleFrame_` is `bool`.
- `sampleFrame_` has no rendering-side reads; only diagnostic logging uses it.
- `frameCount_` still increments.
- File line endings in this checkout are **pure CRLF**. `edit` preserves them; no manual conversion.
- No build has been run.

### Expected `git diff` for rendering source

```diff
diff --git a/GPU/Vulkan4Xenon/DrawEngineVulkan4Xenon.cpp b/GPU/Vulkan4Xenon/DrawEngineVulkan4Xenon.cpp
--- a/GPU/Vulkan4Xenon/DrawEngineVulkan4Xenon.cpp
+++ b/GPU/Vulkan4Xenon/DrawEngineVulkan4Xenon.cpp
@@ -277,7 +277,7 @@
 void DrawEngineVulkan4Xenon::BeginFrame() {
 	DrawEngineCommon::BeginFrame();
 	++frameCount_;
-	sampleFrame_ = (frameCount_ % 60) == 0 || frameCount_ >= 2000;
+	sampleFrame_ = false;
 	// Descriptor sets are allocated per draw and consumed by this frame's single
 	// submission. They may only be reset after the previous submission completed,
 	// which the fence wait in the thin3d BeginFrame (called after this) guarantees
```

Only the shown source-line replacement is part of test B. The repository-wide `XBOX360_PERFORMANCE_PLAN.md` / this plan file are documentation only.

### Files not to change

Do not modify:

- `DrawEngineVulkan4Xenon.h`
- `Xbox360/main.cpp`
- `TextureCacheVulkan4Xenon.cpp`
- `PipelineManagerVulkan4Xenon.cpp`
- `ShaderManagerVulkan4Xenon.cpp`
- `thin3d_v4x.cpp`
- shader source
- shader IDs or rendering keys
- pipeline keys
- cache versions
- rendering state
- CPU core
- build files
- `V4XTIME`
- `V4XDrawStep`

---

## 2. Exactly what becomes disabled

### `V4XDRAW`

`DrawEngineVulkan4Xenon::LogDrawSample()` is called once per hardware-transform draw and once per emitted software-transform draw.

Current structure:

```cpp
void DrawEngineVulkan4Xenon::LogDrawSample(...) {
	if (!sampleFrame_)
		return;
	// diagnostic formatting...
	// xsdk_log_write("V4XDRAW ...");
}
```

With `sampleFrame_=false`, `LogDrawSample()` returns before:

- formatting output;
- scanning `vertCountForBounds`;
- computing `minX`, `minY`, `maxX`, `maxY`;
- reading diagnostic rendering state;
- calling `xsdk_log_write`.

The calls to `LogDrawSample()` in `Flush()` remain, but return immediately.  
Call-site arguments are still evaluated; the current call-site expressions have no rendering side effects.  
Rendering before and after those calls is unchanged.

### `V4XSKIPSW`

In the software-transform path, current output is guarded by:

```cpp
if (sampleFrame_ && action != SW_DRAW_INDEXED && action != SW_CLEAR) {
	xsdk_log_write("V4XSKIPSW ...");
}
```

With `sampleFrame_=false`, this diagnostic output and its argument evaluation are skipped.  
The software transform still runs.  
`SW_DRAW_INDEXED`, `SW_CLEAR`, and every other `SoftwareTransformAction` still execute according to `action`, unchanged.

### What remains enabled in test B

- `V4XTIME`, emitted by `Xbox360/main.cpp` every 300 rendered frames.
- Xbox360 `frame` output every 60 frames and early frames.
- `V4X: buildtex`, emitted per `TextureCacheVulkan4Xenon::BuildTexture()`.
- `V4X: clutbind`, emitted per `BindAsClutTexture()`.
- Pipeline-creation output, including `V4X: pipekey` where emitted.
- Vulkan4Xenon shader-cache diagnostics.
- Error output such as `CreateSamplerState failed`, `CreateTexture failed`, `CreateInputLayout failed`, `CreateGraphicsPipeline failed`.
- `V4XSKIPSW` itself is diagnostic output, not an error channel.
- Rendering, texture upload, CLUT upload, pipeline creation, shader creation, framebuffer output, GPU replay, and presentation.

Note `xsdk_log_set_dbgprint(false)` in `Xbox360/main.cpp` only disables DbgPrint mirroring. It does not suppress `xsdk_log_write`.

---

## 3. Verified rendering invariants

Before editing, current source was inspected. After editing, check these invariants.

### `sampleFrame_` occurrences

Only these three rendering-related occurrences exist in `DrawEngineVulkan4Xenon.cpp`:

1. Assignment in `BeginFrame()`.
2. Guard for `V4XSKIPSW`.
3. Guard in `LogDrawSample()`, which contains `V4XDRAW`.

`LogDrawSample()` has two call sites:

1. Hardware-transform `Flush()`.
2. Software-transform `Flush()`.

No occurrence controls pipeline creation, shader creation, descriptor creation, texture upload, vertex decode, software transform, output copy, clear, render-pass state, or `frameCount_`.

### No framework side effects

Setting `sampleFrame_=false` must not change:

- PSP instructions executed.
- GPU display-list processing.
- `numVertsDrawn`.
- `numSoftTransformedDraws`.
- `numTexturesDecoded`.
- `numPipelinesCreated`.
- `pipelineKey_`.
- `pipelineState_`.
- shader IDs.
- `gstate_c` dirty state.
- `dirtyUniforms_`.
- `imageView`, `sampler`, `boundDepal_`, or `boundSecondary_`.
- `V4XPushBuffer` contents.
- framebuffer contents.
- shader-cache keys.
- pipeline-cache keys.

The change affects diagnostic output volume only.

---

## 4. Preconditions

1. Confirm current branch is not `master`; do not create code changes on `master`. This checkout currently uses `fix-vulkan4xenon-header-errors`.
2. Inspect existing modifications. **Do not `git reset`, `git checkout`, `git checkout .`, `git restore`, or overwrite user changes.**
3. Keep baseline source available for test A; apply only test B for test B.
4. When starting a coding task, repo policy says run `git submodule update --init --recursive`; no reset or branch switching without checking existing changes.
5. Use original Xbox360 XDK / XSDK / Vulkan4Xenon build environment.
6. Rebuild only target **`PPSSPPXbox360`**, not `PPSSPPXbox360Bringup`.
7. Use `XBOX360` Xbox360 CMake configuration, not ordinary `Windows/PPSSPP.sln`.
8. Kill/stop any process holding the Xbox360 output executable before linking, if applicable. Do not kill unrelated work.
9. Confirm output corresponds to the intended build directory and configuration. Do not benchmark a stale executable.
10. Choose one deterministic game scene, controller input, save/state, rendering config, and test duration.
11. Keep shader cache, Vulkan4Xenon shader cache, pipeline cache, and texture cache conditions identical. Warm up first.
12. Confirm output resolution, PSP rendering scale, FIFO presentation, audio, CPU core, and `GPUCORE_VULKAN4XENON` remain unchanged.
13. Run test A and test B in separate otherwise identical processes.
14. Performance claims require real Xbox360 hardware. Xenia canary can check correctness and log removal only.

---

## 5. Build commands when explicitly allowed

No command here has been run.

### Existing WSL-generated `build-xbox360`

Inside the **same WSL distribution** used to configure this checkout:

```sh
cd /mnt/c/Users/zakar/Desktop/ppsspp-xsdk
cmake --build build-xbox360 --target PPSSPPXbox360
```

The repo root contains `build-xbox360`; this command rebuilds only `PPSSPPXbox360`.  
Use `gmake`/CMake generated Makefiles already configured. Do not reconfigure with unrelated build flags for test B.

Conditional PowerShell invocation, only as an example; **not executed**:

```powershell
wsl.exe bash -c 'cd /mnt/c/Users/zakar/Desktop/ppsspp-xsdk && cmake --build build-xbox360 --target PPSSPPXbox360'
```

Use `wsl.exe -d <Distro>` if required by your WSL setup.  
Do not assume `cmake --build` from native Windows can read `/home/zakar` or `/mnt/c/...` generated WSL paths.

### Fresh configuration, only if existing build cannot be reused

Use repo `cmake/Toolchains/xbox360-xsdk.cmake`, `XBOX360=ON`, existing XSDK paths, and XDK toolchain. Rebuild `PPSSPPXbox360`.  
No additional compile definition is needed for test B.  
No `V4X_VERBOSE_DRAW_LOGS` flag is added in this test.

---

## 6. A/B measurement protocol

### Test A — baseline

Source:

```cpp
sampleFrame_ = (frameCount_ % 60) == 0 || frameCount_ >= 2000;
```

Build and run baseline A.  
Save `V4XTIME` output and external FPS.  
Save rendered-output screenshot/video or frame check if available.  
Save pipeline/texture-cache warmup status.

### Test B — quiet per-draw logging

Source:

```cpp
sampleFrame_ = false;
```

Rebuild and run test B under identical conditions.  
Save matching steady-state `V4XTIME` output and external FPS.  
Check `V4XDRAW` / `V4XSKIPSW` are absent.  
Check `V4XTIME` remains.  
Check rendered output remains correct.

### Capture matching intervals

`V4XTIME` format:

```text
V4XTIME f=N run=... prep=... beginP=... copy=... end=... beginH=... beginN=... ms/frame
```

- `f`: rendered frame count.
- `f` differs between runs because run speed differs; don’t match baseline/test by `f`.
- Match by scene, elapsed scene time, game state, cache warmth, and number of complete printed intervals.
- Discard early boot, loading, first scene initialization, first shader/pipeline creation, first texture creation, and other cold-cache intervals.
- Collect several consecutive steady-state `V4XTIME` intervals.
- Every printed value is accumulated **milliseconds per rendered frame** for the last 300 rendered frames.
- `V4XTIME` prints every 300 rendered frames.

### Field meaning

| Field | Exact operation timed in `Xbox360/main.cpp` |
|---|---|
| `run` | `PSP_RunLoopFor(blockTicks)`. Includes emulation and work reached inside `Core_RunLoopUntil`; **not purely MIPS time**. |
| `prep` | `gpu->PrepareCopyDisplayToOutput(dc)` + `gpu->EndHostFrame()`. |
| `beginP` | `g_graphicsContext->BeginFrame()` for output/swapchain. |
| `copy` | `gpu->CopyDisplayToOutput(dc)`. |
| `end` | `g_graphicsContext->EndFrame()`. Includes `vkQueueSubmit`, Vulkan4Xenon command replay, `vkQueuePresentKHR`; does not inherently mean GPU rendering completed. |
| `beginH` | `gpu->BeginHostFrame(dc)`. |
| `beginN` | `g_graphicsContext->BeginFrame()` for next frame. Includes `vkWaitForFences`, `vkAcquireNextImageKHR`, command reset, command-buffer begin. |

### Compare

For each matching steady-state interval:

```text
printed_total_ms_per_frame =
      run + prep + beginP + copy + end + beginH + beginN

approx_fps = 1000 / printed_total_ms_per_frame
```

`printed_total_ms_per_frame` is a sum of printed CPU-side section timings, not separately verified GPU rendering time. Use external FPS as an additional check.

Check which field changed, not just total:

```text
baseline A run/end/beginN/copy/prep/beginP/beginH
test    B run/end/beginN/copy/prep/beginP/beginH
```

Logging removal can reduce `run`, `end`, `copy`, `beginN`, `beginP`, `beginH`, `prep`, or total time; it need not affect only `run`. Conversely, frame numbering `f` cannot be used as a speed measure.

---

## 7. Correctness checklist

### Must remain true

- Baseline and test render same scene and output.
- PSP content renders; draws are not silently missing.
- Hardware-transform and software-transform draws both render.
- `V4XDRAW HW/SW`, if re-enabled, reflects actual HW/SW paths; test B intentionally omits it.
- `V4XSKIPSW`, if re-enabled, reflects actual software-transform skipped actions; test B intentionally omits it.
- `V4XDRAW` / `V4XSKIPSW` absence is not evidence rendering stopped.
- `V4XTIME` still prints.
- Textures upload.
- Dynamic textures update.
- CLUT / palette textures render.
- `BindAsClutTexture()` still calls `drawEngine_->SetDepalTexture`.
- Shader blending / framebuffer reads are unchanged.
- Depth, stencil, blend, viewport, scissor, culling, output scaling are unchanged.
- Render targets, clears, resolves, `PrepareCopyDisplayToOutput`, `CopyDisplayToOutput`, `EndFrame`, `BeginFrame`, `BeginHostFrame` still run.
- Shader and pipeline cache behavior remains identical for matched cache conditions.
- New shader/pipeline creation still works on cache misses.
- `numPipelinesCreated`, when measured, differs only because run speed/scene/cache conditions differ.
- Errors remain logged.
- No rendering output changes can be attributed to shader recompilation if cache keys are unchanged and caches are warm.

### Cache / repository checks

- No shader source changed.
- No shader ID changed.
- No `VShaderID` / `FShaderID` bit changed.
- No `Vulkan4XenonPipelineKey` field changed.
- No `VulkanPipelineRasterStateKey` field changed.
- No cache key serialization changed.
- **No `CACHE_VERSION` bump is required.**
- No OpenGL or Vulkan desktop shader-cache version bump is relevant.
- No HLE function table changed.
- No `Register_*()` ordering changed.
- No serialized/savestate state changed.
- No source whole-file rewrite occurred.
- Original CRLF/LF line endings preserved.
- `git diff --check` can check whitespace, but inspect `git diff` because unrelated user changes may already exist.
- `git diff --stat` must not show unrelated whole-file rewrites.

---

## 8. Interpret results

### If test B improves speed and rendering is unchanged

- Per-draw `V4XDRAW`, `V4XSKIPSW`, `LogDrawSample`, and `V4XSKIPSW` diagnostic logging contribute measurable slowdown.
- Keep output disabled for normal performance runs.
- **Do not immediately hardcode `false`;** choose permanent policy.

Possible permanent policy, as a separate patch, not part of test B:

```cpp
#ifndef V4X_VERBOSE_DRAW_LOGS
#define V4X_VERBOSE_DRAW_LOGS 0
#endif

sampleFrame_ = V4X_VERBOSE_DRAW_LOGS != 0 &&
    ((frameCount_ % 60) == 0 || frameCount_ >= 2000);
```

- Normal builds default verbose per-draw logging off.
- Pass `V4X_VERBOSE_DRAW_LOGS=1` as a **compiler definition**, or add it explicitly to CMake, to restore diagnostics. Setting an environment variable alone does not affect compilation.
- Add CMake plumbing only if compile-time restoration is required.
- Fix stale comment in `DrawEngineVulkan4Xenon.h`: `sampleFrame_` says temporary menu debugging.
- Re-run A/B.
- Separately test per-texture logs only if `V4X: buildtex` / `V4X: clutbind` contribute; wrap diagnostic `xsdk_log_write`, never rendering calls.
- Keep `V4XTIME` separately available for profiling.

### If test B does not improve speed

- Revert only `sampleFrame_` to original expression.
- Per-draw diagnostic logging is not shown to be dominant.
- Keep `V4XTIME`.
- Choose one highest `V4XTIME` field; do not combine candidates.

| Highest field | Next exact test |
|---|---|
| `run` | Profile `PSP_RunLoopFor`; separate MIPS, HLE/syscalls, display-list, `Flush`, texture, framebuffer. One-variable test `CPUCore::INTERPRETER -> CPUCore::IR_INTERPRETER`. |
| `end` | Build Vulkan4Xenon `V4X_PROFILE=1`; inspect `V4X_PROFILE_DISPATCH`, `V4X_PROFILE_PIPELINE`, `V4X_PROFILE_CONSTANTS`, `V4X_PROFILE_RESOURCES`, `V4X_PROFILE_CHECKS`, `V4X_PROFILE_DRAWS`, `V4X_PROFILE_COMMANDS`, `V4X_PROFILE_SUBMIT`. |
| `beginN` | Split `vkWaitForFences`, `vkAcquireNextImageKHR`, reset, begin; distinguish GPU wait, free-buffer wait, FIFO vblank. |
| `copy` | Inspect `CopyDisplayToOutput`. |
| `prep` | Inspect `PrepareCopyDisplayToOutput`, `EndHostFrame`, render-pass transitions, framebuffer reads/resolves. |
| `beginP` | Inspect output render-pass setup. |
| `beginH` | Inspect `BeginHostFrame`, dirty state, framebuffer setup, shader invalidation. |

### If `run` was highest

Only after logging test, apply separate one-variable test:

```diff
-	coreParam.cpuCore = CPUCore::INTERPRETER;  // no JIT on Xbox360
+	coreParam.cpuCore = CPUCore::IR_INTERPRETER;
```

Do not combine with logging.  
PPC JIT cannot be tested until `Core/MIPS/PPC/PPCJit.h/.cpp` matching `CompIR_*` inconsistency is resolved.  
Rendering correctness and speed must be remeasured separately.

### If `end` was highest

Candidates only after `V4X_PROFILE` identifies them:

- per-draw pipeline changes;
- per-draw constants;
- per-draw resources;
- render-pass count;
- clears/resolves;
- render-target changes;
- draws/frame;
- commands/frame;
- `xsdk_gpu_invalidate(0, ALL_MEMORY_BYTES)` per submit.

Do not remove `xsdk_gpu_invalidate`, cache flushes, render-pass resolves, or `sync` without verifying GPU cache correctness.  
If `V4X_PROFILE_SUBMIT` dominates, test narrower cache invalidation as a separate correctness-sensitive experiment.

### If `beginN` was highest

If `vkWaitForFences` dominates, previous GPU work exceeds frame budget.  
If `vkAcquireNextImageKHR` dominates, determine whether it waits for GPU, free swapchain buffer, or normal FIFO vblank.  
If acquisition only waits for vblank while other work fits, it reflects frame pacing.  
Don’t claim GPU rendering is slow merely because `beginN` is high.  
Don’t add frames in flight without checking descriptor-pool, buffer-reuse, render-pass, swapchain, and presentation safety.

---

## 9. Rollback

Test B rollback is exactly one rendering-source replacement:

```diff
-	sampleFrame_ = false;
+	sampleFrame_ = (frameCount_ % 60) == 0 || frameCount_ >= 2000;
```

Or reapply:

```json
{
  "path": "GPU/Vulkan4Xenon/DrawEngineVulkan4Xenon.cpp",
  "oldString": "\tsampleFrame_ = false;",
  "newString": "\tsampleFrame_ = (frameCount_ % 60) == 0 || frameCount_ >= 2000;"
}
```

Caution: `oldString="\tsampleFrame_ = false;"` must match the test B line exactly.  
No rendering rollback is needed because rendering was unchanged.  
No shader/cache invalidation is needed.  
No build-file rollback.  
No `git reset`.  
Remove only artifacts created for this test if you created any; preserve all pre-existing user changes.

---

## 10. Stop conditions

Stop test B and investigate first if:

- rendering output differs;
- draws disappear;
- texture or CLUT output breaks;
- `V4XTIME` disappears;
- rendering state or pipeline key changes;
- caches aren’t matched;
- test A/test B scenes don’t match;
- test uses Xenia for performance instead of real Xbox 360;
- test uses stale output;
- output rendering resolution or other settings differ;
- `V4XDRAW` absence is mistaken for rendering removal;
- existing unrelated working-tree changes would be overwritten;
- build fails before reaching this change; classify build failure separately.

If no speedup, don’t repeat test B; move to one `V4XTIME`-directed branch.  
If speedup, verify rendering before keeping it.  
No performance result can be inferred until test B actually builds and runs under matched conditions.

---

## 11. Full original slowdown map remains deferred

Only test B is authorized in this narrowed execution plan. Deferred correctness items already recorded in `XBOX360_PERFORMANCE_PLAN.md`, including PPC JIT matching, Xbox360 null boot-failure cleanup, `GPU_USE_SHADER_BLENDING` versus disabled framebuffer reads, `V4XPushBuffer` overflow, descriptor-set failure, `cpuLitBuf`, `V4XBuffer` / `V4XPushBuffer`, rendering-scale changes, shader redesign, frame skipping, multi-frame rendering, and memory work, are **not part of Iteration 1**.
