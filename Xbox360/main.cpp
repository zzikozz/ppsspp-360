#include "ppsspp_config.h"

#if PPSSPP_PLATFORM(XBOX360)

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

extern "C" {
#include <xsdk/kernel.h>
#include <xsdk/log.h>
#include <xsdk/system.h>
}

void XboxAudioInit();
void XboxAudioShutdown();

#include "Common/System/Display.h"
#include "Common/System/Request.h"
#include "Common/System/System.h"
#include "Common/Log.h"
#include "Common/Log/LogManager.h"
#include "Common/File/FileUtil.h"
#include "Common/File/DirListing.h"
#include "Common/File/VFS/VFS.h"
#include "Common/File/VFS/DirectoryReader.h"
#include "Common/TimeUtil.h"
#include "Common/Thread/ThreadManager.h"
#include "Common/CPUDetect.h"
#include "Common/Math/geom2d.h"
#include "Common/Net/Resolve.h"
#include "Core/HLE/sceCtrl.h"
#include "Core/Config.h"
#include "Core/ConfigValues.h"
#include "Core/System.h"
#include "Core/Core.h"
#include "Core/CoreParameter.h"
#include "Core/CoreTiming.h"
#include "GPU/GPU.h"
#include "GPU/GPUCommon.h"
#include "GPU/Common/PresentationCommon.h"

#include "Xbox360/Xbox360Vulkan4XenonContext.h"

static Xbox360Vulkan4XenonContext *g_graphicsContext = nullptr;

std::string System_GetProperty(SystemProperty prop) {
	switch (prop) {
	case SYSPROP_NAME: return "Xbox 360";
	case SYSPROP_LANGREGION: return "en_US";
	case SYSPROP_USER_DOCUMENTS_DIR: return "game:/ppsspp";
	case SYSPROP_TEMP_DIRS: return "game:/ppsspp/tmp";
	default: return "";
	}
}

std::vector<std::string> System_GetPropertyStringVec(SystemProperty prop) {
	std::vector<std::string> result;
	if (prop == SYSPROP_TEMP_DIRS) result.push_back("game:/ppsspp/tmp");
	return result;
}

int64_t System_GetPropertyInt(SystemProperty prop) {
	switch (prop) {
	case SYSPROP_AUDIO_SAMPLE_RATE: return 48000;
	case SYSPROP_DEVICE_TYPE: return DEVICE_TYPE_TV;
	case SYSPROP_DISPLAY_XRES: return 1280;
	case SYSPROP_DISPLAY_YRES: return 720;
	default: return -1;
	}
}

float System_GetPropertyFloat(SystemProperty prop) {
	switch (prop) {
	case SYSPROP_DISPLAY_REFRESH_RATE: return 60.0f;
	case SYSPROP_DISPLAY_DPI: return 96.0f;
	case SYSPROP_DISPLAY_SAFE_INSET_LEFT: return 0.0f;
	case SYSPROP_DISPLAY_SAFE_INSET_RIGHT: return 0.0f;
	case SYSPROP_DISPLAY_SAFE_INSET_TOP: return 0.0f;
	case SYSPROP_DISPLAY_SAFE_INSET_BOTTOM: return 0.0f;
	default: return -1.0f;
	}
}

bool System_GetPropertyBool(SystemProperty prop) {
	switch (prop) {
	case SYSPROP_HAS_BACK_BUTTON: return true;
	case SYSPROP_APP_GOLD: return false;
	case SYSPROP_CAN_JIT: return true;
	case SYSPROP_SUPPORTS_OPEN_FILE_IN_EDITOR: return false;
	case SYSPROP_HAS_DEBUGGER: return false;
	case SYSPROP_SUPPORTS_PERMISSIONS: return false;
	case SYSPROP_HAS_TEXT_INPUT_DIALOG: return false;
	default: return false;
	}
}

