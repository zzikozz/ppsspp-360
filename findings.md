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
