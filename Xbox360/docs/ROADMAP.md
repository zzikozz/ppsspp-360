# Xbox 360 port - roadmap to a release

Status: living document. Started 2026-12-22.

Goal: a build a normal person can put on an Xbox 360 (RGH/JTAG) and use as an
emulator: boot a game from the UI, play at a usable speed, save and load, change
settings that persist, exit cleanly, and never see a crash or a silent hang for
the common cases. The JIT/VFPU speed work is console-gated and tracked as its own
workstream so the rest can proceed while the console is off.

## Definition of done

- Any PSP ISO/CSO/PBP/EBOOT on the memstick can be picked in the UI and boots.
- Savestates: manual slots, auto-save on exit, load from the pause menu, rewind.
- Every option the UI shows either works or is hidden on Xbox 360; changes
  persist across a reboot (ppsspp.ini round trip).
- Frameskip (manual + auto) works and is a usable fallback on slow scenes.
- Audio plays and does not stall the emulator.
- Exit and restart are clean: config saved, no leaked GPU/audio state, and a
  second game boots without restarting the app.
- Common failure cases (missing ISO, bad boot.ini, unsupported format, out of
  memory) show a message instead of a hang or a black screen.
- A released XEX, assets, a default boot.ini and a user README.
- The public repo contains no build output, logs, screenshots, ISOs, firmware
  or one-off analysis junk.

## Where things can be tested

| Area | xsdk_xenia (PC) | qemu-ppc harness | Xbox 360 |
|---|---|---|---|
| UI, settings, persistence | yes | - | yes |
| Savestates, rewind | yes | - | yes |
| Frameskip, audio, input | yes | - | yes |
| V4X rendering correctness | yes | - | yes |
| PPC IR JIT (CPUCore=3) | boots but shows nothing - not usable | - | yes |
| VMX VFPU lowering | no | emitter only | yes |
| Speed numbers | no (Xenia is not the console) | - | yes |
| Real memory pressure | no | - | yes |

Xenia runs the same XEX through the same xsdk services, so it is the default
functional test bed for the interpreter core (CPUCore=2). The 2026-12-22 JIT
probe booted Sonic Rivals with CPUCore=3 without crashing, but nothing is shown
on screen, so the JIT is not actually testable there - it stays console-only.
The console is still needed for any performance claim; the QEMU harness covers
the raw PPC emitter.

## Workstreams

### A. Core compatibility and stability

- [ ] Boot matrix: ISO, CSO, PBP, ELF, PS1 EBOOT, multi-disc PBP; from the UI
      file browser and from boot.ini.
- [ ] A short game list (menu + in-game + save) run under Xenia and on console:
      Sonic Rivals, Daxter, ACB, Monster Hunter, psp-sh, ...
- [ ] Error paths: missing/renamed ISO, bad boot.ini, wrong region, encrypted
      ISO, no memstick directory, out of memory. Message, no hang.
- [ ] Watchdog and hang reporting: keep the stall log, make it name the phase.
- [ ] Exception handling: the port has no fault handler
      (`ExceptionHandlerSetup.cpp` says "not implemented on this platform").
      At minimum log the last block/PC and the watchdog state; a real dump if
      xsdk makes it possible.
- [ ] Memory: verify the arena/shadow commit path never runs out in a long
      session; log high-water marks.

### B. Feature parity (settings, states, frameskip, audio, input)

- [ ] Persistence round trip (P0 from FINDINGS): change a setting in the menu,
      clean exit, check ppsspp/PSP/SYSTEM/ppsspp.ini, reboot, confirm applied.
- [ ] Un-force the safe UI-only settings (display stretch/scale as defaults,
      not forced), then the P2 ones one at a time with a test after each:
      internal resolution, audio playback mode, CPU core choice.
- [ ] Savestate test: save slot, load slot, auto-save on exit, rewind, state
      from an older build (compatibility), state while paused.
- [ ] Frameskip: manual 1-5 and auto; verify V4X handles skipped frames
      (no Begin/EndFrame pairing bugs), and that speed actually improves.
- [ ] Audio: menu SFX, game audio, volume settings, no underruns/overruns in a
      long run; lag-sync option.
- [ ] Input: pad mapping UI, analog deadzone, vibration (currently a stub), and
      any keyboard path the UI offers.