void System_Toast(std::string_view text) { xsdk_log_write("[toast] %.*s", (int)text.size(), text.data()); }
void System_ShowKeyboard() {}
void System_Vibrate(int length_ms) { (void)length_ms; }
void System_LaunchUrl(LaunchUrlType urlType, std::string_view url) { (void)urlType; (void)url; }
void System_RunOnMainThread(std::function<void()> func) { if (func) func(); }
bool System_MakeRequest(SystemRequestType type, int requestId, const std::string &param1, const std::string &param2, int64_t param3, int64_t param4) {
	(void)type; (void)requestId; (void)param1; (void)param2; (void)param3; (void)param4;
	return false;
}
PermissionStatus System_GetPermissionStatus(SystemPermission permission) { (void)permission; return PERMISSION_STATUS_GRANTED; }
void System_AskForPermission(SystemPermission permission) { (void)permission; }

void System_Notify(SystemNotification notification) { (void)notification; }

static int CheckMallocArena(const char *stage, int frame, int slice);

static void XboxLogCallback(const LogMessage &msg, void *userdata) {
	(void)userdata;
	xsdk_log_write("[%s] %s", msg.header, msg.msg.c_str());
	// The callback runs on whichever thread logged, so this dates the damage against
	// the message just written above it.
	// Malloc-arena diagnostics disabled (per-log-call arena scan was a slowdown).
	// CheckMallocArena("after-log", -1, -1);
}

static std::string TrimIniString(const std::string &s) {
	const size_t first = s.find_first_not_of(" \t\r\n");
	if (first == std::string::npos) return "";
	const size_t last = s.find_last_not_of(" \t\r\n");
	std::string result = s.substr(first, last - first + 1);
	if (result.size() >= 2 &&
		((result.front() == '"' && result.back() == '"') || (result.front() == '\'' && result.back() == '\''))) {
		result = result.substr(1, result.size() - 2);
	}
	return result;
}

static bool ParseBootIni(const Path &iniPath, Path *outIso) {
	std::string text;
	if (!File::ReadTextFileToString(iniPath, &text)) {
		return false;
	}

	size_t pos = 0;
	while (pos < text.size()) {
		const size_t end = text.find('\n', pos);
		const std::string line = TrimIniString(text.substr(pos, end == std::string::npos ? std::string::npos : end - pos));
		pos = end == std::string::npos ? text.size() : end + 1;

		if (line.empty() || line[0] == '#' || line[0] == ';' || line[0] == '[') {
			continue;
		}

		const size_t eq = line.find('=');
		const std::string key = TrimIniString(eq == std::string::npos ? "" : line.substr(0, eq));
		const std::string value = TrimIniString(eq == std::string::npos ? line : line.substr(eq + 1));
		if (!key.empty() && key != "iso" && key != "game" && key != "path" && key != "file") {
			continue;
		}
		if (value.empty()) {
			continue;
		}

		// Accept both forward and back slashes; on console native paths use '\'.
		std::string normalized = value;
		for (char &ch : normalized) {
			if (ch == '\\') ch = '/';
		}
		const bool hasDevice = normalized.find(":/") != std::string::npos || normalized.find("://") != std::string::npos;
		const bool isAbsolute = hasDevice || (!normalized.empty() && normalized[0] == '/');

		std::vector<Path> candidates;
		if (isAbsolute) {
			candidates.push_back(Path(normalized));
		} else {
			// A bare filename: look next to boot.ini first, then the app dir, then game:/ppsspp.
			candidates.push_back(iniPath.NavigateUp() / normalized);
			candidates.push_back(File::GetExeDirectory() / normalized);
			candidates.push_back(Path("game:/ppsspp") / normalized);
			candidates.push_back(Path("game:") / normalized);
			candidates.push_back(Path(normalized));
		}

		for (const Path &candidate : candidates) {
			if (!File::Exists(candidate)) {
				xsdk_log_write("boot.ini: not found: %s", candidate.c_str());
				continue;
			}
			xsdk_log_write("boot.ini: Found ISO: %s", candidate.c_str());
			*outIso = candidate;
			return true;
		}
		xsdk_log_write("boot.ini: ISO not found for value '%s' (tried %zu location(s))", value.c_str(), candidates.size());
	}
	return false;
}

// newlib keeps its allocator state in __malloc_av_, which this build places in .data
// right next to PPSSPP's own globals, so a stray write from anywhere lands in it.
// Walking the bin heads is cheap enough to do a few times a frame, and it reports
// which stage of the loop first sees them damaged.
// Layout (from _malloc_r's own code): word 0 is the state list pointer, word 1 the
// bin bitmask, then 128 bins of {fd, bk}; every other word is a bin head inside the
// array or a chunk inside the sbrk heap.
extern "C" {
extern char __malloc_av_[];
extern char *__malloc_sbrk_base;
extern void *sbrk(intptr_t);
}

