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

#include <algorithm>
#include <cstddef>
#include <cstring>

#include "Common/Log.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/MemMap.h"
#include "Core/MIPS/MIPSTables.h"
#include "Core/MIPS/PPC/PPCJit.h"
#include "Core/MIPS/IR/IRInterpreter.h"
#include "Core/MIPS/JitCommon/JitCommon.h"
#include "Core/MIPS/JitCommon/JitState.h"

namespace MIPSComp {

using namespace PPCGen;

// Single block needs room for a sequence of 8-byte inst + ~24-byte call, and an exit.
static constexpr int MIN_BLOCK_NORMAL_LEN = 32;

// Nonvolatile in the Xenon ABI and reserved by the 360 toolchain's -ffixed-r*.
static constexpr PPCReg CTXREG = R31;
static constexpr PPCReg JITBASEREG = R30;
static constexpr PPCReg SCRATCH1 = R12;

static void NoBlockExits() {
	_assert_msg_(false, "Never exited block, invalid IR?");
}

PPCJitBackend::PPCJitBackend(JitOptions &jitopt)
	: jo(jitopt) {
	// Scaffolding is generic-only; don't try to link blocks (no custom exits are emitted).
	jo.enableBlocklink = false;
	jo.useStaticAlloc = false;
	jo.optimizeForInterpreter = false;

	AllocCodeSpace(NATIVE_CODE_SPACE_SIZE);
	regs_.Init(this);
}

PPCJitBackend::~PPCJitBackend() {
}

void PPCJitBackend::CallCpp(const void *func) {
	LI32(SCRATCH1, (u32)(uintptr_t)func);
	MTCTR(SCRATCH1);
	BCTRL();
}

bool PPCJitBackend::CompileBlock(int block_num, u32 startPC, const IRInst *instructions, int count) {
	if (GetSpaceLeft() < 0x800)
		return false;

	BeginWrite(std::min(GetSpaceLeft(), (size_t)(count * 32 + 64)));

	const u8 *blockStart = GetCodePointer();
	SetBlockEntry(block_num, startPC, (int)GetOffset(blockStart));
	compilingBlockNum_ = block_num;

	regs_.Start(startPC, instructions, count);

	std::vector<const u8 *> &addresses = irAddresses_;
	addresses.clear();
	for (int i = 0; i < count; ++i) {
		const IRInst &inst = instructions[i];
		regs_.SetIRIndex(i);
		addresses.push_back(GetCodePtr());

		CompileIRInst(inst);

		// Safety check, in case we get a bunch of really large jit ops without a lot of branching.
		if (GetSpaceLeft() < 0x800) {
			compilingBlockNum_ = -1;
			return false;
		}
	}

	// We should've written an exit above.  If we didn't, bad things will happen.
	if (DebugStatsEnabled()) {
		CallCpp((const void *)&NoBlockExits);
		BranchAbs(hooks_.crashHandler);
	}

	// Every IR instruction emits a multiple of 4 bytes; pad the block to a safe size for poisoning.
	int len = (int)GetOffset(GetCodePointer()) - GetBlockEntry(block_num);
	if (len < MIN_BLOCK_NORMAL_LEN) {
		ReserveCodeSpace(MIN_BLOCK_NORMAL_LEN - len);
	}

	// Always record this, even if block link is disabled - it's used for size calc.
	SetBlockCheckedOffset(block_num, (int)GetOffset(GetCodePointer()));

	RecordIRAddresses(block_num, addresses);

	EndWrite();
	PPCGen::FlushIcacheSection(blockStart, GetCodePointer());
	compilingBlockNum_ = -1;

	return true;
}

void PPCJitBackend::CompIR_Generic(IRInst inst) {
	// If we got here, we're going the slow way.
	uint64_t value;
	memcpy(&value, &inst, sizeof(inst));

	// DoIRInst(uint64_t inst, MIPSState *mips) -> uint32_t
	LI64(R3, value);
	MR(R4, CTXREG);
	CallCpp((const void *)&DoIRInst);

	// Only need to check the return value if it's a potential exit.
	if ((GetIRMeta(inst.op)->flags & IRFLAG_EXIT) != 0) {
		// Result in R3 == SCRATCH1-like first arg reg; reuse as the dispatcher's pc input.
		CMPWI(R3, 0);
		FixupBranch skip = BEQ();
		// Leave PC in R3 for dispatcherPCInSCRATCH1_.
		BranchAbs(dispatcherPCInSCRATCH1_);
		SetJumpTarget(skip);
	}
}

void PPCJitBackend::OverwriteExit(int srcOffset, int len, int block_num) {
	// Block linking is disabled; nothing to patch.
	(void)srcOffset;
	(void)len;
	(void)block_num;
}

bool PPCJitBackend::DescribeCodePtr(const u8 *ptr, std::string &name) const {
	if (ptr == (const u8 *)hooks_.enterDispatcher) {
		name = "enterDispatcher";
	} else if (ptr == dispatcherPCInSCRATCH1_) {
		name = "dispatcherPCInSCRATCH1";
	} else if (ptr == outerLoopPCInSCRATCH1_) {
		name = "outerLoopPCInSCRATCH1";
	} else if (ptr == dispatcherNoCheck_) {
		name = "dispatcherNoCheck";
	} else if (ptr >= GetBasePtr() && ptr < GetBasePtr() + jitStartOffset_) {
		name = DescribeFixedCode(ptr);
	} else {
		return IRNativeBackend::DescribeCodePtr(ptr, name);
	}
	return true;
}

void PPCJitBackend::ClearAllBlocks() {
	const size_t end = ClearCodeSpace(jitStartOffset_);
	PPCGen::FlushIcacheSection(GetBasePtr() + jitStartOffset_, GetBasePtr() + end);
	EraseAllLinks(-1);
}

void PPCJitBackend::InvalidateBlock(int block_num) {
	const IRNativeBlock *nativeBlock = GetNativeBlock(block_num);
	int offset = nativeBlock->entryOffset;
	u8 *writable = GetWritablePtrFromCodePtr(GetBasePtr()) + offset;

	// Overwrite the block with a jump to compile it again.
	u32 pc = nativeBlock->startPC;
	if (pc != 0) {
		PPCEmitter emitter;
		emitter.SetCodePointer(GetBasePtr() + offset, writable);
		emitter.LI32(R3, (u32)pc);
		// Re-enter the dispatcher at dispatcherPCInSCRATCH1_ with pc in R3.
		PPCGen::FixupBranch b = emitter.B();
		emitter.SetJumpTargetTo(b, dispatcherPCInSCRATCH1_);
		int written = (int)(emitter.GetWritableCodePtr() - writable);
		if (written < MIN_BLOCK_NORMAL_LEN)
			emitter.ReserveCodeSpace(MIN_BLOCK_NORMAL_LEN - written);
		PPCGen::FlushIcacheSection(GetBasePtr() + offset, GetBasePtr() + offset + MIN_BLOCK_NORMAL_LEN);
	}

	EraseAllLinks(block_num);
}

void PPCJitBackend::GetFixedCodeLabels(std::vector<IRNativeFixedCodeLabel> &labels) const {
	labels.push_back({ outerLoop_, "outerLoop", false });
	labels.push_back({ outerLoopPCInSCRATCH1_, "outerLoopPCInSCRATCH1", false });
	labels.push_back({ dispatcherCheckCoreState_, "dispatcherCheckCoreState", false });
	labels.push_back({ dispatcherPCInSCRATCH1_, "dispatcherPCInSCRATCH1", false });
	labels.push_back({ dispatcherNoCheck_, "dispatcherNoCheck", false });
}

} // namespace MIPSComp

#endif // PPSSPP_ARCH(PPC)
