# Xbox 360 port — findings registry

Repo: `C:\Users\zakar\Desktop\ppsspp-xsdk` · Branch: `fix-vulkan4xenon-header-errors`
Older rendering history lives in `build-xbox360/FINDINGS.txt` (build dir, untracked).
This file is the registry from 2026-12-15 onward; do not delete old entries.

Build host: WSL `Ubuntu` distro only (`Debian` distro no longer exists — see §2).
Toolchain: `/home/zakar/xsdk` + `/home/zakar/xsdk-gcc` (powerpc-xsdk-elf-g++).
Emulator for tests: `C:\Users\zakar\Desktop\xsdk_xenia_windows_x64\xsdk_xenia.exe`
(xsdx Xenia fork; launch: `xsdk_xenia.exe <xex> --exit_on_crash`, guest log lands at
`build-xbox360\PPSSPPXbox360.log`).

---

## 1. 2026-12-15 — Adapt UWP (Xbox One) UI frontend to the Xbox 360 port

### What existed

`Xbox360/main.cpp` was a headless-style frontend, not a UI frontend:

- found an ISO (`boot.ini`, or a directory scan fallback) and booted it directly
  with `PSP_InitStart`;
- ran its own loop (`PSP_RunLoopFor` + manual `BeginHostFrame` /
  `CopyDisplayToOutput` / `EndFrame` present sequence);
- polled `XamInputGetState` and wrote PSP buttons straight into `sceCtrl`
  (`__CtrlUpdateButtons`), bypassing `ControlMapper`/`KeyMap` entirely;
- audio via `StereoResampler` in `Xbox360/audio.cpp` (`System_AudioPushSamples`).
- `ppsspp_ui` was configured by CMake but never linked into `PPSSPPXbox360`, and
  the UI sources had never been compiled for this target.

### What the UWP frontend actually is

`UWP/PPSSPP_UWPMain.cpp` is only a WinRT/D3D11 shell. The UI one sees on Xbox One
is the shared `UI/` library driven through the NativeApp contract
(`Common/System/NativeApp.h`):

- `NativeInit(argc, argv, cmdLineOptions, savegame_dir, external_dir, cache_dir)`
  loads config, creates `ScreenManager`, and picks the first screen
  (`LogoScreen` → `MainScreen`, or `EmuScreen` when a boot file was given);
- `NativeInitGraphics(GraphicsContext*)` creates the UI pipelines/context and the
  audio backend (`System_CreateAudioBackend()`), and calls `Core_SetGraphicsContext`;
- `NativeFrame(ctx)` per frame: drains queued input, `ScreenManager::Update/Render`
  (in game, `EmuScreen` runs the core and presents via the GPU), then
  `draw->EndFrame()` + `draw->Present()`;
- input arrives as `NativeKey`/`NativeAxis` events. On UWP that is
  `Windows/XinputDevice.cpp` with `DEVICE_ID_XINPUT_0+n` device ids, giving us the
  stock XInput default keymap (`Core/KeyMapDefaults.cpp`);
- platform facts come from the `System_*` functions the shell implements
  (UWP Xbox branch: `DEVICE_TYPE_TV`, D3D11 enforced in `Core/Config.cpp`).

### Adaptation (this change)

| Piece | UWP/Xbox One | Xbox 360 adaptation |
|---|---|---|
| Shell | `UWP/PPSSPP_UWPMain.cpp` (WinRT+D3D11) | rewritten `Xbox360/main.cpp`: `NativeInit` → `NativeInitGraphics` → `NativeFrame` loop → shutdown, mirroring `SDL/SDLMain.cpp` structure |
| Graphics | `T3DCreateD3D11Context` | existing `Xbox360Vulkan4XenonContext` (`T3DCreateVulkan4XenonContext`); presets already compile (`shader module ok` ×6 in old log), so UI pipelines work |
| Audio | `UWP/XAudioSoundStream.cpp` `AudioBackend` | new `Xbox360AudioBackend` in `Xbox360/audio.cpp` over the xsdk feeder thread; callback is `NativeMixWrapper` → `UI/AudioCommon.cpp` |
| Input | `Windows/XinputDevice.cpp` | pad poll in `Xbox360/main.cpp` translated 1:1 (same NKCODE map, `DEVICE_ID_XINPUT_0+slot`, axis edge-send, throttled vibration) using `XamInputGetState` |
| GPU backend | D3D11 enforced in `Config.cpp` | same block added for XBOX360: `VULKAN4XENON` enforced |
| Game boot | `EmuScreen` switch on `GetGPUBackend()` | new `GPUBackend::VULKAN4XENON → GPUCORE_VULKAN4XENON` case in `UI/EmuScreen.cpp` (was silently falling through to `GPUCORE_GLES`); `bUseVertexDecoderJit=false` on X360 there |
| Memstick dir | UWP branch in `UI/NativeApp.cpp` | new XBOX360 branch: memstick = `game:/ppsspp` (the `savegame_dir` passed to `NativeInit`), browser starts at `game:` |
| File picker | WinRT `ChooseFile` | none on xsdk: `SYSPROP_HAS_FILE_BROWSER=false` etc., browse requests `PostSystemFailure` (internal `GameBrowser` in `MainScreen` needs no picker) |
| Exit | `ApplicationView::TryConsolidateAsync` | `EXIT_APP` request sets the frontend quit flag |

### Deliberate removals / behaviour changes (old headless frontend)

- **Auto-scan ISO fallback removed.** Direct boot now happens only when
  `boot.ini` (next to the XEX or in `game:/ppsspp/`) names a valid ISO — it is
  passed as `cmdLineOptions.bootFilenames`, so `NativeInit` opens `EmuScreen`
  directly (logo skipped). No `boot.ini` → logo → `MainScreen` game browser.
- **Savestate hotkeys (LT+RT+L3/R3) removed** from the pad poll; pause-screen
  savestates replace them.
- **Malloc-arena `--wrap` diagnostics removed** from `main.cpp` (they were
  disabled pass-throughs).
- **Manual `[Core] CPUCore` ini scrape removed** — `NativeInit` now loads the
  real config, so `ppsspp.ini` keys apply as on other platforms.
- Frontend-forced config after load: `iInternalResolution=1` (720p render
  targets do not fit comfortably; same as old frontend), vertex-decoder JIT off,
  classic-pitch audio mode (granular mixer untested on X360), display stretch
  landscape to fill 1280×720.

### Symbol collisions found while linking the UI (fixed)

- `UI/NativeApp.cpp` defines `System_PostUIMessage`, `System_RunOnMainThread`,
  `NativeSaveSecret`/`NativeLoadSecret` — the first was stubbed in
  `Xbox360/stubs.cpp` and the third in both places; the frontend's own
  `System_RunOnMainThread` also collided. The stubs are now guarded by
  `PPSSPP_XBOX360_UI` (defined only for `PPSSPPXbox360`); `PPSSPPUnitTest` keeps
  the stub versions.
- `UI/AudioCommon.cpp` defines `System_AudioPushSamples`/`System_AudioClear`/
  `System_AudioGetDebugStats` + `NativeMix` — `Xbox360/audio.cpp` defined the
  same three with its own resampler. Old definitions deleted; the xsdk feeder
  now pulls through the `AudioBackend` render callback.

### Build-host fix (vulkan4xenon)

`CMakeLists.txt` built vulkan4xenon via `wsl.exe -d Debian …` — that distro no
longer exists (only `Ubuntu`, which has `/home/zakar/xsdk{,-gcc}` verified).
The distro is now a cache var defaulting to `Ubuntu`. Also added `DEPENDS` on
the driver's `src/*.{c,cpp,h}` to the custom command: previously CMake only
re-ran it when `libvulkan4xenon.a` was missing, which caused the stale-driver
black-screen saga in `build-xbox360/FINDINGS.txt` §1.

### Known limitations of the UI on X360 (initial)

- No OS text-input dialog / soft keyboard (`SYSPROP_HAS_TEXT_INPUT_DIALOG=false`,
  `System_ShowKeyboard` no-op): text fields (search, cheats, netplay names) are
  not typeable with a pad alone. `INPUT_TEXT_MODAL` requests fail cleanly.
- No file/folder/image picker, clipboard, share, or URL launching (requests fail
  or no-op). Internal browsers still work.
- Touch/mouse: none; cursor-only views are unreachable, pad navigation only.
- `RESTART_APP` = exit (process restart unsupported).
- Overscan safe insets report 0 (same as UWP Xbox branch).

### Build / test results

Builds run in WSL Ubuntu: `cmake --build build-xbox360 --target <t> -j8`
(logs `build-xbox360/build-uiN.log`).

- `build-ui1.log` — `ppsspp_ui` failed in exactly one TU:
  `UI/DevScreens.cpp` includes `GPU/Vulkan/PipelineManagerVulkan.h` +
  `GPU_Vulkan.h` unconditionally (desktop Vulkan headers; on X360 they resolve
  to the vulkan4xenon headers and explode). The pipeline-analysis helpers/body
  were already `#if !PPSSPP_PLATFORM(UWP)`; extended those three guards to
  `!PPSSPP_PLATFORM(XBOX360)`. `build-ui2.log`: `libppsspp_ui.a` builds clean —
  the rest of the UI compiles for X360 as-is.
- `build-ui3.log` — **stale-XEX trap**: the ELF relinked with the new code but
  `PPSSPPXbox360.xex` was still the Dec 14 binary (no `V4XUI` strings in it).
  The `elf2xex` POST_BUILD step did not re-fire from that incremental state.
  Same lesson as FINDINGS.txt §1: verify the artifact, not the build exit code.
  Forced relink (`rm` ELF+XEX) for `build-ui4.log`.