static const uint32_t kArenaBytes = 0x408;
static const int kArenaWords = (int)(kArenaBytes / 4);
static const int kArenaBinmapWord = 1;

static bool g_inArenaCheck;
static int g_lastLoggedBad = -1;
static unsigned g_wrapCalls;

static int CheckArenaReport(const char *stage, int frame, int slice, const char *op, unsigned size, uintptr_t caller) {
	// Diagnostics disabled: per-frame arena reports were a major source of slowdown.
	return 0;
	// xsdk_log_write and the report itself must not re-enter through a wrapped allocator.
	if (g_inArenaCheck) {
		return 0;
	}
	g_inArenaCheck = true;

	const char *sbrkBase = __malloc_sbrk_base;
	if (!sbrkBase || sbrkBase == (const char *)-1) {
		g_inArenaCheck = false;
		return 0;
	}
	const uint32_t heapStart = (uint32_t)(uintptr_t)sbrkBase;
	const uint32_t heapEnd = (uint32_t)(uintptr_t)sbrk(0);
	const uint32_t avStart = (uint32_t)(uintptr_t)__malloc_av_;
	const uint32_t avEnd = avStart + kArenaBytes;
	const uint32_t *arena = (const uint32_t *)__malloc_av_;

	int bad = 0;
	int firstBad = -1;
	for (int i = 0; i < kArenaWords; ++i) {
		if (i == kArenaBinmapWord) {
			continue;
		}
		const uint32_t w = arena[i];
		if (w == 0) {
			continue;
		}
		if (w >= avStart && w < avEnd) {
			continue;
		}
		if (w >= heapStart && w <= heapEnd && (w & 7) == 0) {
			continue;
		}
		if (firstBad < 0) {
			firstBad = i;
		}
		++bad;
	}

	if (bad == 0 || bad == g_lastLoggedBad) {
		g_inArenaCheck = false;
		return bad;
	}
	g_lastLoggedBad = bad;
	if (op) {
		xsdk_log_write("malloc arena damaged: %d bad word(s), first at av+0x%X = %08X (in %s(%u), caller %08X, heap %08X-%08X)",
			bad, firstBad * 4, arena[firstBad < 0 ? 0 : firstBad], op, size, (uint32_t)caller, heapStart, heapEnd);
	} else {
		xsdk_log_write("malloc arena damaged: %d bad word(s), first at av+0x%X = %08X (stage %s, frame %d, slice %d, wrappedCalls %u, heap %08X-%08X)",
			bad, firstBad * 4, arena[firstBad < 0 ? 0 : firstBad], stage, frame, slice, g_wrapCalls, heapStart, heapEnd);
	}
	const int from = firstBad > 4 ? firstBad - 4 : 0;
	for (int i = from; i < from + 8 && i < kArenaWords; ++i) {
		xsdk_log_write("  av+0x%03X = %08X", i * 4, arena[i]);
	}
	g_inArenaCheck = false;
	return bad;
}

// Exported for temporary instrumentation from other translation units.
extern "C" void PSPPCheckArena(const char *stage);

static int CheckMallocArena(const char *stage, int frame, int slice) {
	return CheckArenaReport(stage, frame, slice, nullptr, 0, 0);
}

extern "C" void PSPPCheckArena(const char *stage) {
	CheckMallocArena(stage, -1, -1);
}

// --wrap on the allocator entry points, so a write that lands between two of them is
// pinned on the caller that asked for it.
extern "C" {
void *__real_malloc(size_t size);
void __real_free(void *ptr);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *ptr, size_t size);

void *__wrap_malloc(size_t size) {
	// Malloc-arena diagnostics disabled: per-allocation scans were a major slowdown.
	const uintptr_t caller = (uintptr_t)__builtin_return_address(0);
	(void)caller;
	++g_wrapCalls;
	// CheckMallocArena("malloc-entry", -1, -1);
	void *p = __real_malloc(size);
	// CheckArenaReport(nullptr, -1, -1, "malloc", (unsigned)size, caller);
	return p;
}

