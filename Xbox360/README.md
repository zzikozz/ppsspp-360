# PPSSPP360 - PPSSPP on the Xbox 360

A port of [PPSSPP](https://www.ppsspp.org/) to the Xbox 360 (RGH/JTAG), built on
[xsdk](../) and the Vulkan4Xenon Vulkan driver. The whole PPSSPP UI runs on the
console; games boot from `boot.ini` or the game browser.

This is a bring-up port, not a finished product. What works today:

- Boots PSP ISO/CSO from the UI or `boot.ini`, with the PPSSPP UI at 1280x720.
- Vulkan4Xenon rendering, software and hardware transform paths.
- CPU cores 0-3: interpreter, MIPS JIT, IR interpreter, and the PPC IR JIT
  (console only - Xenia cannot run it usefully).
- Savestates (save/load, thumbnails), settings that persist, screenshots,
  display layout, language, themes, frameskip (GPU-side only).
- Audio through the xsdk backend: 48 kHz stereo.
- Any connected pad controls player 1; vibration on all pads.

Known limits and open work are below and in [`docs/OPTIONS.md`](docs/OPTIONS.md)
(every PPSSPP setting and its status on the console), [`docs/ROADMAP.md`](docs/ROADMAP.md)
(milestones) and [`FINDINGS.md`](FINDINGS.md) (technical findings).

## Releases

Product name: **PPSSPP360**.

Version scheme: `v<upstream PPSSPP base>-x360.<port release>`, so a release
says which PPSSPP it is and which port release it is:

- First release: **v1.20.4-x360.1** (base PPSSPP 1.20.4, first Xbox 360 release)
- Later port releases: `v1.20.4-x360.2`, ... ; a new upstream base resets it:
  `v1.21-x360.1`.
- XEX file version: set it to match in `CMakeLists.txt`
  (`xsdk_add_xex(... VERSION 1.20.4.1 ...)`, currently `0.1.0.0`).
- Artifact: `PPSSPP360-v1.20.4-x360.1.zip` containing `PPSSPP360.xex`, the
  `assets/` directory, a default `boot.ini` and this README.

## Install

1. Copy the XEX, `assets/` and (optionally) a `boot.ini` to a directory on the
   console's hard drive or a USB stick.
2. Put games and the memstick tree next to it: `ppsspp/PSP/...` holds settings
   (`SYSTEM/ppsspp.ini`), saves and savestates; the games are read from the same
   directory (`game:/`).
3. Launch the XEX (Aurora/Freestyle dash or the SDK).

`boot.ini` picks an optional game and carries PPSSPP settings:

```ini
[Boot]
iso=My Game.iso

[CPU]
CPUCore = 3
```

## Controls

- Pad: standard PSP mapping, configured in Settings > Controls.
- In-game menu: hold LT + RT + press both sticks (L3 + R3).
- Every connected pad acts as player 1, so any pad can be used.

## TODO

### Release blockers

- [ ] Two-pad test of the merged-pad input on the console.
- [ ] Silent Hill Origins full playthrough: one run crashed once with
      `0xC000001D` in JIT code and one hung before the first frame; the fault
      handler now logs the faulting block, registers and instructions.
- [ ] Ad hoc multiplayer test against a server (default is `socom.cc`; enable
      WLAN in Network settings first).
- [ ] Public repo cleanup: no build output, logs, screenshots, ISOs, firmware or
      savestates in the tree (the ISOs in old history were dropped on the push
      branch by a history rewrite; the local branches still have them).
- [ ] User README (this file), default `boot.ini`, XEX version string.
- [ ] Release build + smoke test on Xenia and on the console.

### Stability

- [ ] Crash/hang triage for the two unreproduced reports above.
- [ ] Savestate load from the pause menu: one report of an error dialog, one of
      a load that then stops advancing.
- [ ] Error paths (missing ISO, bad boot.ini, unsupported format, out of
      memory) should show a message, never a hang or a black screen.

### Performance

- [ ] PPC JIT (`CPUCore = 3`) is roughly half the frame time in Silent Hill
      (`PERF loopsplit cpu` ~11.6 ms against `ge` ~10 ms at ~52 fps); continue
      the JIT/VFPU work in `docs/ROADMAP.md` workstream E.
- [ ] V4X block transfer upload still costs ~2 ms a frame: ~1.7 ms is the
      DrawPixels hash/cache path and ~1.3 ms the GE RAM-to-VRAM copy.
- [ ] Vertex decoder: no PPC JIT backend yet (`GPU/Common/VertexDecoderPPC.cpp`
      is in progress), which keeps vertex decode scalar.
- [ ] Frameskip only skips GPU submission; the GE still processes every draw.

### Graphics

- [ ] Post-processing shaders: 6 of 27 work (FakeReflections, Bloom, Scanlines,
      UpscaleSpline36, UpscaleSharpBilinear, FSR-RCAS). The rest fail in
      vulkan4xenon's shader translator (`xost`) or in the shader itself; 5xBR
      and FSR-EASU are untested (timeouts).
- [ ] Anisotropic filtering and MSAA are not implemented in V4X yet.
- [ ] Texture scaling: CPU scaling works, hardware scaling depends on the V4X
      texture path.

### Audio

- [ ] Stereo only: the PSP output is stereo, and the console's 6-channel frame
      is fed center/LFE/back channels as silence. A receiver's Pro Logic II can
      still decode matrix-encoded games.
- [ ] Audio device selection (only Auto) and buffer size (fixed 256-sample
      frames); latency mode is respected (aggressive = 32 ms buffered).
- [ ] No microphone support.

### Networking and system

- [ ] Ad hoc: code is portable and xsdk provides sockets, but it is untested on
      the console. UPnP is missing from the xsdk network stack.
- [ ] RetroAchievements: blocked on HTTPS/TLS (not available in this port) and
      a sign-in.
- [ ] Text input on console goes through PPSSPP's own pad-driven editor.
- [ ] No camera, microphone, GPS, USB, IR, touch or tilt hardware support (N/A).

### Repo hygiene

- [ ] `ext/vulkan4xenon` has local changes and no `.gitmodules` URL; its changes
      need a home in its own repo.
- [ ] Move one-off analysis scripts out, keep the useful ones under a documented
      tool directory.
