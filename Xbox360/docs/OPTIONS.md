# Xbox 360 options and UX status

What PPSSPP offers as options, and whether it works on the Xbox 360 port. Status:

- **Available**: the option and the feature behind it run on the console.
- **Partial**: the option exists, but the feature is limited or depends on a missing piece.
- **To do**: missing, and worth implementing.
- **N/A**: the console has no such hardware or feature.

Verdicts come from the code: the whole PPSSPP UI runs on the console, so an option is "Available" when its feature has no missing platform dependency, and "Partial"/"To do" where the V4X backend or the frontend does not implement it yet. Anything marked "needs a console test" is implemented but not yet confirmed on hardware.

## Feature notes

### Post-processing shaders
The shader chain in the display layout screen is wired up, but the Xenon shader compiler (vulkan4xenon's xost) refuses some of the shaders: FXAA fails with "if/else arm does not assign o_color; part of %134 stored before the whole of it", and the backend then logs "Failed to build post-processing program". So post shaders are **Partial**: the option exists, but the shaders (or the translator) need fixing before they render.

### Audio quality and surround
The xsdk audio backend feeds 48 kHz float stereo frames into the console's 6-channel output; center, LFE and the back channels are silent. It is **not Dolby surround**: the PSP outputs stereo, so there is no surround signal to decode (a receiver's Pro Logic II can still matrix-decode games that encode it in their stereo output). Quality is what PPSSPP delivers on other backends: PSP audio mixed at 44.1 kHz in float and resampled to the device's 48 kHz, 32-bit float frames to the hardware. The audio latency setting is ignored by this backend (fixed 256-sample frames), and there is no device selection beyond Auto.

### Pads
Every connected pad is merged into player 1, so any pad drives the UI and the game the same way (and vibration goes to all of them).

### Ad hoc multiplayer
The adhoc code is portable and xsdk provides BSD sockets, so ad hoc should work on the console, but it has not been tested yet. Public adhoc servers such as socom.cc exist for it (191 players were online when checked on 2026-12-22), and the adhoc server address can be typed with the pad through PPSSPP's built-in text editor. What is still missing is UPnP (not in xsdk) and a test with a real peer.

## Summary

| Area | Total | Available | Partial | To do | N/A |
|---|---|---|---|---|---|
| General and user interface | 113 | 84 | 10 |  | 19 |
| Graphics | 66 | 33 | 9 | 3 | 21 |
| Audio | 24 | 15 | 3 |  | 6 |
| Controls | 47 | 19 | 2 |  | 26 |
| Networking | 29 | 25 | 2 | 2 |  |
| System parameters (PSP settings) | 36 | 35 |  |  | 1 |
| RetroAchievements | 19 |  |  | 19 |  |
| Display layout | 16 | 11 |  |  | 5 |
| CPU | 10 | 10 |  |  |  |
| Debugger | 22 | 22 |  |  |  |
| Theme | 1 | 1 |  |  |  |
| JIT | 1 | 1 |  |  |  |
| Upgrade | 3 |  |  |  | 3 |
| VR | 17 |  |  |  | 17 |
| Touch controls | 9 |  |  |  | 9 |

Not in the tables: 66 touch-button customization entries (`fcomboNX` and friends), which only configure on-screen touch buttons - N/A.

## General and user interface