- `build-ui4.log` — first real link, 14 undefined symbols, all expected
  platform/VR/desktop-Vulkan leftovers:
  - VR entry points used by the UI (`SetVRAppMode`, `UpdateVRKeys`,
    `UpdateVRAxis`, `GetVRMouseCursorRect`, `IsPassthroughSupported`) —
    `Common/VR/PPSSPPVR.cpp` is not in the X360 Common build; added stubs to
    `Xbox360/stubs.cpp` next to the existing VR stubs.
  - `DrawGPUProfilerVis`/`DrawGPUMemoryVis` (desktop-Vulkan DebugVis) —
    `UI/DebugOverlay.cpp` guard extended with `!PPSSPP_PLATFORM(XBOX360)`
    (already excluded for UWP/Switch).
  - `SaveFixedSPIRVCache`/`SetFixedSPIRVCachePath` — the three
    `#if !PPSSPP_PLATFORM(UWP)` sites in `UI/NativeApp.cpp` extended with
    `!PPSSPP_PLATFORM(XBOX360)` (V4X has its own shader cache).
  - `GetAdrenoEnvVarDefs` (VulkanLoader, not built) — stub in `stubs.cpp`
    returning null/0 defs; DriverManagerScreen's Turnip tab then shows nothing.
  - `System_GetCameraDeviceList` — frontend stub in `Xbox360/main.cpp`
    (same as UWP's).
  - `execvp`/`waitpid` (imgui's default open-in-shell) and `gethostname`
    (`net::GetLocalIP4List`) — libc-gap stubs in `stubs.cpp`;
    `gethostname` returns `"xbox360"`.
- `build-ui5.log` — links. **Note:** a parallel session was editing the same
  tree (`Xbox360/main.cpp` stub block appeared mid-session, `boot.ini` gets
  uncommented between runs). Reconciled to one set of stubs; check `bootFile=`
  in the guest log to know which path a run took. `boot.ini` is commented out
  for menu tests, uncommented for direct-boot tests.
- Xenia menu tests `ui1`–`ui4` (`build-xbox360/smoke_ui.ps1`, guest logs
  `PPSSPPXbox360.uiN.log`): the `NativeFrame` loop runs, pad connects, ws
  debugger listens — but the screen was a solid clear color. Two stacked causes:

  1. **VFS assets not registered** — `NativeInit`'s generic branch registers
     `exeDir/assets` (= `\assets` here) and `/usr/share/...`, never
     `game:/assets`. Added an XBOX360 branch in `UI/NativeApp.cpp` registering
     `game:/assets` (and excluding the generic block). Probe in the frontend
     then read `langregion.ini` (1414 B), `font_atlas.meta` (54676 B) and
     `sfx_back.wav` (30568 B, RIFF) exactly. Config now loads from the standard
     `game:/ppsspp/PSP/SYSTEM/ppsspp.ini` (seeded from the old
     `game:/ppsspp/ppsspp.ini`, whose `[Core] CPUCore=2` now applies via the
     real config load).
  2. **Little-endian file formats read natively** (invisible on every LE
     platform, broken on PPC):
     - `Common/Render/TextureAtlas.cpp`: the `.meta` format is a binary LE
       struct dump; `LoadMeta` memcpy-read it natively, so the magic never
       matched. Fixed with LE-aware `ByteReader` reads (field-wise header
       reads, per-element swaps for `AtlasImage`/`AtlasCharRange`/`AtlasChar`,
       LE compressed-size read), all under `#if PPSSPP_BIG_ENDIAN`. Verified
       in-guest: `UBUNTU24`, 20 ranges, 33899 chars, sane UVs. (My first
       field-wise attempt copied 1 byte of the 32-byte font name and crashed
       the guest — `ReadIntoBytes` fixes that.) `ZIMLoad` was already
       BE-safe (byte-wise header reads; RGBA8888 payload is byte-ordered).
     - `Common/Data/Format/RIFF.cpp`: `ReadInt` memcpy-read LE chunk sizes.
       Now byte-wise LE decode (identical on LE). Plus 16-bit WAV samples
       byte-swapped after load in `UI/BackgroundAudio.cpp` on BE.
     - `Common/Data/Convert/ColorConv.cpp`: `premul_pixel_scalar` assumed LE
       u32 layout; on BE it rotated channels and used R as alpha. Font glyphs
       (white, R=255) happened to survive; PNG covers did not. Now swaps to
       LE layout on entry/exit under `#if PPSSPP_BIG_ENDIAN`.
  - With those fixes the menu renders layout/background/focus and large text
    ("Exit" — guest swapchain dump `v4x_swap_0600.bmp` proves it's in the
    framebuffer, so Xenia presentation is fine), and `boot.ini` direct boot
    renders Daxter's intro through `EmuScreen` (`ui13`). Remaining defect:
    small text, UI-atlas icons/logo, and game covers are white/invisible.
    Generated UI atlas PNG dumped from the guest is pixel-perfect, and the
    16 MB font upload succeeds — so the fault is in texture upload/sampling
    for the atlas textures. Two candidate fixes already in the tree (neither
    sufficient alone, both correct regardless):
    - per-texture descriptor sets in `thin3d_v4x.cpp` (one shared set updated
      in place meant every draw sampled the last-bound texture — the game
      pipelines avoid this with external sets);
    - sampler `maxLod` clamped to 0 (Xenia returns black past a texture's
      mip count; had no visible effect, kept as it is correct for
      single-level thin3d textures).
    GPU texture readback (`DumpTextureByTag`, frame 600) is the next probe.

- `ui35` root cause of the white rectangles found: `DrawUP` in
  `thin3d_v4x.cpp` reused one vertex buffer at offset 0 for every draw in a
  frame, but vulkan4xenon records draws by guest address and replays them at
  submit time, so every draw rendered with the *last* draw's vertices (text
  collapsed to blobs; guest swap dump `v4x_swap_0600.bmp` proved it, Xenia
  presentation is not involved). Fixed with `UpAlloc` slice allocation (each
  UP draw gets its own slice; replaced buffers kept alive until the fence
  wait in `BeginFrame` via `UpReset`). ui35 guest dump: fully readable menu.
- `ui37` colors: big-endian vertex color packing. `DrawBuffer::V()` stored
  the packed `0xAABBGGRR` color into an `R8G8B8A8_UNORM` attribute; on BE the
  memory order is reversed (background tint `0xFF754D24` read as alpha 0x24,
  predicted dump pixel (27,12,8) matched). Fixed with `bswap32` under
  `PPSSPP_BIG_ENDIAN` in `Common/Render/DrawBuffer.h`. ui37+ guest dumps are
  correct (steel-blue bg, cyan focus). Note: the Xenia *window* may present
  R/B-swapped (user saw brown while the guest dump is blue); trust the dump.
- Menu confirm was dead (navigation worked): the frontend sends
  `DEVICE_ID_XINPUT_0`, but `KeyMap::RestoreDefault()` only loads the XInput
  default map on WINDOWS; XBOX360 fell into the PAD branch, and the seeded
  `controls.ini` (device 10 = PAD_0) replaced even that, so no mapping ever
  matched the pad (`confirmKeys` had PAD_0 BUTTON_A, fallback to ANY was
  skipped because a main-button mapping existed). Navigation survived via
  stick-axis emulation generating keyboard-device keys. Fixed by loading
  `DEFAULT_MAPPING_XINPUT` for XBOX360 in `Core/KeyMap.cpp` and deleting the
  seeded `controls.ini` from the test memstick (app recreates settings;
  note `SaveToIni` currently fails to save when the file does not exist yet).
  Xenia keyboard bindings for reference (from its stdout log): WASD = dpad/
  left stick, guest A = `;` key, guest X = `L`, guest B = `'`, keyboard X =
  Start, keyboard A = dpad-left. Verified ui40/ui44/ui45: synthetic and real
  A presses activate the focused view; `GameButtonClick` launches the game.
- Games listing works when the ISO is in `game:/` (the launch dir). The
  isolated `run-ui` initially contained no ISOs (only `assets`/`ppsspp`
  junctions), hence only folders; `Daxter.iso` then `ACB.iso`/`psp-sh.iso`
  were hardlinked in for tests. GameInfoCache also works (probe at frame 600
  after the fix: has flags set, readySFO/readyICON, title "Daxter"); the
  earlier "never completes" conclusion was a flawed probe that read the
  flags in the same instant it enqueued the load.
- Menu launch crash, intermittent: ui41 (user pressed A on Daxter with all
  three ISOs caching) hit `CPU Jump: Invalid jump to 0104080c from PC
  08b3288c` right after switch #1 to idle0 and GE never flipped (stuck in
  idle0). Not reproduced in ui42 (autoboot, same binary, flip=481), ui44
  (menu launch, only Daxter), ui45 (menu launch, all three ISOs), or the
  user's manual retest. Suspected race between the boot loader thread and
  background workers during CPU_Init; keep watch, no fix yet.
- TEMP-DIAG added during ui35-ui45 rounds (synthetic presses, Clickable/
  NativeKey/GameButtonClick traces, pad-change log, Daxter probe) removed
  again. Older diagnostic instrumentation from earlier sessions remains in
  the tree (`thin3d_v4x.cpp` is still untracked, with its frame-600 dumps).

