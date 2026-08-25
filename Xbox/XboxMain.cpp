// Headless version of PPSSPP, for testing using http://code.google.com/p/pspautotests/ .
// See headless.txt.
// To build on non-windows systems, just run CMake in the SDL directory, it will build both a normal ppsspp and the headless version.

#include <xtl.h>
#include <stdio.h>


#include "Core/Config.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/System.h"
#include "Core/HLE/sceUtility.h"
#include "Core/HLE/sceCtrl.h"
#include "Core/MIPS/MIPS.h"
#include "GPU/GPUState.h"
#include "Core/Host.h"
#include "Log.h"
#include "LogManager.h"
#include "native/input/input_state.h"
#include "native/base/NativeApp.h"
#include "native/file/ini_file.h"

#include "Compare.h"
#include "StubHost.h"
#include "XboxHost.h"
#include "InputDevice.h"
#include "XinputDevice.h"

#include "XboxOnScreenDisplay.h"
#include "XboxFpsOverlay.h"
#include "XboxLauncher.h"
#include "Gpu/Directx9/helper/global.h"

XinputDevice XInput;

// 1 megabyte
#define MB	(1024*1024)

// Add one line of text to the output buffer.
#define AddStr(a,b) (pstrOut += wsprintf( pstrOut, a, b ))

void displaymem()
{
    MEMORYSTATUS stat;
    CHAR strOut[1024], *pstrOut;

    // Get the memory status.
    GlobalMemoryStatus( &stat );

    // Setup the output string.
    pstrOut = strOut;
    AddStr( "%4u total MB of virtual memory.\n", stat.dwTotalVirtual / MB );
    AddStr( "%4u  free MB of virtual memory.\n", stat.dwAvailVirtual / MB );
    AddStr( "%4u total MB of physical memory.\n", stat.dwTotalPhys / MB );
    AddStr( "%4u  free MB of physical memory.\n", stat.dwAvailPhys / MB );
    AddStr( "%4u total MB of paging file.\n", stat.dwTotalPageFile / MB );
    AddStr( "%4u  free MB of paging file.\n", stat.dwAvailPageFile / MB );
    AddStr( "%4u  percent of memory is in use.\n", stat.dwMemoryLoad );

    // Output the string.
    OutputDebugString( strOut );
}


class PrintfLogger : public LogListener
{
public:
	void Log(LogTypes::LOG_LEVELS level, const char *msg)
	{
		switch (level)
		{
		case LogTypes::LVERBOSE:
			fprintf(stderr, "V %s", msg);
			break;
		case LogTypes::LDEBUG:
			fprintf(stderr, "D %s", msg);
			break;
		case LogTypes::LINFO:
			fprintf(stderr, "I %s", msg);
			break;
		case LogTypes::LERROR:
			fprintf(stderr, "E %s", msg);
			break;
		case LogTypes::LWARNING:
			fprintf(stderr, "W %s", msg);
			break;
		case LogTypes::LNOTICE:
		default:
			fprintf(stderr, "N %s", msg);
			break;
		}
	}
};


struct InputState;
// Temporary hack around annoying linking error.
void GL_SwapBuffers() { 
	DebugBreak();
}
void NativeUpdate(InputState &input_state) { }
void NativeRender() { }

extern InputState input_state;


static inline float curve1(float x) {
	const float deadzone = 0.15f;
	const float factor = 1.0f / (1.0f - deadzone);
	if (x > deadzone) {
		return (x - deadzone) * (x - deadzone) * factor;
	} else if (x < -0.1f) {
		return -(x + deadzone) * (x + deadzone) * factor;
	} else {
		return 0.0f;
	}
}

static inline float clamp1(float x) {
	if (x > 1.0f) return 1.0f;
	if (x < -1.0f) return -1.0f;
	return x;
}

