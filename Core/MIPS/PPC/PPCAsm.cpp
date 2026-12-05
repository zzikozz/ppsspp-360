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

#include "ppsspp_config.h"

#if PPSSPP_ARCH(PPC)

#include <cstddef>

#include "Common/Log.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/MemMap.h"
#include "Core/MIPS/PPC/PPCJit.h"
#include "Core/MIPS/JitCommon/JitCommon.h"
#include "Core/MIPS/JitCommon/JitState.h"

namespace MIPSComp {

using namespace PPCGen;

static constexpr PPCReg CTXREG = R31;
static constexpr PPCReg JITBASEREG = R30;
static constexpr PPCReg SCRATCH1 = R3;
static constexpr PPCReg SCRATCH2 = R4;

static constexpr int DISPATCHER_FRAME = 96;

// The Xenon ABI saves LR at 4(r1); we add 8/12(r1) for our nonvolatiles.
static constexpr int SAVE_R31_OFF = 8;
static constexpr int SAVE_R30_OFF = 12;

void PPCJitBackend::GenerateFixedCode(MIPSState *mipsState) {
	const u8 *start = AlignCodePage();
	BeginWrite(0x4000);

	// ---- enterDispatcher ----
	hooks_.enterDispatcher = (IRNativeFuncNoArg)AlignCode16();

	CallFrame(DISPATCHER_FRAME);
	STW(R31, R1, SAVE_R31_OFF);
	STW(R30, R1, SAVE_R30_OFF);
	LI32(CTXREG, (u32)(uintptr_t)mipsState);
	LI32(JITBASEREG, (u32)(uintptr_t)GetBasePtr());

	// Read current pc; fall into outerLoopPCInSCRATCH1_.
	LWZ(SCRATCH1, CTXREG, (s32)offsetof(MIPSState, pc));

	outerLoopPCInSCRATCH1_ = GetCodePtr();
	STW(SCRATCH1, CTXREG, (s32)offsetof(MIPSState, pc));

	outerLoop_ = GetCodePtr();
	// CoreTiming::Advance(mips); it can change downcount, so nothing is cached across it.
	MR(R3, CTXREG);
	CallCpp((const void *)&CoreTiming::Advance);

	// dispatcherCheckCoreState_
	dispatcherCheckCoreState_ = GetCodePtr();
	LI32(SCRATCH1, (u32)(uintptr_t)&coreState);
	LWZ(SCRATCH1, SCRATCH1, 0);
	CMPWI(SCRATCH1, (s32)CORE_RUNNING_CPU);
	FixupBranch badCoreState = BNE();

	// We just checked coreState, so go to advance if downcount is negative.
	LWZ(SCRATCH1, CTXREG, (s32)offsetof(MIPSState, downcount));
	CMPWI(SCRATCH1, 0);
	{
		FixupBranch b = BLT();
		SetJumpTargetTo(b, outerLoop_);
	}
	FixupBranch skipToRealDispatch = B();

	// dispatcherPCInSCRATCH1_: pc in R3; write it, then fall to hooks_.dispatcher.
	dispatcherPCInSCRATCH1_ = GetCodePtr();
	STW(SCRATCH1, CTXREG, (s32)offsetof(MIPSState, pc));

	// hooks_.dispatcher
	hooks_.dispatcher = GetCodePtr();
	LWZ(SCRATCH1, CTXREG, (s32)offsetof(MIPSState, downcount));
	CMPWI(SCRATCH1, 0);
	FixupBranch bail = BLT();
	SetJumpTarget(skipToRealDispatch);  // -> dispatcherNoCheck_

	// dispatcherNoCheck_
	dispatcherNoCheck_ = GetCodePtr();

	LWZ(SCRATCH1, CTXREG, (s32)offsetof(MIPSState, pc));
	LI32(SCRATCH2, (u32)Memory::BLOCK_SHADOW_ENTRY_MASK);
	AND(SCRATCH1, SCRATCH1, SCRATCH2);
	LI32(SCRATCH2, (u32)(uintptr_t)mipsState->space->blockShadow);
	ADD(SCRATCH1, SCRATCH1, SCRATCH2);

	// hooks_.dispatchFetch
	hooks_.dispatchFetch = GetCodePtr();
	LWZ(SCRATCH1, SCRATCH1, 0);  // block shadow entry: offset into code space, or 0
	CMPWI(SCRATCH1, 0);
	FixupBranch needsCompile = BEQ();
	ADD(SCRATCH1, JITBASEREG, SCRATCH1);
	MTCTR(SCRATCH1);
	BCTR();  // tail-dispatch to block
	SetJumpTarget(needsCompile);

	// hooks_.blockShadowHook
	hooks_.blockShadowHook = GetCodePtr();
	MR(R3, CTXREG);
	CallCpp((const void *)&MIPSComp::JitAt);
	// Dispatch again through coreState check.
	{
		FixupBranch b = B();
		SetJumpTargetTo(b, dispatcherCheckCoreState_);
	}

	// bail: downcount negative. Re-check coreState; if still running, advance; else quit.
	SetJumpTarget(bail);
	LI32(SCRATCH1, (u32)(uintptr_t)&coreState);
	LWZ(SCRATCH1, SCRATCH1, 0);
	CMPWI(SCRATCH1, (s32)CORE_RUNNING_CPU);
	{
		FixupBranch b = BEQ();
		SetJumpTargetTo(b, outerLoop_);
	}

	// quitLoop
	const u8 *quitLoop = GetCodePtr();
	SetJumpTarget(badCoreState);

	LWZ(R31, R1, SAVE_R31_OFF);
	LWZ(R30, R1, SAVE_R30_OFF);
	ReturnFrame(DISPATCHER_FRAME);

	// hooks_.crashHandler
	hooks_.crashHandler = GetCodePtr();
	LI32(SCRATCH1, (u32)(uintptr_t)&coreState);
	LI32(SCRATCH2, (s32)CORE_RUNTIME_ERROR);
	STW(SCRATCH2, SCRATCH1, 0);
	{
		FixupBranch b = B();
		SetJumpTargetTo(b, quitLoop);
	}

	// Let's spare the pre-generated code from unprotect-reprotect.
	AlignCodePage();
	jitStartOffset_ = (int)(GetCodePtr() - start);

	PPCGen::FlushIcacheSection(start, GetCodePtr());
	EndWrite();
}

} // namespace MIPSComp

#endif // PPSSPP_ARCH(PPC)
