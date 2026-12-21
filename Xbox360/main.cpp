// Copyright (c) 2012- PPSSPP Project.
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.
//
// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

#include "ppsspp_config.h"

#if PPSSPP_PLATFORM(XBOX360)

// Xbox 360 frontend: the UWP (Xbox One) shell adapted to xsdk. Like
// UWP/PPSSPP_UWPMain.cpp and SDL/SDLMain.cpp, this file only owns the
// System_* platform functions, the graphics context and pad polling;
// everything else (screens, config load, audio mixing, game boot and
// present) is the shared NativeApp framework in UI/NativeApp.cpp.
//
// With no boot.ini the app opens on the logo, then the MainScreen game
// browser. If boot.ini next to the XEX (or in game:/ppsspp/) names an ISO,
// it is passed as a boot filename and NativeInit opens EmuScreen directly,
// like launching with a file argument on other platforms.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <string_view>
#include <vector>

extern "C" {
#include <xsdk/kernel.h>
#include <xsdk/log.h>
#include <xsdk/net.h>
#include <xsdk/system.h>
}

#include "Common/System/Display.h"
#include "Common/System/NativeApp.h"
#include "Common/System/Request.h"
#include "Common/System/System.h"
#include "Common/Input/InputState.h"
#include "Common/Input/KeyCodes.h"
#include "Common/Log.h"
#include "Common/Log/LogManager.h"
#include "Common/File/FileUtil.h"
#include "Common/File/DirListing.h"
#include "Common/TimeUtil.h"
#include "Common/CPUDetect.h"
#include "Core/Config.h"
#include "Core/ConfigValues.h"
#include "Core/CmdLine.h"
#include "Core/KeyMap.h"
#include "Core/System.h"
#include "UI/GameInfoCache.h"
#include "Core/HLE/sceCtrl.h"
#include "Core/WebServer.h"
#include "Core/SaveState.h"
#include "Core/Core.h"
#include "GPU/Vulkan/FixedSPIRVCache.h"
#include "GPU/Vulkan/VulkanDriverVars.h"
#include "Common/VR/PPSSPPVR.h"

#include "Xbox360/Xbox360Vulkan4XenonContext.h"

// --- Memory diagnostics (always on while chasing the psp-sh crash) ---

static void XboxLogMemoryStats(const char *tag) {
	MM_QUERY_STATISTICS_RESULT stats = {};
	stats.size = sizeof(stats);
	const NTSTATUS status = MmQueryStatistics(&stats);
	if (!NT_SUCCESS(status)) {
		xsdk_log_write("MEMSTAT %s: MmQueryStatistics failed 0x%08X", tag, (unsigned)status);
		return;
	}
	const MM_QUERY_STATISTICS_SECTION &title = stats.title;
	const MM_QUERY_STATISTICS_SECTION &system = stats.system;
	constexpr uint32_t kPage = 4096;
	xsdk_log_write("MEMSTAT %s: title avail=%u pages (%u MB) phys=%u img=%u heap=%u pool=%u stack=%u virtual=%u pt=%u cache=%u | sys avail=%u phys=%u | total=%u kern=%u",
		tag,
		title.available_pages, (unsigned)(((uint64_t)title.available_pages * kPage) >> 20),
		title.physical_pages, title.image_pages, title.heap_pages, title.pool_pages, title.stack_pages,
		title.virtual_pages, title.page_table_pages, title.cache_pages,
		system.available_pages, system.physical_pages,
		stats.total_physical_pages, stats.kernel_pages);
}

static void *XboxNewOrFail(size_t size, bool nothrow) {
	void *ptr = std::malloc(size ? size : 1);
	if (ptr) {
		if (size >= 4 * 1024 * 1024) {
			static std::atomic<unsigned> bigAllocs{0};
			const unsigned n = bigAllocs.fetch_add(1) + 1;
			if (n <= 64) {
				xsdk_log_write("BIGALLOC #%u size=%u (%u MB)", n, (unsigned)size, (unsigned)(size >> 20));
			}
		}
		return ptr;
	}
	xsdk_log_write("NEWFAIL size=%u (%u KB) nothrow=%d", (unsigned)size, (unsigned)(size >> 10), (int)nothrow);
	XboxLogMemoryStats("newfail");
	if (nothrow) {
		return nullptr;
	}
	throw std::bad_alloc();
}