void __wrap_free(void *ptr) {
	// Malloc-arena diagnostics disabled.
	const uintptr_t caller = (uintptr_t)__builtin_return_address(0);
	(void)caller;
	// CheckArenaReport(nullptr, -1, -1, "free-before", (unsigned)(uintptr_t)ptr, caller);
	__real_free(ptr);
	// CheckArenaReport(nullptr, -1, -1, "free", (unsigned)(uintptr_t)ptr, caller);
}

void *__wrap_calloc(size_t count, size_t size) {
	// Malloc-arena diagnostics disabled.
	const uintptr_t caller = (uintptr_t)__builtin_return_address(0);
	(void)caller;
	// CheckMallocArena("calloc-entry", -1, -1);
	void *p = __real_calloc(count, size);
	// CheckArenaReport(nullptr, -1, -1, "calloc", (unsigned)size, caller);
	return p;
}

void *__wrap_realloc(void *ptr, size_t size) {
	// Malloc-arena diagnostics disabled.
	const uintptr_t caller = (uintptr_t)__builtin_return_address(0);
	(void)caller;
	// CheckMallocArena("realloc-entry", -1, -1);
	void *p = __real_realloc(ptr, size);
	// CheckArenaReport(nullptr, -1, -1, "realloc", (unsigned)size, caller);
	return p;
}
}

static Path FindIso() {
	const char *iniCandidates[] = {
		"game:/ppsspp/boot.ini",
		"game:/boot.ini",
	};
	for (const char *ini : iniCandidates) {
		Path iniPath(ini);
		if (!File::Exists(iniPath)) {
			continue;
		}
		xsdk_log_write("Reading boot.ini: %s", ini);
		Path fromIni;
		if (ParseBootIni(iniPath, &fromIni)) {
			return fromIni;
		}
		xsdk_log_write("boot.ini had no valid ISO path, falling back");
	}

	const char *candidates[] = {
		"game:/ppsspp/psp-sh.iso",
		"game:/psp-sh.iso",
		"game:/ppsspp/ISO/psp-sh.iso",
		"game:/ISO/psp-sh.iso",
		"game:/ppsspp/iso/psp-sh.iso",
		"game:/ppsspp.iso",
	};
	for (const char *c : candidates) {
		if (File::Exists(Path(c))) {
			xsdk_log_write("Found ISO: %s", c);
			return Path(c);
		}
	}

	// Last resort: scan the usual directories for any ISO/PBP/CSO image.
	const Path exeDir = File::GetExeDirectory();
	xsdk_log_write("game root (GetExeDirectory): %s", exeDir.c_str());
	xsdk_log_write("memStick dir (game:/ppsspp): %s", Path("game:/ppsspp").c_str());
	const std::vector<Path> scanDirs = {
		Path("game:/ppsspp"), Path("game:"), Path("game:/ppsspp/ISO"), Path("game:/ISO"),
		exeDir, exeDir / "ppsspp", exeDir / "ppsspp" / "ISO", exeDir / "ISO",
	};
	const char *scanExts[] = { "iso", "pbp", "cso", "chd", "zip", "elf" };
	for (const Path &dir : scanDirs) {
		for (const char *ext : scanExts) {
			std::vector<File::FileInfo> listing;
			if (!File::GetFilesInDir(dir, &listing, ext)) {
				continue;
			}
			for (const File::FileInfo &info : listing) {
				if (info.isDirectory || !info.exists) {
					continue;
				}
				xsdk_log_write("Found ISO by scan: %s", info.fullName.c_str());
				return info.fullName;
			}
		}
	}

	xsdk_log_write("No ISO found in known locations (tried game:/ppsspp/psp-sh.iso etc.)");
	return Path("game:/ppsspp/psp-sh.iso");
}