| Option | Status | Notes |
|---|---|---|
| CheckForNewVersion | N/A | No HTTPS on this port (System_GetPropertyBool SYSPROP_SUPPORTS_HTTPS is false), so no update check |
| Wow64WarningDismissed | N/A | Windows-only warning |
| DiscordRichPresence | N/A | No Discord client on the console |
| RightAnalogUp | Available | The right stick maps to the touch analog |
| RightAnalogDown | Available | The right stick maps to the touch analog |
| RightAnalogLeft | Available | The right stick maps to the touch analog |
| RightAnalogRight | Available | The right stick maps to the touch analog |
| RightAnalogPress | Available | The right stick maps to the touch analog |
| RightAnalogCustom | Available | The right stick maps to the touch analog |
| RightAnalogDisableDiagonal | Available | The right stick maps to the touch analog |
| TouchGliding | N/A | No touch screen |
| ReportingHost | N/A | No crash reporting backend |
| CacheFullIsoInRam | N/A | 512 MB console RAM; a full ISO does not fit |
| AutoUpgradeFirmware | N/A | No network firmware updater |
| RemoteISOPort | Partial | Network share is plausible, not yet tried on console |
| LastRemoteISOServer | Partial | Network share is plausible, not yet tried on console |
| LastRemoteISOPort | Partial | Network share is plausible, not yet tried on console |
| RemoteISOManualConfig | Partial | Network share is plausible, not yet tried on console |
| RemoteShareOnStartup | Partial | Network share is plausible, not yet tried on console |
| RemoteISOSubdir | Partial | Network share is plausible, not yet tried on console |
| RemoteDebuggerOnStartup | Available | The WebSocket debugger runs on the console |
| RemoteDebuggerLocal | Available | The WebSocket debugger runs on the console |
| RemoteTab | Partial | Remote ISO sharing untested |
| RemoteISOSharedDir | Partial | Remote ISO sharing untested |
| RemoteISOShareType | Partial | Remote ISO sharing untested |
| TopMost | N/A | No window on a console |
| PauseOnLostFocus | N/A | No focus loss on a console |
| WindowX | N/A | No window on a console |
| WindowY | N/A | No window on a console |
| WindowWidth | N/A | No window on a console |
| WindowHeight | N/A | No window on a console |
| WindowSizeState | N/A | No window on a console |
| ShrinkIfWindowSmall | N/A | No window on a console |
| PauseWhenMinimized | N/A | No window to minimize |
| FullscreenOnDoubleclick | N/A | No window on a console |
| ShowMenuBar | N/A | No window on a console |
| UIScaleFactor | Partial | The UI renders at a fixed 1280x720 |
| VulkanDisableImplicitLayers | N/A | No Vulkan loader layers |
| FirstRun, RunCount, Enable Logging, FileLogging, AutoRun, IgnoreBadMemAccess, EnableFPUExceptionTraps, CurrentDirectory, ShowDebuggerOnLoad, ShowImDebugger, Language, ForceLagSync2, UISound, UISoundTheme, HomeScreenStyle, GameBootAnimation, DisableHTTPS, AutoLoadSaveState, EnableCheats, EnablePlugins, EnableFileHandlerPlugins, CwCheatRefreshRate, CwCheatScrollPosition, GameListScrollPosition, HomebrewScrollPosition, RemoteScrollPosition, DebugOverlay, DefaultTab, DisableHLEFlags, ForceEnableHLEFlags, ScreenshotMode, ScreenshotsAsPNG, DumpFrames, DumpVideoOutput, DumpAudio, ShowSaveLoadIndicator, SaveLoadResetsAVdumping, StateSlot, EnableStateUndo, ConfirmLoadState, StateLoadUndoGame, StateUndoLastSaveGame, StateUndoLastSaveSlot, RewindSnapshotInterval, SaveStateSlotCount, ReportAccurateFreeStorageSpace, ShowRegionOnGameIcon, ShowIDOnGameIcon, GameGridScale, GameListScale, GridView4, GameBrowserView1, GameBrowserView2, GameBrowserView3, GameBrowserView4, AutoSaveSymbolMap, CompressSymbols, CSOPreset, PackKeepOriginal, AskForExitConfirmationAfterSeconds, ScreenRotation, BackgroundAnimation, TransparentBackground, UITint, UISaturation, SettingsCurrentTab, PauseExitsEmulator, PauseMenuExitsEmulator, DumpFileTypes, MemStickInserted, LoadPlugins, NotificationPos, IgnoreCompatSettings, RunBehindPauseMenu, ShowGPOLEDs | Available | |

## Graphics