void *operator new(size_t size) { return XboxNewOrFail(size, false); }
void *operator new[](size_t size) { return XboxNewOrFail(size, false); }
void *operator new(size_t size, const std::nothrow_t &) noexcept { return XboxNewOrFail(size, true); }
void *operator new[](size_t size, const std::nothrow_t &) noexcept { return XboxNewOrFail(size, true); }

static bool g_quitRequested = false;

// --- Stubs for subsystems this frontend does not compile (desktop Vulkan
// SPIR-V cache, VR, GPU debug visuals, camera). NativeApp and screens refer
// to them unguarded; the Xbox build has none of them.
void SetFixedSPIRVCachePath(const Path &, int) {}
void SaveFixedSPIRVCache() {}
const AdrenoEnvVarDef *GetAdrenoEnvVarDefs(int *count) { if (count) *count = 0; return nullptr; }
void SetVRAppMode(VRAppMode) {}
bool UpdateVRAxis(const AxisInput *, size_t) { return false; }
bool UpdateVRKeys(const KeyInput &) { return false; }
bool GetVRMouseCursorRect(int *, int *, int *, int *) { return false; }
bool IsPassthroughSupported() { return false; }
class GPUCommon;
struct FontStyle;
class UIContext;
void DrawGPUMemoryVis(UIContext *, const FontStyle &, GPUCommon *) {}
void DrawGPUProfilerVis(UIContext *, const FontStyle &, GPUCommon *) {}

// --- System_* implementation (mirrors the Xbox branch in UWP/PPSSPP_UWPMain.cpp) ---

std::string System_GetProperty(SystemProperty prop) {
	switch (prop) {
	case SYSPROP_NAME: return "Xbox 360";
	case SYSPROP_LANGREGION: return "en_US";
	case SYSPROP_USER_DOCUMENTS_DIR: return "game:/ppsspp";
	case SYSPROP_BUILD_VERSION: return PPSSPP_GIT_VERSION;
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
	case SYSPROP_DISPLAY_SAFE_INSET_LEFT:
	case SYSPROP_DISPLAY_SAFE_INSET_RIGHT:
	case SYSPROP_DISPLAY_SAFE_INSET_TOP:
	case SYSPROP_DISPLAY_SAFE_INSET_BOTTOM:
		return 0.0f;
	default: return -1.0f;
	}
}

bool System_GetPropertyBool(SystemProperty prop) {
	switch (prop) {
	// Like the UWP Xbox branch: a TV with a gamepad, no back button of its
	// own (B / Guide are regular keys), and no OS file picker, soft
	// keyboard, clipboard or URL launching - the internal browsers are used.
	case SYSPROP_HAS_BACK_BUTTON: return false;
	case SYSPROP_APP_GOLD: return false;
	case SYSPROP_CAN_JIT: return true;
	case SYSPROP_HAS_DEBUGGER: return true;
	case SYSPROP_SUPPORTS_PERMISSIONS: return false;
	case SYSPROP_HAS_TEXT_INPUT_DIALOG: return false;
	case SYSPROP_HAS_FILE_BROWSER: return false;
	case SYSPROP_HAS_FOLDER_BROWSER: return false;
	case SYSPROP_HAS_IMAGE_BROWSER: return false;
	case SYSPROP_HAS_OPEN_DIRECTORY: return false;
	case SYSPROP_HAS_TEXT_CLIPBOARD: return false;
	case SYSPROP_CAN_LAUNCH_URL: return false;
	case SYSPROP_HAS_KEYBOARD: return false;
	case SYSPROP_KEYBOARD_IS_SOFT: return false;
	case SYSPROP_SUPPORTS_HTTPS: return false;
	case SYSPROP_OK_BUTTON_LEFT: return true;
	default: return false;
	}
}