static void UpdateInput(InputState &input) {
	input.pad_buttons = 0;
	input.pad_lstick_x = 0;
	input.pad_lstick_y = 0;
	input.pad_rstick_x = 0;
	input.pad_rstick_y = 0;

	// Update input from xinput
	XInput.UpdateState(input);

	input.pad_buttons_down = (input.pad_last_buttons ^ input.pad_buttons) & input.pad_buttons;
	input.pad_buttons_up = (input.pad_last_buttons ^ input.pad_buttons) & input.pad_last_buttons;

	// Then translate pad input into PSP pad input. Also, add in tilt.
	static const int mapping[12][2] = {
		{PAD_BUTTON_A, CTRL_CROSS},
		{PAD_BUTTON_B, CTRL_CIRCLE},
		{PAD_BUTTON_X, CTRL_SQUARE},
		{PAD_BUTTON_Y, CTRL_TRIANGLE},
		{PAD_BUTTON_UP, CTRL_UP},
		{PAD_BUTTON_DOWN, CTRL_DOWN},
		{PAD_BUTTON_LEFT, CTRL_LEFT},
		{PAD_BUTTON_RIGHT, CTRL_RIGHT},
		{PAD_BUTTON_LBUMPER, CTRL_LTRIGGER},
		{PAD_BUTTON_RBUMPER, CTRL_RTRIGGER},
		{PAD_BUTTON_START, CTRL_START},
		{PAD_BUTTON_SELECT, CTRL_SELECT},
	};

	for (int i = 0; i < 12; i++) {
		if (input.pad_buttons_down & mapping[i][0]) {
			__CtrlButtonDown(mapping[i][1]);
		}
		if (input.pad_buttons_up & mapping[i][0]) {
			__CtrlButtonUp(mapping[i][1]);
		}
	}

	float stick_x = input.pad_lstick_x;
	float stick_y = input.pad_lstick_y;
	float rightstick_x = input.pad_rstick_x;
	float rightstick_y = input.pad_rstick_y;

	// Apply tilt to left stick
	if (g_Config.bAccelerometerToAnalogHoriz) {
		// TODO: Deadzone, etc.
		stick_x += clamp1(curve1(input.acc.y) * 2.0f);
		stick_x = clamp1(stick_x);
	}

	__CtrlSetAnalogX(stick_x, 0);
	__CtrlSetAnalogY(stick_y, 0);

	__CtrlSetAnalogX(rightstick_x, 1);
	__CtrlSetAnalogY(rightstick_y, 1);

	input.pad_last_buttons = input.pad_buttons;
}


std::string System_GetProperty(SystemProperty prop) { return ""; }

bool System_InputBoxGetWString(const wchar_t *title, const std::wstring &defaultvalue, std::wstring &outvalue) { return false; }

extern bool useVsync;

// No devkit / XBDM available on this console, so there's no debugger to catch
// unhandled exceptions. This SEH filter runs before the process is killed and
// writes the exception code + faulting address to a log file we can retrieve
// over FTP afterwards. It won't catch a hard kernel-level fault (those happen
// before any of our code runs), but it will catch normal access violations,
// bad pointer derefs, etc. happening inside the emulation loop below.
static int LogCrashAndContinue(unsigned int code, struct _EXCEPTION_POINTERS *ep)
{
	FILE *f = fopen("game:\\crash_log.txt", "a");
	if (f) {
		fprintf(f, "FATAL EXCEPTION: code=0x%08X at address=0x%p\r\n",
			code, ep->ExceptionRecord->ExceptionAddress);
		fclose(f);
	}
	return EXCEPTION_EXECUTE_HANDLER;
}