| Option | Status | Notes |
|---|---|---|
| GraphicsBackend | Partial | Only the Vulkan4Xenon backend is built |
| ExternalDisplay | N/A | No external display support |
| CustomDriver | N/A | No GPU driver loading on the console |
| AdrenoDriverVars | N/A | Not an Adreno device |
| DisabledGraphicsBackends | N/A | Only one backend |
| VulkanDevice | N/A | One device |
| D3D11Device | N/A | No D3D11 |
| CameraDevice | N/A | No camera support |
| CameraMirrorHorizontal | N/A | No camera support |
| AndroidFramerateMode | N/A | Not Android |
| SkipBufferEffects | Available | Switches buffered rendering, as on other backends |
| DepthRasterMode | Available | The V4X depth rasterizer exists |
| SoftwareRenderer | Partial | The software renderer builds, but is far too slow to use on Xenon |
| SoftwareDisableDithering | Partial | Only meaningful with the software renderer |
| HardwareTransformDebug | Available | Debug-only override |
| InternalResolution | Available | eDRAM (10 MB) caps the higher scales |
| AndroidHwScale | N/A | Not Android |
| FrameSkip | Available | Skips GPU submission; the GE still processes every draw |
| AutoFrameSkip | Available | Skips GPU submission; the GE still processes every draw |
| StereoRendering | N/A | VR-only |
| StereoToMonoShader | N/A | VR-only |
| AnisotropyLevel | To do | V4X reports no anisotropic support yet |
| MultiSampleLevel | To do | V4X reports no MSAA levels yet |
| VertexDecJit | To do | No PPC vertex decoder JIT yet (Xbox360/FINDINGS.md) |
| FullScreen | N/A | Always fullscreen |
| FullScreenExclusive | N/A | Always fullscreen |
| FullScreenMulti | N/A | Always fullscreen |
| AppSwitchMode | N/A | No app switching |
| SustainedPerformanceMode | N/A | Not Android |
| TexScalingLevel | Partial | CPU texture scaling works; hardware scaling depends on the V4X texture path |
| TexScalingType | Partial | CPU texture scaling works; hardware scaling depends on the V4X texture path |
| TexDeposterize | Partial | CPU texture scaling works; hardware scaling depends on the V4X texture path |
| TexHardwareScaling | Partial | Depends on the V4X texture path |
| VerticalSync | N/A | Presentation is fixed FIFO |
| LowLatencyPresent | N/A | Presentation is fixed FIFO |
| InflightFrames | Partial | The V4X present path is fixed |
| MultiThreading | Partial | The port runs the PSP CPU loop inline on the main thread |
| GpuLogProfiler | N/A | Desktop GPU profiler |
| DisplayRefreshRate | N/A | Fixed 60 Hz |
| iShowStatusFlags, VendorBugChecksEnabled, TextureFiltering, Smart2DTexFiltering, HighQualityDepth, FrameRate, FrameRate2, AnalogFrameRate, AltSpeedPercent, AltSpeedPercent2, AnalogAltSpeedPercent, RestartRequired, DisplayCropTo16x9, ReplaceTextures, SaveNewTextures, IgnoreTextureFilenames, ReplacementTextureLoadSpeed, BloomHack, TextureShader, ShaderChainRequires60FPS, SkipGPUReadbackMode, GfxDebugOutput, LogFrameDrops, RenderDuplicateFrames, LimitFrameRateTo30, ShaderCache, UberShaderVertex | Available | |

## Audio

| Option | Status | Notes |
|---|---|---|
| AndroidAudioBackend | N/A | Not Android |
| AndroidAudioMMap | N/A | Not Android |
| AudioBufferSize | Partial | The xsdk backend uses fixed 256-sample frames |
| AudioDevice | Partial | Only "Auto": the xsdk backend enumerates no devices |
| MicDevice | N/A | No microphone support |
| AutoAudioDevice | Partial | Only "Auto" |
| AudioMixWithOthers | N/A | No other apps mixing |
| AudioRespectSilentMode | N/A | Not mobile |
| MuteOnLostFocus | N/A | No focus loss on a console |
| Enable, ExtraAudioBuffering, FillAudioGaps, AudioSyncMode, GlobalVolume, ReverbVolume, AchievementSoundVolume, GameVolume, ReverbRelativeVolume, AltSpeedRelativeVolume, ReverbFilter, AchievementVolume, UIVolume, GamePreviewVolume, UseOldAtrac | Available | |

## Controls