// Pad 1 (user index 0) is the only controller PSP games read. Poll it each
// frame and push the state straight into sceCtrl, like the headless/libretro
// frontends do - there is no ScreenManager in this build, so NativeKey/NativeAxis
// cannot be used here.
struct XbPadMap { uint16_t xb; u32 psp; };
static const XbPadMap kPadMap[] = {
	{ INPUT_GAMEPAD_A, CTRL_CROSS },
	{ INPUT_GAMEPAD_B, CTRL_CIRCLE },
	{ INPUT_GAMEPAD_X, CTRL_SQUARE },
	{ INPUT_GAMEPAD_Y, CTRL_TRIANGLE },
	{ INPUT_GAMEPAD_DPAD_UP, CTRL_UP },
	{ INPUT_GAMEPAD_DPAD_DOWN, CTRL_DOWN },
	{ INPUT_GAMEPAD_DPAD_LEFT, CTRL_LEFT },
	{ INPUT_GAMEPAD_DPAD_RIGHT, CTRL_RIGHT },
	{ INPUT_GAMEPAD_START, CTRL_START },
	{ INPUT_GAMEPAD_BACK, CTRL_SELECT },
	{ INPUT_GAMEPAD_LEFT_SHOULDER, CTRL_LTRIGGER },
	{ INPUT_GAMEPAD_RIGHT_SHOULDER, CTRL_RTRIGGER },
	{ INPUT_GAMEPAD_LEFT_THUMB, CTRL_L3 },
	{ INPUT_GAMEPAD_RIGHT_THUMB, CTRL_R3 },
	{ INPUT_GAMEPAD_GUIDE, CTRL_HOME },
};

static u32 g_prevPadButtons = 0;
static double g_lastRumble = 0.0;

static void PollXboxPad() {
	INPUT_STATE state = {};
	uint32_t result = 0x48F;  // 0x48F = device not connected
	int pad = 0;
	bool gotState = false;
	// Check all four user slots; Xenia/hardware may bind the keyboard/pad to any.
	for (uint32_t user = 0; user < 4; user++) {
		result = XamInputGetState(user, 0, &state);
		if (result == ERROR_SUCCESS) { gotState = true; pad = (int)user; break; }
	}

	if (!gotState) {
		{
			static bool loggedFail = false;
			if (!loggedFail) {
				loggedFail = true;
				xsdk_log_write("V4X: no pad in any slot (last=%08x); a controller or Xenia keyboard mapping is needed", (unsigned)result);
			}
		}
		if (g_prevPadButtons) {
			__CtrlUpdateButtons(0, g_prevPadButtons);
			__CtrlSetAnalogXY(0, 0.0f, 0.0f);
			g_prevPadButtons = 0;
		}
		return;
	}
	{
		static bool logged = false;
		if (!logged) {
			logged = true;
			xsdk_log_write("V4X: pad %d connected, packet=%u buttons=%04x",
				pad, state.packet_number, state.gamepad.buttons);
		}
	}

	u32 buttons = 0;
	for (const XbPadMap &m : kPadMap) {
		if (state.gamepad.buttons & m.xb)
			buttons |= m.psp;
	}
	__CtrlUpdateButtons(buttons, g_prevPadButtons & ~buttons);
	g_prevPadButtons = buttons;
	__CtrlSetAnalogXY(0, (float)state.gamepad.thumb_lx / 32767.0f, (float)state.gamepad.thumb_ly / 32767.0f);

	const double now = time_now_d() * 1000.0;
	if (now - g_lastRumble >= 16.0) {
		g_lastRumble = now;
		INPUT_VIBRATION vib = {};
		vib.left_motor_speed = sceCtrlGetLeftVibration();
		vib.right_motor_speed = sceCtrlGetRightVibration();
		XamInputSetState((uint32_t)pad, 0, &vib);
	}
}