static unsigned int FontBlobReadBE32(const unsigned char *p)
{
	return (p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
}

// Tuned Xbox defaults, applied to any setting missing from the ini.
// g_Config.Load() keeps ini values when present, but resets missing keys to
// the generic desktop defaults - so restore the Xbox-tuned values here.
static void ApplyConfigDefaults() {
	IniFile ini;
	ini.Load("game:\\ppsspp.ini");

	// General
	if (!ini.Exists("General", "Enable Logging")) g_Config.bEnableLogging = true;
	if (!ini.Exists("General", "FirstRun")) g_Config.bFirstRun = false;
	if (!ini.Exists("General", "IgnoreBadMemAccess")) g_Config.bIgnoreBadMemAccess = true;
	if (!ini.Exists("General", "ReportingHost")) g_Config.sReportHost = "";
	if (!ini.Exists("General", "AutoSaveSymbolMap")) g_Config.bAutoSaveSymbolMap = false;
	if (!ini.Exists("General", "NumWorkerThreads")) g_Config.iNumWorkerThreads = 5;

	// CPU
	if (!ini.Exists("CPU", "Jit")) g_Config.bJit = true;
	if (!ini.Exists("CPU", "SeparateCPUThread")) g_Config.bSeparateCPUThread = true;
	if (!ini.Exists("CPU", "SeparateIOThread")) g_Config.bSeparateIOThread = true;
	if (!ini.Exists("CPU", "FastMemoryAccess")) g_Config.bFastMemory = true;
	if (!ini.Exists("CPU", "CPUSpeed")) g_Config.iLockedCPUSpeed = 111;

	// Graphics - all HW
	if (!ini.Exists("Graphics", "ShowFPSCounter")) g_Config.iShowFPSCounter = true;
	if (!ini.Exists("Graphics", "SoftwareRendering")) g_Config.bSoftwareRendering = false;
	if (!ini.Exists("Graphics", "VertexCache")) g_Config.bVertexCache = false;
	if (!ini.Exists("Graphics", "TextureFiltering")) g_Config.iTexFiltering = 1;
	if (!ini.Exists("Graphics", "InternalResolution")) g_Config.iInternalResolution = 0;
	if (!ini.Exists("Graphics", "AnisotropyLevel")) g_Config.iAnisotropyLevel = 8;
	if (!ini.Exists("Graphics", "MipMap")) g_Config.bMipMap = false;
	if (!ini.Exists("Graphics", "TexDeposterize")) g_Config.bTexDeposterize = false;
	if (!ini.Exists("Graphics", "TexScalingLevel")) g_Config.iTexScalingLevel = 0;
	if (!ini.Exists("Graphics", "TexScalingType")) g_Config.iTexScalingType = 0;
	if (!ini.Exists("Graphics", "VSyncInterval")) g_Config.bVSync = false;
	if (!ini.Exists("Graphics", "DisableStencilTest")) g_Config.bDisableStencilTest = false;
	if (!ini.Exists("Graphics", "AlwaysDepthWrite")) g_Config.bAlwaysDepthWrite = false;
	if (!ini.Exists("Graphics", "TimerHack")) g_Config.bTimerHack = true;
	if (!ini.Exists("Graphics", "LowQualitySplineBezier")) g_Config.bLowQualitySplineBezier = false;
	if (!ini.Exists("Graphics", "PostShader")) g_Config.sPostShaderName = "Off";
	if (!ini.Exists("Graphics", "PartialStretch")) g_Config.bPartialStretch = false;
	if (!ini.Exists("Graphics", "StretchToDisplay")) g_Config.bStretchToDisplay = false;
	if (!ini.Exists("Graphics", "TrueColor")) g_Config.bTrueColor = true;
	if (!ini.Exists("Graphics", "FrameSkip")) g_Config.iFrameSkip = 0;
	if (!ini.Exists("Graphics", "FrameSkipUnthrottle")) g_Config.bFrameSkipUnthrottle = true;
	if (!ini.Exists("Graphics", "FrameRate")) g_Config.iFpsLimit = 60;
	if (!ini.Exists("Graphics", "ForceMaxEmulatedFPS")) g_Config.iForceMaxEmulatedFPS = 60;

	// Sound
	if (!ini.Exists("Sound", "VolumeBGM")) g_Config.iBGMVolume = 7;
	if (!ini.Exists("Sound", "VolumeSFX")) g_Config.iSFXVolume = 7;

	// SystemParam
	if (!ini.Exists("SystemParam", "NickName")) g_Config.sNickName = "shadow";
	if (!ini.Exists("SystemParam", "Language")) g_Config.iLanguage = PSP_SYSTEMPARAM_LANGUAGE_ENGLISH;
	if (!ini.Exists("SystemParam", "TimeFormat")) g_Config.iTimeFormat = PSP_SYSTEMPARAM_TIME_FORMAT_24HR;
	if (!ini.Exists("SystemParam", "DateFormat")) g_Config.iDateFormat = PSP_SYSTEMPARAM_DATE_FORMAT_DDMMYYYY;
	if (!ini.Exists("SystemParam", "TimeZone")) g_Config.iTimeZone = 60;
	if (!ini.Exists("SystemParam", "ButtonPreference")) g_Config.iButtonPreference = PSP_SYSTEMPARAM_BUTTON_CROSS;
	if (!ini.Exists("SystemParam", "LockParentalLevel")) g_Config.iLockParentalLevel = 9;
	if (!ini.Exists("SystemParam", "EncryptSave")) g_Config.bEncryptSave = true;
}

// The build appends the 18 PGF fonts to the end of the xex (see append_fonts.ps1).
// On first boot we extract them into game:\flash0\font\ so sceFont can find them.
// Blob layout (all big-endian, see append_fonts.ps1):
//   [font data...][entries table (name[16], u32 off, u32 size) * count][footer]
//   footer (20 bytes): u32 version, u32 count, u32 totalSize, u32 tableSize, u32 magic("PGFB")
static void InstallBundledFonts()
{
	static const char *selfPaths[] = {
		"game:\\PPSSPP360.xex",
		"game:\\PPSSPP\\PPSSPP360.xex",
		"d:\\PPSSPP360.xex",
	};

	FILE *xex = NULL;
	for (unsigned int i = 0; i < sizeof(selfPaths) / sizeof(selfPaths[0]); i++) {
		xex = fopen(selfPaths[i], "rb");
		if (xex)
			break;
	}
	if (!xex) {
		NOTICE_LOG(LOADER, "InstallBundledFonts: cannot open own xex to read bundled fonts");
		return;
	}

	fseek(xex, 0, SEEK_END);
	long fileSize = ftell(xex);
	if (fileSize < 20) {
		fclose(xex);
		return;
	}

	unsigned char footer[20];
	fseek(xex, fileSize - 20, SEEK_SET);
	if (fread(footer, 1, 20, xex) != 20) {
		fclose(xex);
		return;
	}

	unsigned int version   = FontBlobReadBE32(footer + 0);
	unsigned int count     = FontBlobReadBE32(footer + 4);
	unsigned int totalSize = FontBlobReadBE32(footer + 8);
	unsigned int tableSize = FontBlobReadBE32(footer + 12);
	unsigned int magic     = FontBlobReadBE32(footer + 16);

	if (magic != 0x50474642 || version != 1 || count == 0 || count > 64) {
		fclose(xex);
		NOTICE_LOG(LOADER, "InstallBundledFonts: no bundled font blob (magic=%08X version=%u)", magic, version);
		return;
	}
	if (totalSize > (unsigned int)fileSize || tableSize > totalSize) {
		fclose(xex);
		return;
	}

	long blobStart    = fileSize - (long)totalSize;
	long entriesStart = fileSize - 20 - (long)tableSize;

	CreateDirectoryA("game:\\flash0", NULL);
	CreateDirectoryA("game:\\flash0\\font", NULL);

	int installed = 0;
	for (unsigned int i = 0; i < count; i++) {
		unsigned char entry[24];
		if (fseek(xex, entriesStart + i * 24, SEEK_SET) != 0)
			break;
		if (fread(entry, 1, 24, xex) != 24)
			break;

		char name[17];
		memcpy(name, entry, 16);
		name[16] = 0;

		unsigned int off = FontBlobReadBE32(entry + 16);
		unsigned int sz  = FontBlobReadBE32(entry + 20);

		if (off > totalSize || sz > totalSize || off + sz > totalSize - tableSize - 20) {
			NOTICE_LOG(LOADER, "InstallBundledFonts: bad range for %s (off=%u size=%u)", name, off, sz);
			continue;
		}

		std::string dst = std::string("game:\\flash0\\font\\") + name;

		FILE *probe = fopen(dst.c_str(), "rb");
		if (probe) {
			fclose(probe); // already installed
			continue;
		}

		FILE *out = fopen(dst.c_str(), "wb");
		if (!out) {
			NOTICE_LOG(LOADER, "InstallBundledFonts: cannot create %s", dst.c_str());
			continue;
		}

		fseek(xex, blobStart + off, SEEK_SET);
		unsigned char buf[16384];
		unsigned int remaining = sz;
		bool ok = true;
		while (remaining > 0) {
			unsigned int chunk = remaining > sizeof(buf) ? (unsigned int)sizeof(buf) : remaining;
			if (fread(buf, 1, chunk, xex) != chunk) { ok = false; break; }
			if (fwrite(buf, 1, chunk, out) != chunk) { ok = false; break; }
			remaining -= chunk;
		}
		fclose(out);
		if (ok) {
			installed++;
			NOTICE_LOG(LOADER, "Installed bundled font %s (%u bytes)", name, sz);
		} else {
			DeleteFileA(dst.c_str()); // drop any partial write so it is retried next boot
			NOTICE_LOG(LOADER, "InstallBundledFonts: failed writing %s", dst.c_str());
		}
	}
	fclose(xex);
	NOTICE_LOG(LOADER, "InstallBundledFonts: %d fonts installed, %d already present", installed, (int)count - installed);
}

int main(int argc, const char* argv[])
{
	bool fullLog = true;
	bool useJit = true;
	bool autoCompare = false;
	bool useGraphics = false;
	
	const char *bootFilename = 0;
	const char *mountIso = 0;
	const char *screenshotFilename = 0;
	bool readMount = false;

	displaymem();

	DWORD launchSize = 0;
	XGetLaunchDataSize(&launchSize);

	useJit = true;
	
	bootFilename = "game:\\psp.iso";

	/*
	swap32_struct_t l;
	printf("Szir of u32_le: %d\r\n", sizeof(u32_le));
	*/
	DX9::DirectxInit(NULL);

	XboxHost *xbhost = new XboxHost();
	host = xbhost;

	std::string error_string;
	bool glWorking = host->InitGL(&error_string);

	LogManager::Init();
	LogManager::GetInstance()->ChangeFileLog("game:\\ppsspp_log.txt");

	// Paths
	g_Config.memCardDirectory = "game:\\memstick\\";
	g_Config.flash0Directory = "game:\\flash0\\";

	// Config ini - load user settings from game:\ppsspp.ini (created on first save).
	g_Config.SetDefaultPath("game:\\");
	g_Config.Load();

	// Apply the tuned Xbox defaults to anything the ini does not specify.
	ApplyConfigDefaults();

	// Settings that are always fixed on Xbox, regardless of the ini:
	g_Config.bEnableSound = true;
	g_Config.bLowLatencyAudio = false;
	g_Config.iRenderingMode = 0;  // 0 = non-buffered, 1 = buffered (see Config.h)
	g_Config.bHardwareTransform = true;
	g_Config.bSoftwareSkinning = false;
	g_Config.bFrameSkipUnthrottle = true;  // Fast-forward: skip 7/8 renders while unthrottled
	g_Config.bSeparateCPUThread = true;    // Offload emu to a dedicated thread (reference build)
	g_Config.bSeparateIOThread = true;     // Offload async I/O to a dedicated thread (reference build)

	// If no ini exists yet, create it now with all the current defaults so it
	// is present and editable immediately (also done on shutdown via Save()).
	g_Config.Save();

	InstallBundledFonts();

	// ---------------------------------------------------------------
	// Game launcher + PSP emulation (PSP restarted on re-select)
	// ---------------------------------------------------------------

	XboxLauncher launcher;
	launcher.Init();

	bool pspInited = false;
	std::string currentGame;

	while (true) {
		// ---- Launcher loop (runs at least once, repeats after Exit to Menu) ----
		while (launcher.IsActive()) {
			launcher.Update();
			DX9::BeginFrame();
			launcher.Render();
			DX9::EndFrame();
			DX9::SwapBuffers();
			DX9::pD3Ddevice->SetVertexShader(NULL);
			DX9::pD3Ddevice->SetPixelShader(NULL);
			DX9::pD3Ddevice->SetVertexDeclaration(NULL);
			static DWORD launcherTick = 0;
			DWORD t = GetTickCount();
			if (launcherTick > 0) {
				DWORD elapsed = t - launcherTick;
				if (elapsed < 15) {
					Sleep(16 - (int)elapsed);
				}
			}
			launcherTick = GetTickCount();
		}

		// If no game selected, user wants to exit
		if (launcher.GetSelectedGame().empty()) {
			if (launcher.WantsSettings()) {
				launcher.SetActive(true);
				continue;
			}
			break;
		}

		std::string selectedGame = launcher.GetSelectedGame();

		// ---- Init or switch PSP game ----
		if (!pspInited) {
			// First launch: init fresh
			CoreParameter coreParameter;
			coreParameter.cpuCore = CPU_JIT;
			coreParameter.gpuCore = GPU_DIRECTX9;
			coreParameter.enableSound = g_Config.bEnableSound;
			coreParameter.fileToStart = selectedGame;
			coreParameter.mountIso = "";
			coreParameter.startPaused = false;
			coreParameter.printfEmuLog = true;
			coreParameter.headLess = false;
			coreParameter.renderWidth = 1280;
			coreParameter.renderHeight = 720;
			coreParameter.outputWidth = 480*2;
			coreParameter.outputHeight = 272*2;
			coreParameter.pixelWidth = 1280;
			coreParameter.pixelHeight = 720;
			coreParameter.unthrottle = false;

			if (!PSP_Init(coreParameter, &error_string)) {
				fprintf(stderr, "Failed to start %s. Error: %s\n", selectedGame.c_str(), error_string.c_str());
				printf("TESTERROR\n");
				launcher.SetActive(true);
				continue;
			}
			pspInited = true;
			currentGame = selectedGame;
			host->BootDone();
			xbhost->BeginFrame();
		} else {
			// Full restart (same game or different game)
			PSP_Shutdown();

			CoreParameter coreParam;
			coreParam.cpuCore = CPU_JIT;
			coreParam.gpuCore = GPU_DIRECTX9;
			coreParam.enableSound = g_Config.bEnableSound;
			coreParam.fileToStart = selectedGame;
			coreParam.mountIso = "";
			coreParam.startPaused = false;
			coreParam.printfEmuLog = true;
			coreParam.headLess = false;
			coreParam.renderWidth = 1280;
			coreParam.renderHeight = 720;
			coreParam.outputWidth = 480*2;
			coreParam.outputHeight = 272*2;
			coreParam.pixelWidth = 1280;
			coreParam.pixelHeight = 720;
			coreParam.unthrottle = false;

			if (!PSP_Init(coreParam, &error_string)) {
				fprintf(stderr, "Failed to restart %s. Error: %s\n", selectedGame.c_str(), error_string.c_str());
				launcher.SetActive(true);
				pspInited = false;
				continue;
			}
			host->BootDone();
			currentGame = selectedGame;
		}

		launcher.SetInGameMenuActive(false);
		xbhost->BeginFrame();

		// ---- Emulation loop ----
		bool returnToMenu = false;
		bool resetGame = false;
		bool exitToXbox = false;
		bool igmWasActive = false;
		__try
		{
			coreState = CORE_RUNNING;
			XINPUT_STATE igmState;
			ZeroMemory(&igmState, sizeof(igmState));
			while (coreState == CORE_RUNNING)
			{
				XboxGetMergedXinputState(igmState);
				DWORD igmButtons = igmState.Gamepad.wButtons;
				BYTE igmLT = igmState.Gamepad.bLeftTrigger;
				BYTE igmRT = igmState.Gamepad.bRightTrigger;

				// In-game menu: LSB (left stick button) + LT.
				bool comboHeld = (igmButtons & XINPUT_GAMEPAD_LEFT_THUMB)
					&& igmLT > XINPUT_GAMEPAD_TRIGGER_THRESHOLD;

				static bool comboPrev = false;
				bool comboPressed = comboHeld && !comboPrev;
				comboPrev = comboHeld;

				if (comboPressed && !launcher.IsInGameMenuActive()) {
					launcher.SetInGameMenuActive(true);
				}

				// Fast forward: LT + RT, matching PPSSPP's fast-forward.
				// Unthrottling the emulator (which DoFrameTiming respects) makes
				// it run as fast as the CPU can go, and only while held.
				bool ffHeld = igmLT > XINPUT_GAMEPAD_TRIGGER_THRESHOLD
					&& igmRT > XINPUT_GAMEPAD_TRIGGER_THRESHOLD;
				PSP_CoreParameter().unthrottle = ffHeld;

				if (launcher.IsInGameMenuActive()) {
					launcher.UpdateInGameMenu(igmButtons);
					launcher.RenderInGameMenu();

					xbhost->EndFrame();
					xbhost->SwapBuffers();
					xbhost->BeginFrame();

					static DWORD menuTick = 0;
					DWORD t = GetTickCount();
					if (menuTick > 0) {
						DWORD elapsed = t - menuTick;
						if (elapsed < 15) {
							Sleep(16 - (int)elapsed);
						}
					}
					menuTick = GetTickCount();

					if (launcher.WantsExitToMenu()) {
						launcher.ClearExitToMenu();
						returnToMenu = true;
						coreState = CORE_ERROR;
					} else if (launcher.WantsResetGame()) {
						launcher.ClearResetGame();
						resetGame = true;
						coreState = CORE_ERROR;
					} else if (launcher.WantsExitToXbox()) {
						launcher.ClearExitToXbox();
						exitToXbox = true;
						coreState = CORE_ERROR;
					}
				} else {
					// On transition from menu -> game, consume held buttons
					// so they don't leak through to the emulated PSP
					if (igmWasActive) {
						XInput.UpdateState(input_state);
						input_state.pad_last_buttons = input_state.pad_buttons;
					}

					u64 nowTicks = CoreTiming::GetTicks();
					u64 frameTicks = usToCycles(1000000/60);

					PSP_RunLoopUntil(nowTicks + frameTicks);

					UpdateInput(input_state);

					if (coreState == CORE_NEXTFRAME) {
						coreState = CORE_RUNNING;

						if (g_Config.iShowFPSCounter)
							XboxFpsOverlay::DrawFpsOverlay();
						launcher.RenderToast();
						xbhost->EndFrame();
						xbhost->SwapBuffers();
						xbhost->BeginFrame();
					}
					igmWasActive = launcher.IsInGameMenuActive();
				}
			}
		}
		__except (LogCrashAndContinue(GetExceptionCode(), GetExceptionInformation()))
		{
			pspInited = false;
		}

		if (returnToMenu) {
			launcher.SetActive(true);
			launcher.SetInGameMenuActive(false);
			// PSP stays alive - restarted when same game is re-selected
			continue;
		}
		if (resetGame) {
			// Reset the current game: shut down and re-init the same ISO.
			if (pspInited) {
				PSP_Shutdown();
			}
			pspInited = false;
			launcher.SetInGameMenuActive(false);
			continue;
		}
		if (exitToXbox) {
			launcher.SetInGameMenuActive(false);
			break;
		}
		break;
	}

	// Cleanup
	if (pspInited) {
		PSP_Shutdown();
	}
	host->ShutdownGL();
	delete host;
	host = NULL;
	xbhost = NULL;

	// Save settings back to game:\ppsspp.ini
	g_Config.Save();

	launcher.Shutdown();
	return 0;
}