| Option | Status | Notes |
|---|---|---|
| IgnoreWindowsKey | N/A | No Windows key |
| ShowTouchControls | N/A | No touch screen |
| GamepadOnlyFocused | N/A | No window focus |
| UseMouse | N/A | No mouse |
| ConfineMap | N/A | No mouse |
| MouseSensitivity | N/A | No mouse |
| MouseSmoothing | N/A | No mouse |
| MouseWheelUpDelayMs | N/A | No mouse |
| AllowHIDInput | Partial | XInput pads only |
| AllowDInput | Partial | XInput pads only |
| TiltBaseAngleY, TiltInvertX, TiltInvertY, TiltSensitivityX, TiltSensitivityY, TiltAnalogDeadzoneRadius, TiltInverseDeadzone, TiltCircularDeadzone, TiltInputType, TiltInputEnabled, TiltUseGyro, TouchButtonStyle, TouchButtonOpacity, TouchButtonHideSeconds, AutoCenterTouchAnalog, StickyTouchDPad, TouchSnapToGrid, TouchSnapGridSize | N/A | No tilt/gyro sensor, no touch screen |
| HapticFeedback, KeyMapping, DisableDpadDiagonals, AnalogDeadzone, AnalogInverseDeadzone, AnalogSensitivity, AnalogIsCircular, AnalogAutoRotSpeed, AnalogDeadzoneShape, AnalogAxialDeadzone, AnalogResponseCurve, AnalogLimiterDeadzone, AnalogTriggerThreshold, AnalogStickThreshold, AllowMappingCombos, StrictComboOrder, SystemControls, RapidFileInterval, AllowXInput | Available | |

## Networking

| Option | Status | Notes |
|---|---|---|
| EnableWlan | Available | xsdk provides BSD sockets; needs a console test |
| EnableAdhocServer | Available | Needs a console test with a peer |
| proAdhocServer | Available | Typed with the pad through the built-in text editor |
| EnableUPnP | To do | No UPnP in the xsdk network stack |
| UPnPUseOriginalPort | To do | No UPnP in the xsdk network stack |
| InfrastructureUsername | Available | Typed with the pad through the built-in text editor |
| AdhocServerListUrl | Partial | The default is plain HTTP and works; HTTPS URLs need TLS |
| EnableNetworkChat | Partial | Typed with the pad through the built-in text editor |
| AdhocServerRelayMode, AdhocUseUdp, AdhocRelayModeEnetPdpReliable, AdhocServerShowPlayerPorts, PortOffset, PrimaryDNSServer, AdhocSimDelayMs, AdhocSimJitterMs, AdhocSimLossPercent, MinTimeout, ForcedFirstConnect, InfrastructureAutoDNS, AllowSavestateWhileConnected, AllowSpeedControlWhileConnected, DontDownloadInfraJson, proAdhocServerList, RelayAdhocServerList, ChatButtonPosition, ChatScreenPosition, ChatTimestamps, EnableQuickChat | Available | |

## System parameters (PSP settings)

| Option | Status | Notes |
|---|---|---|
| BypassOSKWithKeyboard | N/A | No keyboard |
| PSPModel, PSPFirmwareVersion, SceRegCategoryVersion, NickName, MacAddress, GameLanguage, ParamTimeFormat, ParamDateFormat, TimeZone, TimeZoneArea, DayLightSavings, ButtonPreference, LockParentalLevel, WlanAdhocChannel, WlanPowerSave, EncryptSave, VshUmdAutoboot, XmbThemeType, XmbThemeColorMode, XmbThemeWallpaperMode, XmbThemeSystemColor, XmbThemeCustomThemeMode, XmbVideoMenuLanguage, XmbVideoAudioLanguage, XmbVideoSubtitleLanguage, XmbVideoAppendedVolume, XmbVideoLRButtonEnable, XmbVideoListPlayMode, XmbVideoTitleDisplayMode, XmbPhotoSlideshowSpeed, XmbCharsetOem, XmbCharsetAnsi, XmbLockPassword, MemStickSize, FuseID | Available | |

## RetroAchievements

