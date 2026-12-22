// Copyright (c) 2012- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

#pragma once

#include "ppsspp_config.h"

// Lightweight CPU-side frame breakdown for the Vulkan4Xenon backend, logged as
// PERF recsplit next to PERF's rec total. Header-only inline counters, so the
// instrumentation needs no build-file changes. This port runs the PSP CPU loop
// inline on the main thread, so plain doubles are enough - no atomics, no locks.

#if PPSSPP_PLATFORM(XBOX360)

#include "Common/TimeUtil.h"

namespace V4XProfile {

struct FrameCounters {
	double emuMs = 0.0;      // PSP_RunLoopWhileState: CPU emulation plus GE processing
	double presentMs = 0.0;  // PrepareCopyDisplayToOutput + EndHostFrame
	double copyMs = 0.0;     // CopyDisplayToOutput
	double uiMs = 0.0;       // UI rendering
	double cpuMs = 0.0;      // Core_RunLoopUntil: the CPU core (JIT/interpreter) plus HLE calls
	double geMs = 0.0;       // Core_RunLoopUntil: display list processing (ProcessDLQueue)
	double btPreMs = 0.0;    // Block transfer: queued depth + draw flush before the copy
	double btBeforeMs = 0.0; // Block transfer: framebuffer manager's before-copy handling
	double btCopyMs = 0.0;   // Block transfer: the memory copy itself
	double btAfterMs = 0.0;  // Block transfer: texture invalidation + framebuffer upload after the copy
	double btDpTexMs = 0.0;  // ... in the upload: MakePixelTexture (hash, staging, submit)
	double btDpDrawMs = 0.0; // ... in the upload: the 2D blit draw
	double btDpRebindMs = 0.0; // ... in the upload: rebinding the game's framebuffer
	double btStageMs = 0.0;  // ... in the texture upload: staging buffer create, map, copy
	double btSubmitMs = 0.0; // ... in the texture upload: command buffer, image copy, queue submit
};

inline FrameCounters g_frame;

// Per-GE-command time and count from the fast run loop, indexed by the 8-bit command.
inline double g_geCmdMs[256];
inline uint32_t g_geCmdCount[256];

inline void ResetFrame() {
	g_frame = FrameCounters{};
	for (int i = 0; i < 256; i++) {
		g_geCmdMs[i] = 0.0;
		g_geCmdCount[i] = 0;
	}
}

}  // namespace V4XProfile

// Times `stmt` into `field` (milliseconds).
#define V4X_PROFILE_STMT(field, stmt) do { \
	const double _v4xProfileStart = time_now_d(); \
	stmt; \
	(field) += (time_now_d() - _v4xProfileStart) * 1000.0; \
} while (0)

// Times `stmt` into the per-command bucket `cmd` (milliseconds) and counts it.
#define V4X_PROFILE_CMDTIME(cmd, stmt) do { \
	const double _v4xCmdStart = time_now_d(); \
	stmt; \
	V4XProfile::g_geCmdMs[(cmd)] += (time_now_d() - _v4xCmdStart) * 1000.0; \
	V4XProfile::g_geCmdCount[(cmd)]++; \
} while (0)

// Times the enclosing scope into `field` (milliseconds).
struct ScopeTimer {
	explicit ScopeTimer(double &field) : field_(field), startMs_(time_now_d() * 1000.0) {}
	~ScopeTimer() { field_ += time_now_d() * 1000.0 - startMs_; }
	double &field_;
	double startMs_;
};

#define V4X_PROFILE_SCOPE_CONCAT_INNER(a, b) a##b
#define V4X_PROFILE_SCOPE_CONCAT(a, b) V4X_PROFILE_SCOPE_CONCAT_INNER(a, b)
// Named by line, so a scope can hold more than one.
#define V4X_PROFILE_SCOPE(field) ScopeTimer V4X_PROFILE_SCOPE_CONCAT(_v4xScopeTimer_, __LINE__)(field)

#else

// Other platforms don't have the backend, so the instrumentation compiles away.
#define V4X_PROFILE_STMT(field, stmt) stmt
#define V4X_PROFILE_CMDTIME(cmd, stmt) stmt
#define V4X_PROFILE_SCOPE(field)

#endif