- [ ] Screenshots, OSD, language switching, theme.
- [ ] Hide or mark options that cannot work on 360 (e.g. external file browsers)
      instead of leaving dead entries.

### C. Performance

- [ ] Finish the lightweight profile split: `PERF` (acq/wait/reset/rec/sub) plus
      `recsplit` (emu/present/copy/ui/rest) plus `V4X swsplit`
      (flush/pre/hw/sw/tail). All console-safe (no PPSSPP_TEMP_DIAG).
- [ ] Attribute the late-scene cost on console with the new split: PPC JIT vs
      GE processing vs V4X draws vs texture churn vs UI.
- [ ] PPC JIT: native lowering for the remaining hot IR ops (FPU/VFPU/vector,
      exits, pointers) - console-gated (workstream E).
- [ ] Vertex decode: the scalar/handwritten PPC path is the likely GE-side hot
      loop; finish/validate `VertexDecoderPPC.cpp` (see FINDINGS TODO).
- [ ] V4X Flush: reduce per-draw descriptor/UBO work; batch draws with the same
      pipeline/vertex format.
- [ ] Texture cache: avoid rebuild churn, check decode cost with the texture
      profiling that already exists.
- [ ] Frameskip as the user-facing mitigation until the above lands.

### D. Release engineering and repo hygiene

- [ ] Public repo cleanup before the first push:
      - remove build output, logs, screenshots, dumped textures, savestates,
        firmware, ISOs and hardlinked test games from the tree; extend
        .gitignore for each;
      - decide what happens to the analysis tools in `Xbox360/tools/` and
        `pc_ref/` (keep the useful ones under a documented tools directory,
        drop one-off scripts, never commit captures);
      - remove or gate leftover TEMP-DIAG code (PPSSPP_TEMP_DIAG already
        compiles most of it out; the ungated scaffolding in PPCJit.cpp and the
        diag probes should be reviewed);
      - line endings: keep what .gitattributes says, check `git diff --stat`
        before every commit.
- [ ] Default configuration: a shipped `boot.ini`/`ppsspp.ini` with sane
      defaults (CPU core, resolution, audio, frameskip off), documented.
- [ ] Submodules: `ext/vulkan4xenon` has a gitlink but no `.gitmodules` URL
      (so `git submodule update --init` fails) and carries local changes
      (`Makefile`, `src/queue.c`, `src/pipeline_state.c`, `bench/probes.c`)
      that have to be committed and published in its own repo. `ext/libchdr`
      has untracked build output inside it.
- [ ] Assets next to the XEX: fonts/flash0 for sceFont, UI atlas; document the
      layout (`game:/assets`).
- [ ] User README: install (XEX + assets + boot.ini + games), controls, where
      settings live, known limits (no adhoc, no camera, ...).
- [ ] Developer docs: build instructions (WSL + xsdk), test commands (QEMU
      harness, Xenia, console), architecture notes (V4X, PPC JIT, memory).
- [ ] Release checklist per build: version string, changelog, smoke test on
      Xenia, console test if available.

### E. JIT and VFPU (console-gated)

Parked while the console is off, then:
- [ ] PPC regcache hazards (StoreGPR cached-reg, MapGPR(0), MapDirtyGPR(0)).
- [ ] Remaining VMX Vec4 ops (min/max with vfpu_minmax_key, div, integer
      pack/unpack) and the VFPU scalar ops.
- [ ] FPU scalar lowering.
- [ ] JIT profile on console: compile time vs execute time per block.

## Milestones

- M1 "It runs": A + B basics green under Xenia (boot, play, save/load, exit,
  persistence). No JIT work needed.
- M2 "It is usable": frameskip works, the profile split attributes the cost,
  the first performance wins land, settings parity P0/P1 done.
- M3 "It is fast": PPC JIT/VFPU console-validated, late-scene speed acceptable.
- M4 "It is shippable": D done, README, clean repo, release build.

## Immediate queue (no console needed)

1. Interpreter-only testing under xsdk_xenia (the JIT is console-gated): UI,
   settings, savestates, frameskip, audio, input.
2. Persistence round trip + savestate smoke test under Xenia.
3. Frameskip smoke test under Xenia.
4. Finish the profile split (C) so the next console run attributes the cost.
5. Repo hygiene pass (D) - can start now, it is independent of everything.