- ui47: Sonic Rivals autoboot works (intro renders, flips advance).
  Menu launch of any title after spending time in the menu crashes at the
  first idle thread switch during boot (`switch #1 to idle0`, then guest
  `CPU Jump: Invalid jump ... jr ra` to a host XEX address, or Xenia host
  death executing data at 0x83B36xxx). Reproduced ui41 (Daxter, user press),
  ui49 (Sonic, synthetic), ui51 (ACB), ui52/53/56/57/59/60/61 (Sonic, host
  death); successes: ui44/ui45 (click at t=3s), ui48 (Silent Hill at t=12s),
  ui54 (ACB at t=12s, with boot cleanup), user manual tries intermittently.
  Autoboot (ui42 Daxter, ui47 Sonic) always clean.
- Bisection for the menu-launch crash (all still crashed): PMF preview video
  disabled, PMF audio decode task disabled, BackgroundAudio entirely
  disabled (SetGame/Play on XBOX360), GameInfoCache worker enqueue disabled,
  CPUCore=0 classic interpreter (ui50/ui62 also crash), boot-time cleanup
  (SetGame("") + GameInfoCache::CancelAll in EmuScreen::bootGame, kept as
  mitigation, insufficient alone). Pure menu idle rendering for 55s does not
  crash by itself (ui63, click missed); crash needs an actual launch after
  dwell. Prime remaining suspect: guest-RAM arena placement vs host heap
  growth collision when Memory::Init runs late (menu) vs early (autoboot) —
  to test by logging the arena base in both paths.
- ui64: all bisect disables and synthetic presses reverted; clean build in
  run-ui (cache/PMF/audio restored, boot cleanup kept).


======================================================================
ARCHIVE: earlier findings (formerly build-xbox360/FINDINGS.txt)
======================================================================

XBOX 360 (XSDK / XENIA) RENDERING — FINDINGS LOG
=================================================
Repo: C:\Users\zakar\Desktop\ppsspp-xsdk
Branch: fix-vulkan4xenon-header-errors
Started: 2026-12-13 (evening)

How to use this file: every build or Xenia run gets an entry in the BUILD REGISTRY
at the bottom, with date/time, what changed, and what was observed. Findings that
explain behaviour go in the sections above it. Do not delete old entries.


1. WHY THE SCREEN WENT BLACK (root cause, found 13/12 ~19:30)
-------------------------------------------------------------
The PPSSPP CMake custom command that builds ext/vulkan4xenon has no DEPENDS:

    add_custom_command(
        OUTPUT "${V4X_LIB}"
        COMMAND wsl.exe ... make -j4 XSDK=... TOOLCHAIN=...
        ...
    )