int main(int argc, char *argv[]) {
	(void)argc; (void)argv;
	xsdk_log_write("PPSSPP Xbox360 (xsdk+vulkan4xenon) core boot starting");

	TimeInit();
	g_Config.Init();

	g_logManager.Init(&g_Config.bEnableLogging);
	g_Config.bEnableLogging = true;
	g_logManager.SetAllLogLevels(LogLevel::LWARNING);
	g_logManager.AddExternalLogCallback(XboxLogCallback, nullptr);
	// Also emit every xsdk log line (incl. our V4X diagnostics and the PPSSPP
	// logger via XboxLogCallback) to DbgPrint for the kernel debugger / Xenia log.
	xsdk_log_set_dbgprint(false);

	net::Init();

	g_Config.RestoreDefaults(RestoreSettingsBits::SETTINGS | RestoreSettingsBits::CONTROLS | RestoreSettingsBits::RECENT, false);
	g_Config.RestoreDefaults(RestoreSettingsBits::SETTINGS, false);

	g_threadManager.Init(cpu_info.num_cores, cpu_info.logical_cpu_count);

	File::CreateDir(Path("game:/ppsspp"));
	File::CreateDir(Path("game:/ppsspp/tmp"));
	File::CreateDir(Path("game:/ppsspp/PSP"));
	File::CreateDir(Path("game:/ppsspp/PSP/SAVEDATA"));
	g_Config.memStickDirectory = Path("game:/ppsspp");
	CreateSysDirectories();

	// The built assets (incl. firmware PGF fonts used by the game's menus) are
	// shipped next to the XEX, i.e. game:/assets, not inside the memstick dir.
	if (File::Exists(Path("game:/assets/flash0"))) {
		g_VFS.Register("", new DirectoryReader(Path("game:/assets")));
	} else if (File::Exists(Path("game:/ppsspp/assets/flash0"))) {
		g_VFS.Register("", new DirectoryReader(Path("game:/ppsspp/assets")));
	}

	// Deterministic headless-style config.
	g_Config.bEnableSound = true;
	// This port implements the classic pitch resampler path in Xbox360/audio.cpp.
	g_Config.iAudioPlaybackMode = (int)AudioSyncMode::CLASSIC_PITCH;
	g_Config.bFirstRun = false;
	g_Config.bIgnoreBadMemAccess = false;
	g_Config.bAutoSaveSymbolMap = false;
	g_Config.bSoftwareRendering = false;
	g_Config.bFuncReplacements = true;
	g_Config.bVertexDecoderJit = false;
	g_Config.bHighQualityDepth = true;
	g_Config.bMemStickInserted = true;
	g_Config.iMemStickSizeGB = 16;
	g_Config.bEnableWlan = true;
	g_Config.sMACAddress = "12:34:56:78:9A:BC";
	g_Config.iFirmwareVersion = PSP_DEFAULT_FIRMWARE;
	g_Config.iPSPModel = PSP_MODEL_SLIM;
	g_Config.bAutoUpgradeFirmware = false;
	g_Config.iInternalResolution = 1;
	g_Config.bSkipDeadbeefFilling = false;

	g_display.pixel_xres = 1280;
	g_display.pixel_yres = 720;
	g_display.dp_xres = 1280;
	g_display.dp_yres = 720;
	g_display.pixel_in_dps_x = 1.0f;
	g_display.pixel_in_dps_y = 1.0f;
	g_display.dpi_scale_x = 1.0f;
	g_display.dpi_scale_y = 1.0f;
	// Stretch PSP 480x272 output to fill 720p backbuffer on Xbox 360.
	g_Config.displayLayoutLandscape.bDisplayStretch = true;
	g_Config.displayLayoutLandscape.bDisplayIntegerScale = false;
	g_Config.displayLayoutLandscape.fDisplayScale = 1.0f;
	g_Config.displayLayoutLandscape.fDisplayOffsetX = 0.5f;
	g_Config.displayLayoutLandscape.fDisplayOffsetY = 0.5f;
	((DisplayLayoutConfig &)g_Config.displayLayoutPortrait).bDisplayStretch = true;

	g_graphicsContext = new Xbox360Vulkan4XenonContext();
	std::string gfxError;
	if (!g_graphicsContext->InitFromRenderThread(&gfxError)) {
		xsdk_log_write("Graphics init failed: %s (continuing headless)", gfxError.c_str());
		delete g_graphicsContext;
		g_graphicsContext = nullptr;
	}

	Path iso = FindIso();

	CoreParameter coreParam;
	coreParam.cpuCore = CPUCore::JIT;
	coreParam.gpuCore = GPUCORE_VULKAN4XENON;
	coreParam.graphicsContext = g_graphicsContext;
	coreParam.enableSound = true;
	coreParam.startBreak = false;
	coreParam.headLess = false;
	coreParam.bootFromState = false;
	coreParam.dumpCompat = false;
	coreParam.loadGameConfigs = false;
	coreParam.renderScaleFactor = 1;
	coreParam.renderWidth = 480;
	coreParam.renderHeight = 272;
	// The presentation quad is drawn at PSP_CoreParameter().pixelWidth/Height into the
	// swapchain. The xsdk present buffers are 1280x720; using 480x272 here only paints
	// a small corner of the front buffer and leaves the rest at its initial blue fill.
	coreParam.pixelWidth = 1280;
	coreParam.pixelHeight = 720;
	coreParam.bUseVertexDecoderJit = false;
	coreParam.fastForward = false;
	coreParam.fileToStart = iso;

	xsdk_log_write("Booting ISO: %s (cpuCore=%d gpuCore=%d)", coreParam.fileToStart.c_str(), (int)coreParam.cpuCore, (int)coreParam.gpuCore);

	if (!PSP_InitStart(coreParam)) {
		xsdk_log_write("PSP_InitStart failed");
		g_graphicsContext->Shutdown();
		delete g_graphicsContext;
		g_graphicsContext = nullptr;
		return 1;
	}

	std::string bootError;
	while (PSP_InitUpdate(&bootError) == BootState::Booting) {
		sleep_ms(1, "xbox360-boot");
	}

	if (!PSP_IsInited()) {
		xsdk_log_write("Boot FAILED: %s", bootError.c_str());
		PSP_Shutdown(true);
		g_graphicsContext->Shutdown();
		delete g_graphicsContext;
		g_graphicsContext = nullptr;
		xsdk_log_write("PPSSPP Xbox360 boot-fail exit");
		return 1;
	}

	XboxAudioInit();

	xsdk_log_write("Boot complete. Entering run loop.");

	System_Notify(SystemNotification::BOOT_DONE);
	PSP_UpdateDebugStats(false);

	coreState = CORE_RUNNING_CPU;
	const DisplayLayoutConfig displayConfig = g_Config.GetDisplayLayoutConfig(DeviceOrientation::Landscape);
	DisplayLayoutConfig dc = displayConfig;
	dc.bDisplayStretch = true;
	dc.bDisplayIntegerScale = false;
	dc.fDisplayScale = 1.0f;
	dc.fDisplayOffsetX = 0.5f;
	dc.fDisplayOffsetY = 0.5f;
	dc.fDisplayAspectRatio = (1280.0f / 720.0f) / (480.0f / 272.0f);
	if (gpu) {
		gpu->BeginHostFrame(dc);
	}
	if (g_graphicsContext) g_graphicsContext->BeginFrame();
	xsdk_log_write("V4X: main loop using per-frame present copy (host frame + gpu copy + EndFrame)");
	const int kMaxFrames = 2000000;
	const int blockTicks = (int)usToCycles(1000000 / 60);
	int frameCount = 0;
	int loopGuard = 0;
	const int kMaxLoopGuard = 20000000;
	xsdk_log_write("V4X: run loop enter frameCount=%d loopGuard=%d coreState=%d", frameCount, loopGuard, (int)coreState);
	xsdk_log_write("malloc arena at %08X, heap base %08X, brk %08X",
		(uint32_t)(uintptr_t)__malloc_av_, (uint32_t)(uintptr_t)__malloc_sbrk_base, (uint32_t)(uintptr_t)sbrk(0));
	// Malloc-arena diagnostics disabled (per-frame scans were a slowdown).
	// CheckMallocArena("loop-enter", 0, 0);

	while (frameCount < kMaxFrames && loopGuard < kMaxLoopGuard) {
		++loopGuard;
		// CheckMallocArena("before-run", frameCount, loopGuard);
		// Loop heartbeat / RunLoopFor tracing disabled (per-iteration logging adds slowdown).
		if (coreState == CORE_POWERDOWN || coreState == CORE_RUNTIME_ERROR) {
			xsdk_log_write("core stop: state=%d at frame %d", (int)coreState, frameCount);
			break;
		}
		if (coreState == CORE_STEPPING_CPU) {
			coreState = CORE_RUNNING_CPU;
		}
		PollXboxPad();
		PSP_RunLoopFor(blockTicks);
		// CheckMallocArena("after-run", frameCount, loopGuard);
		if (coreState != CORE_NEXTFRAME && coreState != CORE_POWERDOWN && coreState != CORE_RUNTIME_ERROR && loopGuard % 10000 == 0) {
			xsdk_log_write("V4X: forcing CORE_NEXTFRAME fallback loopGuard=%d coreState=%d", loopGuard, (int)coreState);
			coreState = CORE_NEXTFRAME;
		}
		if (coreState == CORE_NEXTFRAME) {
			if (frameCount == 0)
				xsdk_log_write("V4X: first CORE_NEXTFRAME reached");
			coreState = CORE_RUNNING_CPU;
			// Per-frame present tracing disabled (logging on Xenia adds slowdown).
			const bool tracePresent = false; (void)tracePresent;
			// Choose what to display and run the post-shader passes first: they still draw into
			// the game's own framebuffers. Only then does the swapchain pass start, so the copy
			// below lands in the image that is presented. This is the order EmuScreen uses.
			if (tracePresent) xsdk_log_write("V4X: present frame %d: PrepareCopyDisplayToOutput begin", frameCount + 1);
			if (gpu) gpu->PrepareCopyDisplayToOutput(dc);
			if (tracePresent) xsdk_log_write("V4X: present frame %d: PrepareCopyDisplayToOutput done", frameCount + 1);
			if (tracePresent) xsdk_log_write("V4X: present frame %d: EndHostFrame begin", frameCount + 1);
			if (gpu) gpu->EndHostFrame();
			if (tracePresent) xsdk_log_write("V4X: present frame %d: EndHostFrame done", frameCount + 1);
			if (tracePresent) xsdk_log_write("V4X: present frame %d: BeginFrame(present) begin", frameCount + 1);
			if (g_graphicsContext) g_graphicsContext->BeginFrame();
			if (tracePresent) xsdk_log_write("V4X: present frame %d: BeginFrame(present) done", frameCount + 1);
			if (tracePresent) xsdk_log_write("V4X: present frame %d: CopyDisplayToOutput begin", frameCount + 1);
			if (gpu) gpu->CopyDisplayToOutput(dc);
			// CheckMallocArena("after-present", frameCount, loopGuard);
			if (tracePresent) xsdk_log_write("V4X: present frame %d: CopyDisplayToOutput done", frameCount + 1);
			if (tracePresent) xsdk_log_write("V4X: present frame %d: EndFrame begin", frameCount + 1);
			if (g_graphicsContext) g_graphicsContext->EndFrame();
			// CheckMallocArena("after-EndFrame", frameCount, loopGuard);
			if (tracePresent) xsdk_log_write("V4X: present frame %d: EndFrame done", frameCount + 1);
			if (tracePresent) xsdk_log_write("V4X: present frame %d: BeginHostFrame begin", frameCount + 1);
			if (gpu) gpu->BeginHostFrame(dc);
			// CheckMallocArena("after-BeginHostFrame", frameCount, loopGuard);
			if (tracePresent) xsdk_log_write("V4X: present frame %d: BeginHostFrame done", frameCount + 1);
			if (tracePresent) xsdk_log_write("V4X: present frame %d: BeginFrame(next) begin", frameCount + 1);
			if (g_graphicsContext) g_graphicsContext->BeginFrame();
			// CheckMallocArena("after-BeginFrame", frameCount, loopGuard);
			if (tracePresent) xsdk_log_write("V4X: present frame %d: BeginFrame(next) done", frameCount + 1);
			++frameCount;
			// CheckMallocArena("after-frameCount", frameCount, loopGuard);
			if (frameCount == 1) {
				xsdk_log_write("V4X: main.cpp did EndFrame+BeginFrame for frame 1");
			}
			if (frameCount % 60 == 0 || frameCount <= 5) {
				xsdk_log_write("frame %d (emu %lld us)", frameCount, (long long)CoreTiming::GetGlobalTimeUs());
			}
		}
	}

	xsdk_log_write("Run loop ended: frames=%d guard=%d state=%d", frameCount, loopGuard, (int)coreState);
	XboxAudioShutdown();

	if (gpu) {
		gpu->EndHostFrame();
	}
	if (g_graphicsContext) g_graphicsContext->EndFrame();
	PSP_Shutdown(true);

	if (g_graphicsContext) g_graphicsContext->Shutdown();
	if (g_graphicsContext) delete g_graphicsContext;
	g_graphicsContext = nullptr;
	g_threadManager.Teardown();
	xsdk_log_write("PPSSPP Xbox360 core boot exit");
	return 0;
}

#endif