void System_Toast(std::string_view text) { xsdk_log_write("[toast] %.*s", (int)text.size(), text.data()); }
void System_ShowKeyboard() {}
void System_Vibrate(int length_ms) { (void)length_ms; }
void System_LaunchUrl(LaunchUrlType urlType, std::string_view url) { (void)urlType; (void)url; }
PermissionStatus System_GetPermissionStatus(SystemPermission permission) { (void)permission; return PERMISSION_STATUS_GRANTED; }
void System_AskForPermission(SystemPermission permission) { (void)permission; }
void System_Notify(SystemNotification notification) { (void)notification; }

// Stub, as in the UWP frontend: there are no cameras on this platform.
std::vector<std::string> System_GetCameraDeviceList() {
	return std::vector<std::string>();
}

bool System_MakeRequest(SystemRequestType type, int requestId, const std::string &param1, const std::string &param2, int64_t param3, int64_t param4) {
	(void)param1; (void)param2; (void)param3; (void)param4;
	switch (type) {
	case SystemRequestType::EXIT_APP:
		g_quitRequested = true;
		return true;
	case SystemRequestType::RESTART_APP:
		// No process restart on this frontend; exiting is handled by the shell.
		xsdk_log_write("V4XUI: restart requested (unsupported), exiting instead");
		g_quitRequested = true;
		return true;
	case SystemRequestType::BROWSE_FOR_FILE:
	case SystemRequestType::BROWSE_FOR_FILE_SAVE:
	case SystemRequestType::BROWSE_FOR_FOLDER:
	case SystemRequestType::BROWSE_FOR_IMAGE:
	case SystemRequestType::INPUT_TEXT_MODAL:
	case SystemRequestType::ASK_USERNAME_PASSWORD:
	case SystemRequestType::IAP_MAKE_PURCHASE:
	case SystemRequestType::IAP_RESTORE_PURCHASES:
		// No OS picker or keyboard dialog on xsdk; fail the request so the
		// caller falls back gracefully (internal browsers don't need these).
		g_requestManager.PostSystemFailure(requestId);
		return true;
	case SystemRequestType::NOTIFY_UI_EVENT:
	case SystemRequestType::APPLY_FULLSCREEN_STATE:
	case SystemRequestType::SET_WINDOW_TITLE:
	case SystemRequestType::SET_KEEP_SCREEN_BRIGHT:
	case SystemRequestType::GRAPHICS_BACKEND_FAILED_ALERT:
		// Nothing to do on a fullscreen TV frontend.
		return true;
	default:
		return false;
	}
}

static void XboxLogCallback(const LogMessage &msg, void *userdata) {
	(void)userdata;
	xsdk_log_write("[%s] %s", msg.header, msg.msg.c_str());
}