## Progress log

- 2026-12-22 (Xenia, interpreter): savestate **save** works
  (`ULUS10195_1.00_0.ppst`, 8.7 MB). The savestate icon screenshot fails
  ("Failed to take a screenshot for the savestate!"): the V4X
  DrawContext has no `CopyFramebufferToMemory`, so
  `ReadFramebufferForDebug` cannot read the display framebuffer back.
  This also affects user screenshots.
- 2026-12-22 (Xenia, interpreter): savestate **load** at boot
  (`AutoLoadSaveState = 2`) restores the state (framebuffer uploads,
  achievement data) but the emulator then stops advancing (WATCHDOG
  `stalled=1,2,3`, flips frozen, "Waiting thread for 3 that was already
  waiting"). The state was saved mid-mash from the pause menu, so a
  controlled save point is needed before calling it a load bug.
- 2026-12-22: profile split landed (see commit). Sonic race under Xenia
  (interpreter): ~34k HW draws vs 3.8k SW draws per 60 frames; HW path
  ~440 ms of the ~520 ms Flush window; SW transform ~27 ms; recsplit at
  boot emu=24.4 of rec=27.6 ms with present/copy/ui ~0.2 ms.
- 2026-12-22 (Xenia, interpreter): frameskip (`[Graphics] FrameSkip = 1`)
  runs without crashing, but the GE still processes every draw: the swsplit
  counts in the race window are identical to the no-frameskip run
  (swn=3840, hwn~32k per 60 frames). PPSSPP frameskip only skips the GPU
  submission, so it does not help a CPU-bound scene - it is a GPU-side
  mitigation, not a CPU one.
- 2026-12-22 (Xenia, user-verified): settings persist across a relaunch
  (language changed to French and survived exit/restart).
- 2026-12-22 (Xenia, user-verified): V4X `CopyFramebufferToMemory` implemented
  (copy to host-visible buffer, BGRA->RGBA swap for the BGRA framebuffer).
  The savestate thumbnail now renders in the menu.
- 2026-12-22 (Xenia, user-verified): the FPS/Speed counter no longer blanks
  the game image. Root cause: thin3d dynamic uniforms were all written at
  offset 0 of one UBO that the Vulkan4Xenon layer reads at replay, so the UI
  text draw overwrote the presentation quad's matrix. Fixed with a
  `UNIFORM_BUFFER_DYNAMIC` binding and a per-frame UBO arena (256-byte slices).
- 2026-12-22 (Xenia): user reports loading a savestate shows an error; need
  the exact dialog text, slot and log from the failing attempt to diagnose.
- 2026-12-22 (console, IR JIT): the new `PERF loopsplit`, `gecmd`, `btsplit`
  and `btupload` splits ran on Silent Hill. In gameplay (rec ~22 ms) the CPU
  core was ~11.6 ms and GE processing ~10 ms. The GE time was almost all one
  block transfer a frame (`GE_CMD_TRANSFERSTART` 9.6 of 10.1 ms; all 420 draw
  commands together 0.11 ms). Inside it, the texture upload read the staging
  buffer back from the GPU's write-combined memory at ~80 MB/s. Asking for the
  driver's CPU-cached memory type instead took the upload submit from 6.35 to
  0.30 ms, the transfer from 9.6 to 3.5 ms, and Silent Hill from ~39 to ~52 fps.
- 2026-12-22 (Xenia, interpreter): post shader survey, one shader at a time.
  Working: FakeReflections, Bloom, Scanlines, UpscaleSpline36,
  UpscaleSharpBilinear, FSR-RCAS. Failing in xost (or the shader): FXAA, CRT,
  Natural, NaturalA, Vignette, BloomNoBlur, Sharpen, Cartoon, 4xHqGLSL, AAColor,
  UpscaleBicubic, 5xBR-lv2, VideoSmoothingAA, SSAA(Gauss), ColorCorrection,
  PSPColor, RedBlue, SideBySide, LCDPersistence. Untested (timeout): 5xBR,
  FSR-EASU.
- 2026-12-22 (console, IR JIT): one run hung before the first frame (log ended
  after the first movie's semaID line, no watchdog lines after it); one earlier
  run crashed with `0xC000001D` at a JIT address. Neither reproduced in the runs
  around them; the fault handler is in place to capture the next one.