| Option | Status | Notes |
|---|---|---|
| AchievementsEnable | To do | Needs HTTPS (no TLS on this port) and a sign-in; everything else here waits on that |
| AchievementsEnableRAIntegration | To do |  |
| AchievementsChallengeMode | To do |  |
| AchievementsEncoreMode | To do |  |
| AchievementsUnofficial | To do |  |
| AchievementsLogBadMemReads | To do |  |
| AchievementsSaveStateInHardcoreMode | To do |  |
| AchievementsToken | To do |  |
| AchievementsUserName | To do |  |
| AchievementsHost | To do |  |
| AchievementsSoundEffects | To do |  |
| AchievementsUnlockAudioFile | To do |  |
| AchievementsLeaderboardSubmitAudioFile | To do |  |
| AchievementsLeaderboardTrackerPos | To do |  |
| AchievementsLeaderboardStartedOrFailedPos | To do |  |
| AchievementsLeaderboardSubmittedPos | To do |  |
| AchievementsProgressPos | To do |  |
| AchievementsChallengePos | To do |  |
| AchievementsUnlockedPos | To do |  |

## Display layout

| Option | Status | Notes |
|---|---|---|
| EnableCardboardVR | N/A | No VR |
| CardboardScreenSize | N/A | No VR |
| CardboardXShift | N/A | No VR |
| CardboardYShift | N/A | No VR |
| ImmersiveMode | N/A | Not Android |
| BufferFiltering, DisplayStretch, DisplayOffsetX, DisplayOffsetY, DisplayScale, DisplayIntegerScale, DisplayAspectRatio, IgnoreScreenInsets, Overlay, InternalScreenRotation, RotateControlsWithScreen | Available | |

## CPU

| Option | Status | Notes |
|---|---|---|
| CPUCore, SeparateSASThread, IOTimingMethod, FastMemoryAccess, EmulateMediaEngine, FunctionReplacements, HideSlowWarnings, HideStateWarnings, JitDisableFlags, CPUSpeed | Available | |

## Debugger

| Option | Status | Notes |
|---|---|---|
| DisasmWindowX, DisasmWindowY, DisasmWindowW, DisasmWindowH, GEWindowX, GEWindowY, GEWindowW, GEWindowH, GEWindowTabsBL, GEWindowTabsBR, GEWindowTabsTR, ConsoleWindowX, ConsoleWindowY, FontWidth, FontHeight, ShowBottomTabTitles, ShowDeveloperMenu, SkipDeadbeefFilling, FuncHashMap, SkipFuncHashMap, MemInfoDetailed, AutoSaveLoadSymbols | Available | |

## Theme

| Option | Status | Notes |
|---|---|---|
| ThemeName | Available | |

## JIT

| Option | Status | Notes |
|---|---|---|
| DiscardRegsOnJRRA | Available | |

## Upgrade

| Option | Status | Notes |
|---|---|---|
| UpgradeMessage | N/A |  |
| UpgradeVersion | N/A |  |
| DismissedVersion | N/A |  |

## VR

| Option | Status | Notes |
|---|---|---|
| VREnable | N/A |  |
| VREnable6DoF | N/A |  |
| VREnableStereo | N/A |  |
| VRForce72Hz | N/A |  |
| VRForce | N/A |  |
| VRImmersiveMode | N/A |  |
| VRManualForceVR | N/A |  |
| VRPassthrough | N/A |  |
| VRRescaleHUD | N/A |  |
| VRCameraDistance | N/A |  |
| VRCameraHeight | N/A |  |
| VRCameraSide | N/A |  |
| VRCameraPitch | N/A |  |
| VRCanvasDistance | N/A |  |
| VRCanvas3DDistance | N/A |  |
| VRFieldOfView | N/A |  |
| VRHeadUpDisplayScale | N/A |  |

## Touch controls

| Option | Status | Notes |
|---|---|---|
| ShowTouchCross | N/A |  |
| ShowTouchCircle | N/A |  |
| ShowTouchSquare | N/A |  |
| ShowTouchTriangle | N/A |  |
| ActionButtonSpacing2 | N/A |  |
| DPadSpacing | N/A |  |
| LeftStickHeadScale | N/A |  |
| RightStickHeadScale | N/A |  |
| HideStickBackground | N/A |  |