// --- boot.ini: explicit opt-in direct boot (see the file header) ---
// Debug flavor only (PPSSPP_TEMP_DIAG): release builds always open the UI.
#if PPSSPP_TEMP_DIAG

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
		const bool isAbsolute = normalized.find(":/") != std::string::npos || (!normalized.empty() && normalized[0] == '/');

		std::vector<Path> candidates;
		if (isAbsolute) {
			candidates.push_back(Path(normalized));
		} else {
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

static bool FindBootIso(Path *outIso) {
	const char *iniCandidates[] = {
		"game:/ppsspp/boot.ini",
		"game:/boot.ini",
	};
	for (const char *ini : iniCandidates) {
		Path iniPath(ini);
		if (!File::Exists(iniPath)) {
			continue;
		}
		xsdk_log_write("V4XUI: Reading boot.ini: %s", ini);
		if (ParseBootIni(iniPath, outIso)) {
			return true;
		}
		xsdk_log_write("V4XUI: boot.ini had no valid ISO path, opening the UI instead");
	}
	return false;
}

#endif  // PPSSPP_TEMP_DIAG (boot.ini autoboot)

// --- Pad polling: XamInputGetState translated to NativeKey/NativeAxis events.
// Mirrors Windows/XinputDevice.cpp (used by the UWP frontend) so menus, the
// ControlMapper defaults for DEVICE_ID_XINPUT_0 and in-game input all behave
// exactly like on Xbox One. ---

static const struct { int from; InputKeyCode to; } kPadMap[] = {
	{ INPUT_GAMEPAD_A,              NKCODE_BUTTON_A },
	{ INPUT_GAMEPAD_B,              NKCODE_BUTTON_B },
	{ INPUT_GAMEPAD_X,              NKCODE_BUTTON_X },
	{ INPUT_GAMEPAD_Y,              NKCODE_BUTTON_Y },
	{ INPUT_GAMEPAD_BACK,           NKCODE_BUTTON_SELECT },
	{ INPUT_GAMEPAD_START,          NKCODE_BUTTON_START },
	{ INPUT_GAMEPAD_LEFT_SHOULDER,  NKCODE_BUTTON_L1 },
	{ INPUT_GAMEPAD_RIGHT_SHOULDER, NKCODE_BUTTON_R1 },
	{ INPUT_GAMEPAD_LEFT_THUMB,     NKCODE_BUTTON_THUMBL },
	{ INPUT_GAMEPAD_RIGHT_THUMB,    NKCODE_BUTTON_THUMBR },
	{ INPUT_GAMEPAD_DPAD_UP,        NKCODE_DPAD_UP },
	{ INPUT_GAMEPAD_DPAD_DOWN,      NKCODE_DPAD_DOWN },
	{ INPUT_GAMEPAD_DPAD_LEFT,      NKCODE_DPAD_LEFT },
	{ INPUT_GAMEPAD_DPAD_RIGHT,     NKCODE_DPAD_RIGHT },
	{ INPUT_GAMEPAD_GUIDE,          NKCODE_HOME },
};

struct PadState {
	bool connected = false;
	bool loggedButtons = false; // TEMP-DIAG
	int checkDelayUpdates = 0;
	uint16_t prevButtons = 0;
	bool prevMenuCombo = false;
	float prevAxisValue[6] = {};
	uint16_t prevVibLeft = 0;
	uint16_t prevVibRight = 0;
};
static PadState g_pads[4];
static double g_prevVibrationTime = 0.0;

static void ReleaseAllPadKeys(int pad) {
	const InputDeviceID deviceId = (InputDeviceID)(DEVICE_ID_XINPUT_0 + pad);
	for (const auto &mapping : kPadMap) {
		KeyInput key{};
		key.deviceId = deviceId;
		key.flags = KeyInputFlags::UP;
		key.keyCode = mapping.to;
		NativeKey(key);
	}
	static const InputAxis allAxes[6] = {
		JOYSTICK_AXIS_X, JOYSTICK_AXIS_Y, JOYSTICK_AXIS_Z, JOYSTICK_AXIS_RZ,
		JOYSTICK_AXIS_LTRIGGER, JOYSTICK_AXIS_RTRIGGER,
	};
	for (const InputAxis axisId : allAxes) {
		AxisInput axis{};
		axis.deviceId = deviceId;
		axis.axisId = axisId;
		axis.value = 0;
		NativeAxis(&axis, 1);
	}
	g_pads[pad].prevButtons = 0;
	for (float &v : g_pads[pad].prevAxisValue) {
		v = 0;
	}
}

static void PollPads() {
	for (int pad = 0; pad < 4; pad++) {
		PadState &st = g_pads[pad];
		if (st.checkDelayUpdates-- > 0) {
			continue;
		}

		INPUT_STATE state = {};
		uint32_t result = XamInputGetState((uint32_t)pad, 0, &state);
		if (result != ERROR_SUCCESS) {
			if (st.connected) {
				xsdk_log_write("V4XUI: pad %d disconnected", pad);
				ReleaseAllPadKeys(pad);
				KeyMap::NotifyPadDisconnected((InputDeviceID)(DEVICE_ID_XINPUT_0 + pad));
				st.connected = false;
			}
			st.checkDelayUpdates = 30;
			continue;
		}

		if (!st.connected) {
			st.connected = true;
			xsdk_log_write("V4XUI: pad %d connected, packet=%u buttons=%04x", pad, state.packet_number, state.gamepad.buttons);
			KeyMap::NotifyPadConnected((InputDeviceID)(DEVICE_ID_XINPUT_0 + pad), "Xbox 360 pad");
		}
		// TEMP-DIAG: prove pad buttons reach the frontend.
#if PPSSPP_TEMP_DIAG
		if (state.gamepad.buttons && !st.loggedButtons) {
			st.loggedButtons = true;
			xsdk_log_write("V4XUI: pad %d buttons=%04x allowXInput=%d", pad, state.gamepad.buttons, (int)g_Config.bAllowXInput);
		}
#endif

		const bool sendInput = g_Config.bAllowXInput;
		if (sendInput) {
			const uint32_t buttons = state.gamepad.buttons;
			const uint32_t downMask = buttons & ~(uint32_t)st.prevButtons;
#if PPSSPP_TEMP_DIAG
			// Savestate hotkeys (debug flavor only): hold A, press X to save, B to load (current slot).
			if (pad == 0 && (buttons & INPUT_GAMEPAD_A) && Core_IsActive()) {
				auto savestateCb = [](SaveState::Status status, std::string_view message, std::string_view) {
					xsdk_log_write("V4XUI: savestate status=%d %.*s", (int)status, (int)message.size(), message.data());
				};
				if (downMask & INPUT_GAMEPAD_X) {
					const std::string prefix = SaveState::GetGamePrefix(g_paramSFO);
					xsdk_log_write("V4XUI: hotkey save slot %d", g_Config.iCurrentStateSlot);
					SaveState::SaveSlot(prefix, g_Config.iCurrentStateSlot, savestateCb);
				} else if (downMask & INPUT_GAMEPAD_B) {
					const std::string prefix = SaveState::GetGamePrefix(g_paramSFO);
					xsdk_log_write("V4XUI: hotkey load slot %d", g_Config.iCurrentStateSlot);
					SaveState::LoadSlot(prefix, g_Config.iCurrentStateSlot, savestateCb);
				}
			}
#endif
			// LT + RT + L3 + R3 opens the in-game menu. The triggers are axes, so
			// this needs the raw state here rather than a button mapping.
			if (pad == 0 && Core_IsActive()) {
				const bool combo = state.gamepad.left_trigger > 96 && state.gamepad.right_trigger > 96 &&
					(buttons & INPUT_GAMEPAD_LEFT_THUMB) && (buttons & INPUT_GAMEPAD_RIGHT_THUMB);
				if (combo && !st.prevMenuCombo) {
					KeyInput key{};
					key.deviceId = DEVICE_ID_XINPUT_0;
					key.keyCode = NKCODE_BACK;
					key.flags = KeyInputFlags::DOWN;
					NativeKey(key);
					key.flags = KeyInputFlags::UP;
					NativeKey(key);
				}
				st.prevMenuCombo = combo;
			}
			const uint32_t upMask = (~buttons) & (uint32_t)st.prevButtons;
			for (const auto &mapping : kPadMap) {
				if (downMask & (uint32_t)mapping.from) {
					KeyInput key{};
					key.deviceId = (InputDeviceID)(DEVICE_ID_XINPUT_0 + pad);
					key.flags = KeyInputFlags::DOWN;
					key.keyCode = mapping.to;
					NativeKey(key);
				}
				if (upMask & (uint32_t)mapping.from) {
					KeyInput key{};
					key.deviceId = (InputDeviceID)(DEVICE_ID_XINPUT_0 + pad);
					key.flags = KeyInputFlags::UP;
					key.keyCode = mapping.to;
					NativeKey(key);
				}
			}
			st.prevButtons = (uint16_t)buttons;
		}

		if (sendInput) {
			AxisInput axis[6];
			int axisCount = 0;
			for (int i = 0; i < 6; i++) {
				axis[i].deviceId = (InputDeviceID)(DEVICE_ID_XINPUT_0 + pad);
			}
			auto sendAxis = [&](InputAxis axisId, float value, int axisIndex) {
				if (value != st.prevAxisValue[axisIndex]) {
					st.prevAxisValue[axisIndex] = value;
					axis[axisCount].axisId = axisId;
					axis[axisCount].value = value;
					axisCount++;
				}
			};
			sendAxis(JOYSTICK_AXIS_X, (float)state.gamepad.thumb_lx / 32767.0f, 0);
			sendAxis(JOYSTICK_AXIS_Y, (float)state.gamepad.thumb_ly / 32767.0f, 1);
			sendAxis(JOYSTICK_AXIS_Z, (float)state.gamepad.thumb_rx / 32767.0f, 2);
			sendAxis(JOYSTICK_AXIS_RZ, (float)state.gamepad.thumb_ry / 32767.0f, 3);
			sendAxis(JOYSTICK_AXIS_LTRIGGER, (float)state.gamepad.left_trigger / 255.0f, 4);
			sendAxis(JOYSTICK_AXIS_RTRIGGER, (float)state.gamepad.right_trigger / 255.0f, 5);
			if (axisCount) {
				NativeAxis(axis, axisCount);
			}
		}

		// Vibration, throttled like XinputDevice::ApplyVibration. The values
		// come from the PSP side (sceCtrl) while in game, silence elsewhere.
		{
			const double now = time_now_d();
			if (now - g_prevVibrationTime < 1.0 / 64.0) {
				continue;
			}
			g_prevVibrationTime = now;
			uint16_t left = 0;
			uint16_t right = 0;
			if (PSP_IsInited() && GetUIState() == UISTATE_INGAME) {
				left = (uint16_t)sceCtrlGetLeftVibration();
				right = (uint16_t)sceCtrlGetRightVibration();
			}
			if (left != st.prevVibLeft || right != st.prevVibRight) {
				INPUT_VIBRATION vib = {};
				vib.left_motor_speed = left;
				vib.right_motor_speed = right;
				XamInputSetState((uint32_t)pad, 0, &vib);
				st.prevVibLeft = left;
				st.prevVibRight = right;
			}
		}
	}
}

// --- WebSocket debugger (Tools/wsdbg), as in the old headless-era frontend ---

static void StartWebDebugger() {
	WebServerSetLoopbackOnly(false);
	struct in_addr addr {};
	int netResult = EAGAIN;
	for (int attempt = 0; attempt < 100; attempt++) {
		netResult = xsdk_net_address(&addr);
		if (netResult == 0) {
			break;
		}
		sleep_ms(100, "xbox360-netwait");
	}
	if (netResult == 0) {
		const unsigned char *b = (const unsigned char *)&addr.s_addr;
		xsdk_log_write("V4XUI: console IP %u.%u.%u.%u", b[0], b[1], b[2], b[3]);
	} else {
		xsdk_log_write("V4XUI: network not ready after 10s (err %d), starting debugger anyway", netResult);
	}
	bool started = false;
	for (int attempt = 0; attempt < 5 && !started; attempt++) {
		if (StartWebServer(WebServerFlags::DEBUGGER) && WebServerWaitForStartup() && WebServerPort() > 0) {
			started = true;
		} else {
			sleep_ms(500, "xbox360-dbgretry");
		}
	}
	xsdk_log_write("V4XUI: ws debugger listening on port %d", WebServerPort());
}

int main(int argc, char *argv[]) {
	xsdk_log_write("PPSSPP Xbox360 (xsdk+vulkan4xenon) UI frontend starting");
	XboxLogMemoryStats("entry");
	for (int i = 0; i < 4; i++) {
		g_pads[i].checkDelayUpdates = i;
	}

	TimeInit();

	CommandLineOptions cmdLineOptions;
	switch (cmdLineOptions.Parse(argc, (const char **)argv)) {
	case CommandLineParseResult::Exit:
		return 0;
	case CommandLineParseResult::Error:
		return 1;
	default:
		break;
	}

	File::CreateDir(Path("game:/ppsspp"));
	File::CreateDir(Path("game:/ppsspp/tmp"));
	File::CreateDir(Path("game:/ppsspp/PSP"));
	File::CreateDir(Path("game:/ppsspp/PSP/SAVEDATA"));
	File::CreateDir(Path("game:/ppsspp/PSP/SYSTEM"));

	// boot.ini names an ISO to boot directly; without it, the game browser opens.
	// Debug flavor only: the release build always opens the UI.
#if PPSSPP_TEMP_DIAG
	if (cmdLineOptions.bootFilenames.empty()) {
		Path iso;
		if (FindBootIso(&iso)) {
			cmdLineOptions.bootFilenames.push_back(iso.c_str());
		}
	}
#endif

	NativeInit(argc, (const char **)argv, cmdLineOptions, "game:/ppsspp", "game:/assets", "game:/ppsspp/tmp");

#if PPSSPP_TEMP_DIAG
	// TEMP-DIAG (threading bring-up): cpu counts + a condition_variable probe.
	xsdk_log_write("V4XUI: cpu_info cores=%d logical=%d", cpu_info.num_cores, cpu_info.logical_cpu_count);
	{
		static std::mutex probeMutex;
		static std::condition_variable probeCv;
		static std::atomic<bool> probeSet{false};
		static std::atomic<bool> probeDone{false};
		std::thread probe([]() {
			std::unique_lock<std::mutex> lock(probeMutex);
			probeCv.wait(lock, []() { return probeSet.load(); });
			probeDone.store(true);
		});
		probe.detach();
		{
			std::lock_guard<std::mutex> lock(probeMutex);
			probeSet.store(true);
		}
		probeCv.notify_all();
		const double deadline = time_now_d() + 3.0;
		while (!probeDone.load() && time_now_d() < deadline) {
			sleep_ms(10, "condvar-probe");
		}
		xsdk_log_write("V4XUI: condvar probe done=%d", (int)probeDone.load());
	}
#endif

#if PPSSPP_TEMP_DIAG
	// TEMP-DIAG (VFS/assets bring-up): measure native vs VFS reads of known
	// asset files, to tell a missing game:/assets reader from bad content.
	{
		std::string nativeText;
		bool nativeOk = File::ReadTextFileToString(Path("game:/assets/langregion.ini"), &nativeText);
		size_t vfsSize = 0;
		const uint8_t *vfsData = g_VFS.ReadFile("langregion.ini", &vfsSize);
		xsdk_log_write("V4XUI: native game:/assets/langregion.ini ok=%d size=%zu", (int)nativeOk, nativeText.size());
		xsdk_log_write("V4XUI: VFS langregion.ini data=%p size=%zu first=%.40s", vfsData, vfsSize, vfsData ? (const char *)vfsData : "(null)");
		delete[] vfsData;
		size_t metaSize = 0;
		const uint8_t *metaData = g_VFS.ReadFile("font_atlas.meta", &metaSize);
		xsdk_log_write("V4XUI: VFS font_atlas.meta data=%p size=%zu", metaData, metaSize);
		delete[] metaData;
		size_t wavSize = 0;
		const uint8_t *wavData = g_VFS.ReadFile("sfx_back.wav", &wavSize);
		xsdk_log_write("V4XUI: VFS sfx_back.wav data=%p size=%zu magic=%.4s", wavData, wavSize, wavData ? (const char *)wavData : "(null)");
		delete[] wavData;
	}
#endif

	g_logManager.AddExternalLogCallback(XboxLogCallback, nullptr);
	// Also emit every xsdk log line to the kernel debugger / Xenia log.
	xsdk_log_set_dbgprint(false);
	g_Config.bEnableLogging = true;
	g_logManager.SetAllLogLevels(LogLevel::LWARNING);
	XboxLogMemoryStats("boot");

	// Safety clamp (not a force): internal resolution. Auto (0) means native
	// panel resolution on other platforms, which is far too much framebuffer
	// and bandwidth here, so map it to 1x; cap explicit choices at 2x (the
	// settings menu hides higher ones). Everything else - display layout,
	// audio sync mode, CPU core including the PPC JIT - comes from the
	// ini/settings, with Xbox 360 defaults registered in Core/Config.cpp.
	// The GPU backend stays enforced in Config.cpp (VULKAN4XENON, like
	// D3D11 on UWP), and the vertex decoder JIT has no PPC backend yet (see
	// FINDINGS.md), so EmuScreen keeps it off regardless of this config.
	if (g_Config.iInternalResolution == 0) {
		g_Config.iInternalResolution = 1;
	} else if (g_Config.iInternalResolution > 2) {
		xsdk_log_write("V4XUI: clamping iInternalResolution %d to 2 (Xbox 360 limit)", g_Config.iInternalResolution);
		g_Config.iInternalResolution = 2;
	}

	g_display.pixel_xres = 1280;
	g_display.pixel_yres = 720;
	g_display.dp_xres = 1280;
	g_display.dp_yres = 720;
	g_display.pixel_in_dps_x = 1.0f;
	g_display.pixel_in_dps_y = 1.0f;
	g_display.dpi_scale_x = 1.0f;
	g_display.dpi_scale_y = 1.0f;

	Xbox360Vulkan4XenonContext *graphicsContext = new Xbox360Vulkan4XenonContext();
	std::string gfxError;
	if (!graphicsContext->InitFromRenderThread(&gfxError)) {
		xsdk_log_write("V4XUI: Graphics init failed: %s", gfxError.c_str());
		delete graphicsContext;
		return 1;
	}

	if (!NativeInitGraphics(graphicsContext)) {
		xsdk_log_write("V4XUI: NativeInitGraphics failed");
		graphicsContext->Shutdown();
		delete graphicsContext;
		return 1;
	}
	// After NativeInit's config restore (which resets it: the AllowXInput
	// setting is only registered on Windows). Without this the pad poller
	// drops every button, UI and game alike.
	g_Config.bAllowXInput = true;
	NativeResized();

	StartWebDebugger();

	System_Notify(SystemNotification::BOOT_DONE);
	xsdk_log_write("V4XUI: entering NativeFrame loop (uiState=%d, bootFile=%s)", (int)GetUIState(),
		cmdLineOptions.bootFilenames.empty() ? "(browser)" : cmdLineOptions.bootFilenames[0].c_str());

	uint64_t frameCount = 0;
	while (!g_quitRequested) {
		PollPads();
		NativeFrame(graphicsContext);
		++frameCount;
		if (frameCount % 300 == 0) {
			char tag[32];
			snprintf(tag, sizeof(tag), "frame %llu", (unsigned long long)frameCount);
			XboxLogMemoryStats(tag);
		}
#if PPSSPP_TEMP_DIAG
		if (frameCount % 600 == 0) {
			xsdk_log_write("V4XUI: host frame %llu uiState=%d", (unsigned long long)frameCount, (int)GetUIState());
		}
		// TEMP-DIAG P0 persistence test (remove after verification): at frame
		// 1200, log the effective settings. If game:/ppsspp/p0test.marker
		// exists, consume it, change two settings and exit cleanly, so
		// NativeShutdown's config save is exercised end to end.
		if (frameCount == 1200) {
			xsdk_log_write("TEMP-DIAG P0TEST values res=%d audio=%d stretch=%d integerScale=%d scale=%.2f",
				g_Config.iInternalResolution, g_Config.iAudioPlaybackMode,
				(int)g_Config.displayLayoutLandscape.bDisplayStretch,
				(int)g_Config.displayLayoutLandscape.bDisplayIntegerScale,
				(double)g_Config.displayLayoutLandscape.fDisplayScale);
			const Path marker("game:/ppsspp/p0test.marker");
			if (File::Exists(marker)) {
				File::Delete(marker);
				g_Config.iInternalResolution = 2;
				g_Config.iAudioPlaybackMode = (int)AudioSyncMode::GRANULAR;
				xsdk_log_write("TEMP-DIAG P0TEST marker: set res=2 audio=GRANULAR, exiting cleanly");
				System_MakeRequest(SystemRequestType::EXIT_APP, 0, "", "", 0, 0);
			}
		}
#endif
	}

	xsdk_log_write("V4XUI: quit requested at host frame %llu, shutting down", (unsigned long long)frameCount);
	NativeShutdownGraphics(graphicsContext);
	graphicsContext->Shutdown();
	delete graphicsContext;

	NativeShutdown();
	xsdk_log_write("PPSSPP Xbox360 UI frontend exit");
	return 0;
}

#endif