CMake only re-runs that command when build/libvulkan4xenon.a is missing, not when
the driver's sources change. So:

  - The 16:34 build on 12/12 (the last one that rendered the ACB tutorial) linked
    the driver at submodule commit 077b5e2a ("Allow a copy out of a swapchain
    image...", PR #2).
  - At 22:16:53 on 12/12 the submodule was checked out to the older 2901d33 and
    libvulkan4xenon.a was rebuilt once at 22:16:59 (4,607,742 bytes).
  - Every build after that, including all of today's black-screen bisection,
    silently linked that stale old-driver .a: the custom command never ran again
    because the output file already existed. That is why source/bisection changes
    made no difference.

The source tree was never the problem: the port files are byte-identical to the
16:34 good state (opencode snapshot tree e7d5913b); the diff to the current tree
was only temporary diagnostics, the submodule pointer and two PNGs.

Fix / test procedure (no CMake change made yet):
    cd ext/vulkan4xenon
    git checkout 077b5e2a
    rm -f build/libvulkan4xenon.a build/src/*.o build/src/*.d
    make -j4 XSDK=/mnt/c/Users/zakar/Desktop/xsdk \
             TOOLCHAIN=/home/zakar/xsdk-gcc/bin/powerpc-xsdk-elf- build/libvulkan4xenon.a
    cd ../../build-xbox360 && make -j4 PPSSPPXbox360

Recommended permanent fix (not done yet): add DEPENDS on the driver's sources to
the custom command so this cannot happen again.


2. WHAT WAS REVERTED / RESTORED
--------------------------------
- Restored from snapshot blobs to the exact 16:34 content:
    Common/GPU/Vulkan4Xenon/thin3d_v4x.cpp
    GPU/Common/PresentationCommon.cpp
    GPU/Common/FragmentShaderGenerator.cpp
  (these held temporary black-screen diagnostics: FBO dumps, magenta bands,
  V4X_COPY logs, solid-magenta shader)
- ext/vulkan4xenon checked out back to 077b5e2a (matches the good build).
- Still kept out of the tree: the SNORM/UNORM vertex-format experiment, the
  Step_TcU16MorphToFloat change, and verbose per-draw logging (V4X_VERBOSE_DRAW_LOGS
  is off by default).
- Still present (were also in the good 16:34 build, not regressions): TEMP-DIAG
  lines in ShaderUniforms.cpp / FramebufferManagerCommon.cpp.

Note on the "16:34 was good" evidence:
  build-blendtex.log was created 16:29:52, 30 s after the BindShaderBlendTex edit,
  and finished 16:34:15. cmp_full.png (17:45) shows that binary rendering the ACB
  tutorial. So the blend-texture fix was in the good build; it is not the regression.


3. OPEN RENDERING DIFFERENCES (the original task, still to do)
--------------------------------------------------------------
- ACB tutorial: character texture artifacts vs desktop (washed-out / wrongly
  coloured textures) on the 16:34 build.
- Daxter: black menu.
These are the next items once the black screen is confirmed fixed on the good
driver. Little-endian behaviour must stay unchanged; fixes use explicit _le types.

Daxter correction 2 (13/12 ~22:00, supersedes the ~21:20 note): the zero view
matrix is NOT normal early-boot state on Xbox. Desktop's very first list
(TEMP-DIAG EnQueue #1 addr=08cd87c0 at 12:40:674) runs viewmtxnum #1
view=[0 0 0 0 | ...] and then #2 and #3 view=[1 0 0 0 | ...]: identity in the
same list, at emu ~0.5s. The Xbox executes the same list (EnQueue #1
addr=08cd87c0, ticks=108851286) but viewmtxnum #1..#24 are all zero.
The projection matrix is a sane 2D ortho on both, so the projection upload
path works; the identity view-matrix data is what differs. The previous
"first upload is also zero" observation was right, but the identity is the
second upload in that same list, not a 23.6s event.
The FBO dumps still matter: v4x_src/dst at frames 600/900/1200/1500 are all
pure black, so the guest FBO itself is black, not just the swapchain copy.

Daxter root cause candidate (13/12 ~22:00): Core/MIPS/IR/IRInterpreter.cpp
LoadVec4/StoreVec4 (VFPU lv.q/sv.q) used raw memcpy between host floats and
guest memory, which is only correct on a little-endian host. Guest memory is
little-endian; on Xenon a raw memcpy byte-swaps every float (1.0f becomes
0x0000803F, a denormal the GE/FPU treats as zero). The classic interpreter
already had the COMMON_BIG_ENDIAN path in InterpreterVFPU.cpp (sv.q), but the
IR interpreter had no guard. This fits: an identity matrix loaded from
libgu's constant table goes to zero, while a computed projection matrix stays
sane. Fix: per-lane ReadUnchecked_Float/WriteUnchecked_Float under
COMMON_BIG_ENDIAN; the little-endian path keeps the memcpy.
2026-12-13 ~22:05 | build-irendian1.log | incremental build of that fix.

ISO identity (13/12): build-xbox360/Daxter.iso is Daxter, UCUS98618. psp-sh.iso
is Silent Hill Origins, ULES00869. The t16/t28 grabs in the daxter1 run were the
user's separate fullscreen Xenia (Silent Hill), not this run; screen captures by
window title are unsafe when another Xenia is open.


4. USEFUL ARTIFACTS
-------------------
- PPSSPPOld.xex                 11/12 23:06 binary; renders the intro video (control).
- PPSSPPXbox360.1657.log        log of the good 16:34 build.
- PPSSPPXbox360.black.log       first black log, 12/12 18:20.
- cmp_full.png                  17:45 proof the 16:34 build rendered the tutorial.
- exp2_dump1200.png             23:47 FBO dump: menu background content existed then.
- v4x_src_2400.bmp (+3600 etc)  nrm1 FBO dumps: black rect with blue border.
- smoke_good.ps1                Xenia launcher: captures at 8/20/40/70/105/140 s,
                                frame-based key presses, tutorial capture at 3600,
                                copies the log to PPSSPPXbox360.<tag>.log.
- smoke_capture.ps1             older capture harness (keys already from 26 s).


5. BUILD REGISTRY
-----------------
Format: date time | build/log | source change | driver lib | result

2026-12-12 16:29:52-16:34:15 | build-blendtex.log | BindShaderBlendTex framebuffer
    read copy + DIRTY_BLEND_STATE (tree e7d5913b) | 077b5e2a | GOOD: renders ACB
    intro and tutorial (cmp_full.png 17:45). This is the reference build.
2026-12-12 17:53-17:59 | build-verbose1.log | verbose per-draw logging added |
    077b5e2a | black screen reported after this series (first black log 18:20).
2026-12-12 18:00-18:07 | build-snorm1.log | SNORM/UNORM vertex format work |
    077b5e2a | black. Experiment later reverted.
2026-12-12 18:10-18:18 | build-snorm2.log | SNORM/UNORM continued |
    077b5e2a | black (PPSSPPXbox360.black.log 18:20:49).
2026-12-12 18:24-18:27 | build-ab1.log | alpha-blend experiment | 077b5e2a | black.
2026-12-12 18:39-13/12 14:31 | build-revert1.log | start of reverts | 077b5e2a | black.
2026-12-12 18:53-19:31 | build-clean2.log | full clean rebuild | 077b5e2a | black.
2026-12-12 22:16:53 | (no PPSSPP build) | ext/vulkan4xenon checked out 2901d33,
    lib rebuilt 22:16:59 | 2901d33 | from here every build links the old driver.
2026-12-12 22:19 | build-pre2.log | driver revert test | 2901d33 | black
    (pre2vid.png). Note: source was still the modified/bad tree.
2026-12-13 14:31-14:50 | build-revert2.log | revert experiments | 2901d33 (stale) | black.
2026-12-13 15:19 | build-dispfix1.log | display/present tweaks | 2901d33 (stale) | black.
2026-12-13 15:43-17:04 | build-presdiag1..5.log | presentation diagnostics, FBO
    dumps, magenta band | 2901d33 (stale) | black; dumps showed real FBO content.
2026-12-13 17:42-17:48 | build-good1.log | restored exact e7d source files |
    2901d33 (STALE, lib 12/12 22:16, not rebuilt) | not tested; superseded.
2026-12-13 19:33 | driver rebuild: rm lib+objects, make libvulkan4xenon.a from
    077b5e2a -> 4,608,878 bytes, 19:33 | 077b5e2a | rebuilt successfully.
2026-12-13 19:36-20:36 | build-good2.log | relink PPSSPPXbox360 with the rebuilt
    077b5e2a driver; source = 16:34 good tree | 077b5e2a | GOOD: video renders.
    User confirmed video playback working. This pins the black screen on the
    stale 2901d33 driver library, not on PPSSPP's source.

CONCLUSION: black screen from 12/12 18:20 onward = stale libvulkan4xenon.a built
at 22:16 from the old driver (2901d33). The PPSSPP tree had already been fine.
Do not bisect PPSSPP sources for this again; rebuild the driver first.

(append new entries below this line)

2026-12-13 ~21:30 | driver state | ext/vulkan4xenon HEAD = 077b5e2a and
    git ls-remote origin refs/heads/main = 077b5e2a, so the submodule is already
    at the upstream tip; driver tree has no local changes. The 2901d33 library
    was stale bytes on disk, not a checkout the branch ever recorded.

2026-12-13 21:27-21:28 | PPSSPPXbox360.daxterfb2.log (135s wall) | Daxter, FBO
    dump enabled at frames 600/900/1200/1500 | 077b5e2a | screen black, sound
    present. v4x_src_0600/0900/1200/1500.bmp and v4x_dst_* are 480x272 and
    every pixel is zero (mean 0.0, max 0), so the presented VFB itself is black,
    not just the swapchain copy. A layout-restore barrier after the readback
    keeps the images usable for later frames.
    Note: daxterfb2_t20..t132.png are NOT Xenia; AppActivate('Xenia-canary')
    picked the OpenCode window. daxter1_t08.png is the Vulkan4Xenon driver
    splash (blue logo), not the game. Capture by process/window handle only.

2026-12-13 ~21:30 | same run, GE evidence | the guest is not stalled:
    TEMP-DIAG EnQueue #1000 at ticks=7533165709 (222MHz -> 33.9s emulated) and
    TEMP-DIAG SetFramebuf #1000 at the same tick, i.e. one GE list per frame at
    30fps, alternating 08cf87c0 / 08cd87c0. geintr reaches #1000 and completes,
    so the lists are executed. V4XSKIP count is 0, so nothing is being dropped
    by bounding-box culling. buildtex stops at flips=339, so no new textures
    after ~11s emulated. Thread switches show sas core / snd_tick_timer mixing
    (sound works). Open question: whether the lists contain draw primitives and
    whether they reach vkCmdDraw, or whether a clear lands after the draws.

2026-12-13 ~21:35 | build-daxterdiag.log | added TEMP-DIAG v4xstats (per-frame
    gpuStats draws/verts + view/proj/rt), v4xframe (host draws, clears, RT
    binds, draws since last clear, last clear color, src/dst FBO) and dump
    mean/max, to separate "guest submits no draws" from "draws into a buffer we
    do not present / a late clear". Same driver 077b5e2a.

2026-12-13 ~21:50 | PPSSPPXbox360.daxterdiag1.log (90s wall) | Daxter, FBO
    dump, same 077b5e2a driver | reached frame 900 at emu 29612176 us, so the
    emulator runs at ~0.33x real time. Results:
    - Host draws happen: v4xframe reports ~8,845 vkCmdDraw per 60 frames
      (~147/frame), one render-target bind per frame, and no clear after the
      draws. So the guest submits geometry and we execute it; presentation is
      not the problem.
    - v4xstats every sampled frame up to flip 901: view=[0 0 0 | 0 0 0],
      proj=[0.0041666 0.00735283 -1 1], rt=480,272. The zero view matrix
      persists for the whole run, it is not early-boot state.
    - Draw/vert counters go 3,366/442,457 at flip 301 -> 1,359,869/18,549,409
      at flip 601, so something large starts submitting around 11-20s emulated;
      buildtex also stops at flips=339 (256x512 fmt=5). Treat the counters as
      per-window totals until gpuStats.ResetFrame() is confirmed.
    - FBO dumps v4x_src/dst_0600..1500 stay all-zero, so we draw into a buffer
      that ends up black.
    Conclusion: the difference is guest-side data (what the game writes into its
    display lists), not the presentation path. Desktop's same first list has
    identity in view upload #2; Xbox has zeros. Prime suspect: the IR interpreter
    (cpuCore=2, no JIT on this frontend) and its VFPU quad load/store, which used
    a raw host memcpy and therefore byte-swapped every float on Xenon. Fixed in
    Core/MIPS/IR/IRInterpreter.cpp behind COMMON_BIG_ENDIAN; LE path unchanged.

2026-12-13 ~22:35 | build-irendian1.log + PPSSPPXbox360.irendian1.log (90s wall) |
    the LoadVec4/StoreVec4 endian fix | BLACK SCREEN FIXED. Evidence:
    - viewmtxnum #1 view=[0 0 0 ...] then #2..#24 view=[1 0 0 ...], i.e. exactly
      desktop's sequence in the same first list. The identity survives lv.q.
    - v4xstats now reports view=[1 1 1 | 0 0 0] at every sample, proj unchanged.
    - FBO content is no longer black: v4x_src_0600 mean=39 max=255,
      v4x_src_0900 mean=50, v4x_dst_0600/0900 mean=84/86, ~99% of pixels
      non-black, 480x272.
    - Frame 1080 at emu 35.6s, so ~0.34x real time; still ~140 draws/frame and
      8.4k draws per 60 frames, clears=0 (this scene never issues a GE clear).
    So a 16-byte VFPU quad load/store was the entire black screen. The remaining
    user-visible problem is triangles flickering, the same class of artefact seen
    in ACB, so the next experiment targets depth: TEMP-DIAG forces a depth clear
    on every render-target bind and dumps frames 600..607 (color, last offscreen
    and now the depth buffer) to tell z-buffer garbage from geometry/order.

2026-12-13 ~23:50 | flicker2 + vtxdump + clamp + swforce + hwdumpall runs |
    Title-screen wedge (one 45-degree fan triangle black + depth ~0 in frame 602
    only, deterministic across runs). Ruled out in order: forced depth clear
    (flicker1) no change; per-draw logs identical 601 vs 602 except draw #132
    (168->174 indices, guest sparkle quad) - clamping it to 168 changed nothing;
    draw #0 (SW grid mesh) CPU verts+indices byte-identical between frames;
    forced-SW dumps unusable (SW transform garbage on BE for skinned draws -
    same root cause as below); HW decoded+indices+matrices dumped for all draws
    in 601/602 and projected offline: unweighted draws identical, ALL 119
    skinned draws had zero sane decoded positions in both frames.
    Root cause: GEState::FastLoadBoneMatrix scalar path (GPU/GPUState.cpp) read
    guest memory as raw u32* (not u32_le), byte-swapping every bone matrix on
    Xeon-class BE hosts; skinned draws decoded to garbage and were clipped away.
    Fixed (commit 1c9cbb2061, branch fix-vulkan4xenon-header-errors, not pushed).

2026-12-14 ~00:40 | build-bonefix1.log + PPSSPPXbox360.bonefix1.log (300s wall) |
    the FastLoadBoneMatrix u32_le fix | WEDGE FIXED.
    - bone0 and decpos0 now sane (bone0=0.847,-0.174,0.501; decpos0=1.19,-1.04,8.94).
    - All 119 skinned draws in frame 601 now decode 100% sane positions.
    - wedge_stats 600..607: frame 602 dst_black 0.013 (was 0.440), dst_mean 113.0
      (was 62.8), dep_mean 76.6 (was 45.3). All frames uniform.
    - Title screen now renders the skinned background fan (more sparkles visible
      than pre-fix captures - needs visual comparison vs desktop).
    Remaining: user-reported depth z-fighting shimmer in Daxter and ACB.
    Depth compare mapping, viewport depth range and shader depth path are shared
    with desktop Vulkan and check out; suspects are the v4x driver/Xenia depth
    translation or FS depth-clamp path (no HW depth clamp on this backend).
2026-12-14 ~03:20 | depth investigation (dfunc1, noblendtex1, nodclamp3, keeppass1,
    skippart1, never1, neverchar1, neverall1 runs) |
    User symptom: Daxter title flares drawn over character (should be occluded),
    ACB white haze + z shimmer. Offline projection of all draws in frame 601
    (corrected Y flip): particle tris at face probe (440,110) z16=62520 vs
    character skinned tris z16=53050 -> particles must lose LEQUAL there.
    A/B results, all in sampled frames 600-607:
    - skipping particle draws (tex 09493790/091f63e0): glow gone (source confirmed)
    - skipping fullscreen overlays #135/#136 (depthT=0): glow unchanged
    - BindShaderBlendTex stubbed off: unchanged (shader blend innocent)
    - fragment depth-clamp path disabled (hardware interpolation): unchanged
    - render pass kept open across same-FBO rebinds: unchanged (pass restart innocent)
    - particle/character/global depthCompareOp=NEVER (verified in pipekey logs,
      depth=1/0/0 and 1/1/0 pipelines created): scene renders NORMALLY.
    Conclusion: depth compare is never applied in the xsdk_xenia execution path.
    Verified correct by reading: PPSSPP pipeline key/state mapping (shared with
    desktop Vulkan), thin3d pipeline creation, vulkan4xenon driver
    (pipeline_state.c depth translation, queue.c apply_dynamic/changed,
    pass-begin pipeline_dirty), xsdk guest lib RB_DEPTHCONTROL packing
    (gpu_draw.c: Z_ENABLE=1<<1, ZFUNC_SHIFT=4, matches Xenia registers.h),
    Xenia vulkan_pipeline_cache depth gate (kHostRenderTargets +
    depth_and_color_used bit0; GetNormalizedDepthControl zeroes depth control
    when RB_MODECONTROL.edram_mode is not ColorDepth/DepthOnly - guest lib
    writes edram_mode=4/5 in put_target, so that should pass).
    Remaining suspect: xsdk_xenia's HLE/command execution of
    xsdk_gpu_set_depth_stencil / RB_DEPTHCONTROL (fork source not in this repo;
    local XeniaXDKcompat tree has no xsdk HLE). Depth WRITE effectiveness could
    not be tested (compare dead masks it). Side note: thin3d DumpDepthBmp
    returns colour green channel on this stack (driver depth copy path), so
    depth dumps are unusable here; earlier wedge "depth ~0" was that artifact.
    TEMP-DIAGs from this investigation remain in the tree (hwdump/swdump blocks,
    dwrite/dfunc/cmpOp log fields, skipoverlay comment); functional A/B edits
    reverted. Bone fix (1c9cbb2061) stands.
2026-12-14 ~19:20 | HARDWARE test (user RGH, IR interpreter cpuCore=2, logs
    daxter_hw.log / acb_hw.log / sh_hw.log in this dir) |
    Verdicts: Daxter red screen, no sound; ACB black screen, no sound;
    Silent Hill boots to noise texture, New Game text missing, black after.
    Root cause found for Daxter/ACB: one fragment shader fails to compile on
    hardware every draw (13328x): "GLSLtoSPV failed tag=00060000:0000d402
    Tex(TFuncMod) AlphaTest > FragDepthClamp: ERROR 0:47
    'roundAndScaleTo255f' : no matching overloaded function found" ->
    "fragment shader missing" -> draws skipped -> red screen (clear colour).
    Same fid class in ACB (0000f802 AlphaTest >=). In Xenia the same shader
    compiles fine (driver cache hit, SPIR-V 0A724D26...), zero GLSL failures.
    Generation inputs all appear environment-independent (compat hardcoded
    bitwiseOps=false, caps hardcoded, gl_extensions default, bugs default),
    yet the generated GLSL evidently differs. TEMP-DIAG in thin3d_v4x.cpp
    CreateShaderModule now dumps the first failing source per stage to
    game:/v4xfail_<stage>.glsl (build-faildump2.log). Awaiting the HW dump
    file from the user to see line 47 and the definition (or its absence).
    SH: no GLSL failure in first matches; its missing New Game text may be a
    different missing-shader fid or the same class later in boot.
    Also unanswered by HW logs so far: no audio anywhere (ACB log shows FMOD
    SAS threads cycling; Daxter log tail is all missing-shader spam).
2026-12-14 ~03:40 | depth root cause found + fixed (gamerp1 run + HW user test) |
    Driver-side TEMP log (applydepth transitions in queue.c apply_dynamic, since
    reverted) showed exactly ONE depth application in a whole run: func=7
    (ALWAYS), control=0x770 (test disabled). Root cause: thin3d created ALL
    game pipelines against renderPass_, the swapchain render pass (colour
    only, no depth). vulkan4xenon pipeline creation discards depth state for
    passes without depth (pipeline_state.c:362 passes NULL), so every game
    pipeline got the default ALWAYS/no-test state. Depth compare was therefore
    dead everywhere (Xenia AND hardware - user HW test with fixed build:
    "Finally good result", Daxter reaches second screen).
    Fix (thin3d_v4x.cpp, uncommitted with the port tree): dedicated
    gameRenderPass_ with colour+depth attachments, used for external-descriptor
    (game) pipelines in CreatePipelineImpl; destroyed in DestroyVulkan.
    Verified: applydepth now alternates func=3 (LEQUAL, control 0x49736) and
    func=7 (ALWAYS overlays); face crop clean (eyes/goggles visible, no flare
    overdraw); user HW title reaches save screen.
    Ruled out en route: FBO-switch depth eviction (1 bind/frame in title),
    pass restart on rebind, shader-blend texture binds, FS depth-clamp path,
    pipeline cache key, driver changed()/apply logic, xsdk register packing.
2026-12-14 ~03:50 | next: text draws missing on HW second screen |
    Daxter save screen on HW: logo renders, all text missing (also SH "New
    Game" text). Suspect alpha-test shader class (old-xex HW logs showed
    GLSLtoSPV failure 'roundAndScaleTo255f' no matching overload for fid
    d402/f802; those logs were from a stale xex, current build untested on HW
    for this). FAILSHADER log dump still in thin3d CreateShaderModule.
    Next: clear driver+PPSSPP shader caches in Xenia and force recompile;
    if Xenia then fails too, generation bug is local (FragmentShaderGenerator
    definition/call condition mismatch).
2026-12-14 ~04:10 | HW text issues (Daxter save text absent; SH options glyph
    gaps after 't', title text absent on old xex) |
    - Xenia (current build, caches cleared): SH title menu text renders,
      0 GLSL failures. Daxter title likewise.
    - HW: flash0 fonts not found (NtCreateFile \flash0\font\*.pgf failed
      0xC000003A; VFS also tries game:\assets\flash0\font\*.pgf which the user
      has not copied to the console - build-xbox360/assets/flash0/font exists
      locally with jpn0/ltn*.pgf). Copying assets/ next to the xex on the
      console should restore sceFont text.
    - Old-xex HW logs also showed alpha-test FS compile failures
      (roundAndScaleTo255f) that do not reproduce in Xenia even with caches
      cleared; current-build HW status unknown - FAILSHADER log dump is in
      the build (thin3d CreateShaderModule) to capture the exact source.
    Next: user copies assets/, runs SH+Daxter on HW with current xex, sends
    PPSSPPXbox360.log; check FAILSHADER/GLSLtoSPV lines and Font file errors.
2026-12-14 ~21:50 | HW text root cause (sh_hw_new.log, current build) |
    Zero GLSL failures on HW with current build (old-xex alpha shader failure
    gone/not reproducible). Fonts still missing: every flash0/font/*.pgf open
    fails (NtCreateFile \flash0\font 0xC000003A, VFS "Missing filesystem for
    'flash0/font/...'"). Frontend (Xbox360/main.cpp:574) registers
    game:/assets as VFS root only if game:/assets/flash0 exists; in Xenia it
    does (build-xbox360/assets/flash0/font/*.pgf shipped from repo assets),
    on the console the user copied only xex+boot.ini+iso, so no assets and
    sceFont falls back to a dummy font (SH glyph gaps after 't'; Daxter save
    text invisible). Fix: copy build-xbox360/assets/ next to the xex on the
    console at game:/assets (also enables compat.ini lookup via same root).
    No code change needed; verify on HW after copying.
2026-12-14 ~22:05 | speed statistics (existing V4XTIME segment timers, HW logs) |
    Frontend already times loop segments every 300 frames (Xbox360/main.cpp):
    run=PSP_RunLoopFor (CPU emu + GE processing + driver recording),
    beginN=graphics BeginFrame (fence wait + acquire), end=EndFrame submit,
    prep/copy/beginH/beginP negligible (<0.2ms combined everywhere).
    Hardware steady-state (post boot/compiles):
      SH title/menus : run 4.6-5.3ms, beginN 12.1-12.5ms, total ~17.0ms (~58fps)
      Daxter title   : run 10.4-11.0ms, beginN 11.9-12.1ms, total ~23ms (~43fps)
      ACB HW         : no samples yet (log ends at flip 60, boot phase)
    Early frames slower (shader compiles: SH f900 end=18ms spike; Daxter HW
    compiles ~70ms worst single shader). Xenia numbers are much worse
    (beginN 20-45ms) and not representative of hardware.
    Reading: beginN ~= previous frame GPU time waited at fence with no overlap
    (CPU and GPU serialize). Largest single lever likely pipelining (wait on
    an older fence), then CPU-side run cost (IR interpreter + vertex decode,
    incl. CPU skinning in the decoder for skinned draws).
    Next measurements: cpuCore=0 vs 2 A/B on HW Daxter title; longer ACB HW
    run for steady-state samples; optional sub-timers inside run.
2026-12-14 ~22:15 | speed: beginN anatomy |
    thin3d BeginFrame (first call/frame) = vkWaitForFences(prev submission)
    + RetirePendingUploads + vkAcquireNextImageKHR (driver: xsdk_present_begin,
    blocks until a buffer leaves the screen; FIFO swap interval 1, 2 images
    requested) + cmd reset. Single cmd buffer + single fence serialize CPU
    recording and GPU execution completely. beginN ~12ms on HW = GPU time +
    vsync-bound acquire remainder.
    Title-screen numbers flatter gameplay (Daxter title flips at 30Hz emu and
    already runs ~1.4x real-time wall-clock); need HW gameplay logs (New Game
    3D scene / ACB) for representative V4XTIME + cpuCore 0-vs-2 A/B before
    choosing between fence pipelining (2 cmdbufs/fences, 3 swap images,
    rotating descriptor pools + push buffers) and CPU-side work.
2026-12-14 ~22:40 | speed: acquire-first + 3 swap images (acqfirst1, Xenia) |
    thin3d BeginFrame reordered: vkAcquireNextImageKHR before fence wait, and
    swapchain minImageCount 2->3. Xenia Daxter title steady state:
    beginN 23.0ms (wait 12.9 + acquire 10.1) -> 9.2-12.6ms (wait 6.8-12.6,
    acquire 0.0-4.0). Total frame ~67ms -> ~43-56ms. User HW: "Too much
    better". Remaining: run (CPU+GE) 31-45ms Xenia title dominates; HW title
    run was 10.4ms pre-change. Next: HW gameplay V4XTIME+beginframe with this
    build; then decide on 2-frame pipelining vs CPU-side (interpreter/decode).
    Slow audio reported on HW - investigate Xbox360/audio.cpp sync/buffering.
2026-12-15 ~00:30 | speed attribution (prof1 IR vs profcpu0 classic, Xenia) |
    Frontend TEMP: profiler enabled to game:/profile.jsonl + PROFILE_END_FRAME
    per frame (Xbox360/main.cpp). Tools/profile_report.py summaries:
    IR (CPUCore=2): 3647 frames/165s, median 40.6ms, 246 stalls/25.5s behind.
      stall own-time: flush 4957ms (79f), jit 2423ms (246f), timing 596,
      gpuloop 506, syscall 505, event 425, jitc 227, mixer 82.
    Classic (CPUCore=0): 1603 frames/145s, median 36.0ms but 95% 220ms,
      460 stalls/67.8s behind; flush 3147ms. IR is the better core overall.
    Reading: CPU-side dominates - "flush" (GE draw processing: vertex decode
    incl. CPU skinning + driver command recording) first, MIPS execution
    ("jit" = IR interpreter) second. GPU raster/wait (beginN) third, already
    halved by acquire-first+3 images. xsdk submit path is cheap (end ~0.1ms).
    On HW the same split direction holds (run 10.4ms vs beginN 12ms title,
    pre-acqfirst). Next levers: decode/skin hot loops (scalar PPC, no
    AltiVec path in CrossSIMD; -mno-altivec in build flags), IR interpreter
    dispatch, then 2-frame pipelining for the remaining fence wait.
    TEMP profiler wiring in Xbox360/main.cpp to be removed with other
    TEMP-DIAGs; profile.jsonl itself is a useful HW diagnostic artifact.
2026-12-15 ~00:50 | speed attribution refined (dectime1 + profiler, Xenia) |
    Steady-state frame (profiler frame 5000, Daxter title): jit (IR interp)
    21.5ms, gpuloop (GE FastRunLoop) 10.4ms, flush x138 3.2ms total (vertex
    decode measured separately: 0.6ms/frame - NOT the problem), syscall 1.1,
    texhash 0.5. Stall-table flush totals were boot/scene-load frames.
    Descriptor-set reuse (dsreuse1): neutral in Xenia (run segment unchanged
    32-47ms vs prof1 31-47ms) - kept, it only removes guest pool churn.
    acqfirst1 (acquire-first + 3 images): beginN title 23.0 -> 9.2-12.6ms,
    wait 6.8-12.6 / acquire 0.0-4.0. User HW: "Too much better".
    Ranking: (1) MIPS execution - PPC JIT on HW is the lever (Xenia cannot
    run it: invalid instructions; user confirmed it runs on console),
    (2) GE command processing (gpuloop), (3) GPU wait (beginN remainder),
    (4) flush/decode small steady-state. Audio slowness tracks emu rate.
    TEMP instrumentation (profiler wiring, decode timers, thin3d beginframe
    timers) removed again; pipelining rotation edits reverted untested.
    Remaining speed work: HW JIT A/B (cpuCore=1) when console available;
    -maltivec experiment is HW-only testable (Xenia lacks AltiVec);
    2-frame pipelining designed but NOT implemented (risk noted).


================================================================
2026-12-15 - UWP (Xbox One) UI ADAPTATION (mirror of repo-root findings.md)
================================================================

# Xbox 360 port — findings registry

Repo: `C:\Users\zakar\Desktop\ppsspp-xsdk` · Branch: `fix-vulkan4xenon-header-errors`
Older rendering history lives in `build-xbox360/FINDINGS.txt` (build dir, untracked).
This file is the registry from 2026-12-15 onward; do not delete old entries.

Build host: WSL `Ubuntu` distro only (`Debian` distro no longer exists — see §2).
Toolchain: `/home/zakar/xsdk` + `/home/zakar/xsdk-gcc` (powerpc-xsdk-elf-g++).
Emulator for tests: `C:\Users\zakar\Desktop\xsdk_xenia_windows_x64\xsdk_xenia.exe`
(xsdx Xenia fork; launch: `xsdk_xenia.exe <xex> --exit_on_crash`, guest log lands at
`build-xbox360\PPSSPPXbox360.log`).

---

## 1. 2026-12-15 — Adapt UWP (Xbox One) UI frontend to the Xbox 360 port

### What existed

`Xbox360/main.cpp` was a headless-style frontend, not a UI frontend:

- found an ISO (`boot.ini`, or a directory scan fallback) and booted it directly
  with `PSP_InitStart`;
- ran its own loop (`PSP_RunLoopFor` + manual `BeginHostFrame` /
  `CopyDisplayToOutput` / `EndFrame` present sequence);
- polled `XamInputGetState` and wrote PSP buttons straight into `sceCtrl`
  (`__CtrlUpdateButtons`), bypassing `ControlMapper`/`KeyMap` entirely;
- audio via `StereoResampler` in `Xbox360/audio.cpp` (`System_AudioPushSamples`).
- `ppsspp_ui` was configured by CMake but never linked into `PPSSPPXbox360`, and
  the UI sources had never been compiled for this target.

### What the UWP frontend actually is

`UWP/PPSSPP_UWPMain.cpp` is only a WinRT/D3D11 shell. The UI one sees on Xbox One
is the shared `UI/` library driven through the NativeApp contract
(`Common/System/NativeApp.h`):

- `NativeInit(argc, argv, cmdLineOptions, savegame_dir, external_dir, cache_dir)`
  loads config, creates `ScreenManager`, and picks the first screen
  (`LogoScreen` → `MainScreen`, or `EmuScreen` when a boot file was given);
- `NativeInitGraphics(GraphicsContext*)` creates the UI pipelines/context and the
  audio backend (`System_CreateAudioBackend()`), and calls `Core_SetGraphicsContext`;
- `NativeFrame(ctx)` per frame: drains queued input, `ScreenManager::Update/Render`
  (in game, `EmuScreen` runs the core and presents via the GPU), then
  `draw->EndFrame()` + `draw->Present()`;
- input arrives as `NativeKey`/`NativeAxis` events. On UWP that is
  `Windows/XinputDevice.cpp` with `DEVICE_ID_XINPUT_0+n` device ids, giving us the
  stock XInput default keymap (`Core/KeyMapDefaults.cpp`);
- platform facts come from the `System_*` functions the shell implements
  (UWP Xbox branch: `DEVICE_TYPE_TV`, D3D11 enforced in `Core/Config.cpp`).

### Adaptation (this change)

| Piece | UWP/Xbox One | Xbox 360 adaptation |
|---|---|---|
| Shell | `UWP/PPSSPP_UWPMain.cpp` (WinRT+D3D11) | rewritten `Xbox360/main.cpp`: `NativeInit` → `NativeInitGraphics` → `NativeFrame` loop → shutdown, mirroring `SDL/SDLMain.cpp` structure |
| Graphics | `T3DCreateD3D11Context` | existing `Xbox360Vulkan4XenonContext` (`T3DCreateVulkan4XenonContext`); presets already compile (`shader module ok` ×6 in old log), so UI pipelines work |
| Audio | `UWP/XAudioSoundStream.cpp` `AudioBackend` | new `Xbox360AudioBackend` in `Xbox360/audio.cpp` over the xsdk feeder thread; callback is `NativeMixWrapper` → `UI/AudioCommon.cpp` |
| Input | `Windows/XinputDevice.cpp` | pad poll in `Xbox360/main.cpp` translated 1:1 (same NKCODE map, `DEVICE_ID_XINPUT_0+slot`, axis edge-send, throttled vibration) using `XamInputGetState` |
| GPU backend | D3D11 enforced in `Config.cpp` | same block added for XBOX360: `VULKAN4XENON` enforced |
| Game boot | `EmuScreen` switch on `GetGPUBackend()` | new `GPUBackend::VULKAN4XENON → GPUCORE_VULKAN4XENON` case in `UI/EmuScreen.cpp` (was silently falling through to `GPUCORE_GLES`); `bUseVertexDecoderJit=false` on X360 there |
| Memstick dir | UWP branch in `UI/NativeApp.cpp` | new XBOX360 branch: memstick = `game:/ppsspp` (the `savegame_dir` passed to `NativeInit`), browser starts at `game:` |
| File picker | WinRT `ChooseFile` | none on xsdk: `SYSPROP_HAS_FILE_BROWSER=false` etc., browse requests `PostSystemFailure` (internal `GameBrowser` in `MainScreen` needs no picker) |
| Exit | `ApplicationView::TryConsolidateAsync` | `EXIT_APP` request sets the frontend quit flag |

### Deliberate removals / behaviour changes (old headless frontend)

- **Auto-scan ISO fallback removed.** Direct boot now happens only when
  `boot.ini` (next to the XEX or in `game:/ppsspp/`) names a valid ISO — it is
  passed as `cmdLineOptions.bootFilenames`, so `NativeInit` opens `EmuScreen`
  directly (logo skipped). No `boot.ini` → logo → `MainScreen` game browser.
- **Savestate hotkeys (LT+RT+L3/R3) removed** from the pad poll; pause-screen
  savestates replace them.
- **Malloc-arena `--wrap` diagnostics removed** from `main.cpp` (they were
  disabled pass-throughs).
- **Manual `[Core] CPUCore` ini scrape removed** — `NativeInit` now loads the
  real config, so `ppsspp.ini` keys apply as on other platforms.
- Frontend-forced config after load: `iInternalResolution=1` (720p render
  targets do not fit comfortably; same as old frontend), vertex-decoder JIT off,
  classic-pitch audio mode (granular mixer untested on X360), display stretch
  landscape to fill 1280×720.

### Symbol collisions found while linking the UI (fixed)

- `UI/NativeApp.cpp` defines `System_PostUIMessage`, `System_RunOnMainThread`,
  `NativeSaveSecret`/`NativeLoadSecret` — the first was stubbed in
  `Xbox360/stubs.cpp` and the third in both places; the frontend's own
  `System_RunOnMainThread` also collided. The stubs are now guarded by
  `PPSSPP_XBOX360_UI` (defined only for `PPSSPPXbox360`); `PPSSPPUnitTest` keeps
  the stub versions.
- `UI/AudioCommon.cpp` defines `System_AudioPushSamples`/`System_AudioClear`/
  `System_AudioGetDebugStats` + `NativeMix` — `Xbox360/audio.cpp` defined the
  same three with its own resampler. Old definitions deleted; the xsdk feeder
  now pulls through the `AudioBackend` render callback.

### Build-host fix (vulkan4xenon)

`CMakeLists.txt` built vulkan4xenon via `wsl.exe -d Debian …` — that distro no
longer exists (only `Ubuntu`, which has `/home/zakar/xsdk{,-gcc}` verified).
The distro is now a cache var defaulting to `Ubuntu`. Also added `DEPENDS` on
the driver's `src/*.{c,cpp,h}` to the custom command: previously CMake only
re-ran it when `libvulkan4xenon.a` was missing, which caused the stale-driver
black-screen saga in `build-xbox360/FINDINGS.txt` §1.

### Known limitations of the UI on X360 (initial)

- No OS text-input dialog / soft keyboard (`SYSPROP_HAS_TEXT_INPUT_DIALOG=false`,
  `System_ShowKeyboard` no-op): text fields (search, cheats, netplay names) are
  not typeable with a pad alone. `INPUT_TEXT_MODAL` requests fail cleanly.
- No file/folder/image picker, clipboard, share, or URL launching (requests fail
  or no-op). Internal browsers still work.
- Touch/mouse: none; cursor-only views are unreachable, pad navigation only.
- `RESTART_APP` = exit (process restart unsupported).
- Overscan safe insets report 0 (same as UWP Xbox branch).

### Build / test results

Builds run in WSL Ubuntu: `cmake --build build-xbox360 --target <t> -j8`
(logs `build-xbox360/build-uiN.log`).

- `build-ui1.log` — `ppsspp_ui` failed in exactly one TU:
  `UI/DevScreens.cpp` includes `GPU/Vulkan/PipelineManagerVulkan.h` +
  `GPU_Vulkan.h` unconditionally (desktop Vulkan headers; on X360 they resolve
  to the vulkan4xenon headers and explode). The pipeline-analysis helpers/body
  were already `#if !PPSSPP_PLATFORM(UWP)`; extended those three guards to
  `!PPSSPP_PLATFORM(XBOX360)`. `build-ui2.log`: `libppsspp_ui.a` builds clean —
  the rest of the UI compiles for X360 as-is.
- `build-ui3.log` — **stale-XEX trap**: the ELF relinked with the new code but
  `PPSSPPXbox360.xex` was still the Dec 14 binary (no `V4XUI` strings in it).
  The `elf2xex` POST_BUILD step did not re-fire from that incremental state.
  Same lesson as FINDINGS.txt §1: verify the artifact, not the build exit code.
  Forced relink (`rm` ELF+XEX) for `build-ui4.log`.
- `build-ui4.log` — first real link, 14 undefined symbols, all expected
  platform/VR/desktop-Vulkan leftovers:
  - VR entry points used by the UI (`SetVRAppMode`, `UpdateVRKeys`,
    `UpdateVRAxis`, `GetVRMouseCursorRect`, `IsPassthroughSupported`) —
    `Common/VR/PPSSPPVR.cpp` is not in the X360 Common build; added stubs to
    `Xbox360/stubs.cpp` next to the existing VR stubs.
  - `DrawGPUProfilerVis`/`DrawGPUMemoryVis` (desktop-Vulkan DebugVis) —
    `UI/DebugOverlay.cpp` guard extended with `!PPSSPP_PLATFORM(XBOX360)`
    (already excluded for UWP/Switch).
  - `SaveFixedSPIRVCache`/`SetFixedSPIRVCachePath` — the three
    `#if !PPSSPP_PLATFORM(UWP)` sites in `UI/NativeApp.cpp` extended with
    `!PPSSPP_PLATFORM(XBOX360)` (V4X has its own shader cache).
  - `GetAdrenoEnvVarDefs` (VulkanLoader, not built) — stub in `stubs.cpp`
    returning null/0 defs; DriverManagerScreen's Turnip tab then shows nothing.
  - `System_GetCameraDeviceList` — frontend stub in `Xbox360/main.cpp`
    (same as UWP's).
  - `execvp`/`waitpid` (imgui's default open-in-shell) and `gethostname`
    (`net::GetLocalIP4List`) — libc-gap stubs in `stubs.cpp`;
    `gethostname` returns `"xbox360"`.

2026-12-15 ~17:40 | 2-frame pipelining tried and reverted (pipe1 run) |
    Implemented rotation (2 cmdbufs/fences, paired push buffers, UBO ring)
    behind the acqfirst reorder. Fence wait dropped to 0.00ms as designed and
    frame rate rose, but dst_0602 shows tile-band tearing (character smeared
    across the frame): the vulkan4xenon replay tracks eDRAM tile contents in
    software and assumes the previous submission completed; overlapping
    submissions corrupt tiles. Pipelining at thin3d level is unsafe without
    driver replay changes. All rotation edits reverted (acquire-first +
    3 swap images kept: measured win, still serialized by the fence wait).
    Xenia test notes: boot.ini iso line must be uncommented for direct boot
    (menu test mode boots the UI browser instead); frontend is now the
    NativeApp-based UI frontend, so V4XTIME segment timers from the old loop
    no longer exist - use thin3d TEMP-DIAG beginframe + profiler instead.
2026-12-15 ~22:30 | savestates + hotkeys |
    Hotkeys implemented in Xbox360/main.cpp PollPads: hold A + tap X = save
    current slot, A + B = load (in-game only, pad 0). Frontend bug found en
    route: g_Config.bAllowXInput was reset to false by NativeInit config
    restore (AllowXInput setting is Windows-only registered), so ALL pad
    buttons were dropped - fixed by setting it true after NativeInitGraphics.
    Xenia keyboard->pad delivery itself works (buttons=1000/4000 in log);
    synthetic keybd_event is flaky through Xenia raw input, so the round-trip
    was tested frame-triggered (TEMP, since removed): SAVE status=2 SUCCESS,
    UCUS98618_1.00_0.ppst written (5.4MB) + load_undo.ppst on LOAD - BE
    serialization round-trips on this frontend. Savestate screenshot jpg
    failed only due to disk-full (324MB free at the time); cleaned old logs.
    HW pad test of the hotkeys themselves still pending (user console).

- ui35-ui45 (menu rendering/input/games, see findings.md for detail):
  root-caused the white rectangles (DrawUP buffer reuse vs v4x replay-by-
  address; fixed with UpAlloc slices in thin3d_v4x.cpp, still uncommitted),
  BE vertex-color byte order in DrawBuffer::V (fixed, bswap32), and dead
  menu-confirm (XINPUT keymap never loaded on XBOX360; fixed in KeyMap.cpp
  RestoreDefault + seeded PAD_0 controls.ini removed). Games list and
  GameInfoCache work when ISOs are in game:/ (run-ui needed hardlinks).
  Menu launch of Daxter verified ui44/ui45 + manual; one intermittent
  invalid-jump crash on menu launch (ui41) not reproduced since. Xenia
  window may present R/B-swapped (brown) while guest dump is correct blue.
  This round's TEMP-DIAG instrumentation removed.

- ui47-ui64 menu-launch crash: launching any title from the menu after
  spending time in it crashes at the first idle switch during boot (guest
  invalid jump with host XEX address in RA, or Xenia dies executing data);
  autoboot always works, immediate clicks usually work. Bisected out PMF
  video/audio, BackgroundAudio, GameInfoCache workers, CPU core (classic
  interpreter crashes too), and boot-time cleanup (kept in EmuScreen as
  mitigation). Prime suspect now: guest arena placement vs heap growth when
  Memory::Init runs late. All bisect disables reverted in ui64 clean build;
  crash still open.

- Sonic Rivals race rendering (open): race 3D scene never reaches the screen.
  Presented image keeps the blue loading art with stacked "Loading. / Get
  Ready / 3 / 2 / 1 / Go!" text, while HUD draws (timer, coin, characters)
  look fine. Instrumented run (log ~19:45, 89MB; dumps in run-ui):
  - Depal confirmed correct: 3 passes per frame, distinct CLUTs (R ramp
    6d908bec s0 @08b4e450, G af93e9b3 s8 @08b4e860, B e0488315 s16 @08b4ec70),
    120 tiles each; generated shaders sample index.r/g/b with 255/256 scale.
    Red-tint theory dead. No GE clears during the race (only 9 startup clears);
    display binds use load-op KEEP (act=0/0/0). copyfb/blitfb never called.
  - FBO map: 0x42dab8=04000000 display A, 0x96ce70=04044000 display B,
    0x409370=040cc000 scene, 0xeba430=04154000 (256x272),
    0x12ce7f98=04176000 (128x272), 0x12eb2ec0=04180000 (64x272),
    0xe3f4f0=depal temp.
  - Frame dumps at 4260 (same means 3660-4260): tgt0 = scene 040cc000 holds
    the real race 3D scene (green track, Sonic, waterfall, enemy/rings,
    mean RGB ~40,94,46); tgt3 (04154000) shows the scene in its upper part.
    tgt1 = display A 04000000 and v4x_swap_4260 show stale loading art +
    stacked "Loading.Get Go!ady." + HUD (0:44.31, 2). tgt2 = depal temp.
  - Composite still runs every flip: latest logged flip 2018 has 3 depal
    passes x120 tiles; per flip order is DISP (alternating 04000000/04044000)
    then DEPAL, composite targets display A 0x42dab8 (texFmt=7 CLUT32, pass1
    replace, passes 2/3 additive). Frame 4260 sequence: scene 0x409370
    FBSwitch -> display A 0x42dab8 FBSwitch -> depal temp 0xe3f4f0 Depal clear
    act=2/2/2 -> sample scene -> display A ApplyTextureFramebuffer act=0/0/0.
    Latest v4xstats (flip 1975): draws=3828 verts=63016 disp=0x96ce70
    cur=0x409370 off=289.
  - Superseded "scene stays stale / race 3D never renders": race 3D now
    confirmed in 040cc000; fault is downstream in composite/display/present.
  - blendEnable=false handling was ruled out (force-all-replace diagnostic
    still stacked, reverted); small "ONE/ZERO when blend disabled" workaround
    kept in thin3d_v4x.cpp; V4X_CACHE_VERSION bumped to 2 for the pipeline ID
    cache layout change. ProjectVertices() GE raster-offset fix kept.
  - All diagnostics TEMP-DIAG; unrelated PPC JIT / VertexDecoderPPC work left
    untouched.

## TODO: settings parity with PC (options availability)

Priority plan for exposing all PC options on Xbox 360. Reality check first:
the settings UI is shared code with no XBOX360 gating, so most options already
flow through the ini; the gaps are boot-forced values, SYSPROP stubs and
missing PPC backends.

- P0 (persistence loop): verify menu change -> clean exit
  (`System_MakeRequest(EXIT_APP)` -> `g_quitRequested` -> `NativeShutdown` ->
  `g_Config.Save("NativeShutdown")`) -> `ppsspp/PSP/SYSTEM/ppsspp.ini`
  written -> applied next boot. Smoke tests kill the process, so the ini has
  never been written yet; persistence is code-verified, not yet run-verified.
- P1 (un-force safe UI-only settings): display layout stretch/scale forced in
  `Xbox360/main.cpp` -> make stretch the XBOX360 *default* instead of forced;
  ButtonPreference (default Cross) verify via P0.
- P2 (un-force but test hardware consequences): iInternalResolution forced 1x
  -> un-force, clamp menu choices (test 2x); iAudioPlaybackMode forced
  CLASSIC_PITCH -> GRANULAR needs frontend audio work + lag-sync testing;
  CPU core is ini-selectable already but defaults to IR interpreter
  (`DefaultCpuCore()` excludes PPC), expose after PPC JIT stability check.
- P3 (platform features, assess): rumble (`System_Vibrate` stub -> XInput
  rumble), on-screen text input (`SYSPROP_HAS_TEXT_INPUT_DIALOG=false`),
  OS file browsers/HTTPS/clipboard (internal browsers cover the real cases;
  leave off).
- Never: GPU backend (only VULKAN4XENON exists, pinned in Config.cpp),
  bAllowXInput (only pad path, keep forced true), fixed 1280x720 display.

## TODO (next project): PPC vertex decoder JIT

The vertex decoder JIT has no PPC backend: `GPU/CMakeLists.txt` builds
Arm/Arm64/x86/RISCV/LoongArch decoder JITs only, and
`GPU/Common/VertexDecoderCommon.cpp` selects per-arch with no PPC case.
Xbox 360 currently forces it off twice (`Xbox360/main.cpp` config and
`UI/EmuScreen.cpp` ProcessGameBoot) and decodes vertices with the scalar /
handwritten path, which is a likely hot loop on Xenon (see perf notes:
decode/skin hot loops are scalar PPC).

Work needed, roughly in order:
1. Port a PPC64 (Xenon, big-endian) vertex decoder JIT backend modeled on
   the Arm64/x86 ones: `VERTEXDECODER_JIT_BACKEND` selection in
   `VertexDecoderCommon.cpp`, new `VertexDecoderPPC.cpp` with the JIT step
   functions (weights/skin, texcoords, normals, colors, positions, morph,
   through modes), register in `GPU/CMakeLists.txt` + the other build files
   (vcxproj etc. per HLEModules-style rules for new GPU files).
2. BE care: Xenon is big-endian - loads/stores in the JIT must match the
   existing BE handling (`COMMON_BIG_ENDIAN` paths in VertexDecoderCommon).
3. CPU-equivalence style testing: every decoder step vs the scalar decoder
   over randomized inputs (the Arm64 backend is the pattern to copy tests
   from); then in-emulator A/B on Daxter/ACB with
   `bVertexDecoderJit` on/off (frame time + v4xframe logs).
4. Only then remove the two XBOX360 forces and consider making it the
   default; keep the scalar fallback for unsupported step combos.

Also open from the settings-parity P2: does the PPC *MIPS* JIT
(Core/MIPS/PPCJit) hold up under long sessions - it is ini-selectable today
but the default stays IR interpreter until verified.

## 2026-12-22 - VMX (AltiVec) VFPU lowering in the PPC IR JIT

Emitters (Common/PPCEmitter.h): the VMX section was unverified. Every
instruction was checked against powerpc-xsdk-elf-gcc -mcpu=cell -maltivec
and executed under QEMU (tests/ppc_qemu, now 46 checks). Added the float
forms the JIT uses (vaddfp/vsubfp/vmaxfp/vminfp/vcmpeqfp/vcmpgtfp/vcmpgefp
and vandc). The QEMU harness needs `-cpu power7`: the `970` model has no
VMX, and process entry gives an 8-aligned stack, so start.S now aligns r1
to 16 (LVX/STVX require it).

PPC asm trap: for LVX/STVX only `rA = 0` is a literal zero. `rB = r0`
adds r0's value, which is whatever earlier code left there (MFLR and
others write it). Use `LVX(vd, R0, base)` / `STVX(vd, R0, base)`.

Two more encoding bugs the executed tests caught (all fixed): vperm's XO
is 0x2B, not 0x6B (bit 6 is the low bit of the vC field), and for
vcfsx/vcfux/vctsxs/vctuxs the UIMM lives in the vA field with the source
vector in vB (the emitter had them swapped).

JIT (Core/MIPS/PPC/PPCJit.cpp):
- MIPSState f/v is now 16-byte aligned (alignas(16)); f/v are contiguous,
  so a Vec4 operand at a register number that is a multiple of 4 is a
  16-byte aligned EA. IRCompVFPU's IsVec4() already requires that, so the
  main paths qualify; unaligned temps fall back to the interpreter.
- VMX lowering for Vec4Mov, Vec4Init, Vec4Add, Vec4Sub, Vec4Slt, Vec4Sge,
  Vec4Neg, Vec4Abs.
- Vec4VfpuDot / Vec4VfpuMultiDot call vfpu_dot()/vfpu_multi_dot() directly
  instead of going through IRInterpret for the single instruction.
- Shared Vec4 constants moved from IRInterpreter.cpp's statics to extern
  declarations (vec4InitValues, signBits, noSignMask).

Caveats: VMX float arithmetic follows the VSCR denormal mode and VMX NaN
rules, while the interpreter uses the scalar FPU; results can differ for
denormals and NaN payloads. Vec4Mul/Vec4Scale are left out (no plain VMX
float multiply; vmaddfp with a zero addend changes the sign of zero),
Vec4Min/Max need vfpu_minmax_key semantics, Vec4Div has no vector divide,
and Shuffle/Blend need VPERM tables. The JIT half is console-testable
only (Xenia cannot run the PPC JIT).

2026-12-22 | Xenia JIT probe |
    CPUCore=3 under xsdk_xenia: the PPC JIT backend is created and Sonic
    Rivals boots without crashing (60 fps in the menu, no draws), but
    nothing is shown on screen. So the JIT stays console-only; Xenia is for
    CPUCore=2 (IR interpreter) functional tests. Recsplit instrumentation
    (`PERF recsplit emu= present= copy= ui= rest=`) runs there: at the boot
    scene emu=24.4 of rec=27.6 ms, present/copy/ui ~0.2 ms combined.
