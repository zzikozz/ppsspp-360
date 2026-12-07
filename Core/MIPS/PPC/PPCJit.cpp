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
static constexpr int MIN_BLOCK_EXIT_LEN = 8;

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
	jo.enableBlocklink = true;
	jo.useStaticAlloc = true;
	jo.optimizeForInterpreter = false;

	AllocCodeSpace(NATIVE_CODE_SPACE_SIZE);
	regs_.Init(this);
}

PPCJitBackend::~PPCJitBackend() {
}

void PPCJitBackend::CallCpp(const void *func) {
	regs_.FlushAll();   // anything outside emitted code can read/write MIPSState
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

	regs_.FlushAll();   // safety; block should already flush at its exit

	EndWrite();
	PPCGen::FlushIcacheSection(blockStart, GetCodePointer());
	compilingBlockNum_ = -1;

	return true;
}

void PPCJitBackend::FlushAll() {
	regs_.FlushAll();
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


// ---- Native integer + memory lowering (#1 / #2) ----
// Scratch regs R3/R4/R5/R12 only; CTX in R31. All IR regs are u32 in MIPSState
// (r[0..31] then f/v/t; src/dest index *4 from r[]); reads/writes match IRInterpret.
// Falls back to CompIR_Generic for anything not emitted natively here.

static constexpr size_t OFF_R = offsetof(MIPSState, r);
static constexpr size_t OFF_F = offsetof(MIPSState, f);
static constexpr size_t OFF_PC = offsetof(MIPSState, pc);
static constexpr size_t OFF_DOWNCOUNT = offsetof(MIPSState, downcount);
static constexpr size_t OFF_LLBIT = offsetof(MIPSState, llBit);
static constexpr size_t OFF_SPACE = offsetof(MIPSState, space);

void PPCJitBackend::LoadGPR(PPCGen::PPCReg dst, u8 src) {
	PPCGen::PPCReg h = regs_.MapGPR(src);   // emits load if not cached
	if (h != dst)
		MR(dst, h);
}

void PPCJitBackend::StoreGPR(u8 dst, PPCGen::PPCReg src) {
	regs_.StoreGPR(dst, src);   // emits MR into cached reg; flushed later
}

void PPCJitBackend::CompIR_Basic(IRInst inst) {
	switch (inst.op) {
	case IROp::SetConst:
		LI32(R3, inst.constant);
		StoreGPR(inst.dest, R3);
		break;
	case IROp::SetConstF:
		// memcpy(&mips->f[dest], &constant, 4)
		LI32(R3, inst.constant);
		STW(R3, CTXREG, (s32)(OFF_F + (size_t)inst.dest * 4));
		break;
	case IROp::Downcount:
		LWZ(R3, CTXREG, (s32)OFF_DOWNCOUNT);
		LI32(R4, inst.constant);
		SUBF(R3, R4, R3);  // downcount -= constant
		STW(R3, CTXREG, (s32)OFF_DOWNCOUNT);
		break;
	case IROp::SetPC:
		LoadGPR(R3, inst.src1);
		STW(R3, CTXREG, (s32)OFF_PC);
		break;
	case IROp::SetPCConst:
		LI32(R3, inst.constant);
		STW(R3, CTXREG, (s32)OFF_PC);
		break;
	default:
		CompIR_Generic(inst);
		break;
	}
}

void PPCJitBackend::CompIR_Arith(IRInst inst) {
	switch (inst.op) {
	case IROp::Add:
		LoadGPR(R3, inst.src1);
		LoadGPR(R4, inst.src2);
		ADD(R3, R3, R4);
		StoreGPR(inst.dest, R3);
		break;
	case IROp::Sub:
		LoadGPR(R3, inst.src1);
		LoadGPR(R4, inst.src2);
		SUBF(R3, R4, R3);  // src1 - src2
		StoreGPR(inst.dest, R3);
		break;
	case IROp::AddConst:
		LoadGPR(R3, inst.src1);
		LI32(R4, inst.constant);
		ADD(R3, R3, R4);
		StoreGPR(inst.dest, R3);
		break;
	case IROp::SubConst:
		LoadGPR(R3, inst.src1);
		LI32(R4, inst.constant);
		SUBF(R3, R4, R3);  // src1 - constant
		StoreGPR(inst.dest, R3);
		break;
	case IROp::Neg:
		LoadGPR(R3, inst.src1);
		NEG(R3, R3);
		StoreGPR(inst.dest, R3);
		break;
	default:
		CompIR_Generic(inst);
		break;
	}
}

void PPCJitBackend::CompIR_Logic(IRInst inst) {
	switch (inst.op) {
	case IROp::And:
		LoadGPR(R3, inst.src1); LoadGPR(R4, inst.src2); AND(R3, R3, R4); StoreGPR(inst.dest, R3); break;
	case IROp::Or:
		LoadGPR(R3, inst.src1); LoadGPR(R4, inst.src2); OR(R3, R3, R4); StoreGPR(inst.dest, R3); break;
	case IROp::Xor:
		LoadGPR(R3, inst.src1); LoadGPR(R4, inst.src2); XOR(R3, R3, R4); StoreGPR(inst.dest, R3); break;
	case IROp::AndConst:
		LoadGPR(R3, inst.src1); LI32(R4, inst.constant); AND(R3, R3, R4); StoreGPR(inst.dest, R3); break;
	case IROp::OrConst:
		LoadGPR(R3, inst.src1); LI32(R4, inst.constant); OR(R3, R3, R4); StoreGPR(inst.dest, R3); break;
	case IROp::XorConst:
		LoadGPR(R3, inst.src1); LI32(R4, inst.constant); XOR(R3, R3, R4); StoreGPR(inst.dest, R3); break;
	case IROp::Not:
		LoadGPR(R3, inst.src1); NOR(R3, R3, R3); StoreGPR(inst.dest, R3); break;
	default:
		CompIR_Generic(inst); break;
	}
}

void PPCJitBackend::CompIR_Assign(IRInst inst) {
	switch (inst.op) {
	case IROp::Mov:
		LoadGPR(R3, inst.src1); StoreGPR(inst.dest, R3); break;
	case IROp::Ext8to32:
		LoadGPR(R3, inst.src1); EXTSB(R3, R3); StoreGPR(inst.dest, R3); break;
	case IROp::Ext16to32:
		LoadGPR(R3, inst.src1); EXTSH(R3, R3); StoreGPR(inst.dest, R3); break;
	default:
		CompIR_Generic(inst); break;
	}
}

void PPCJitBackend::CompIR_Shift(IRInst inst) {
	const int sh = (int)inst.src2;
	switch (inst.op) {
	case IROp::Shl:
		LoadGPR(R3, inst.src1); LoadGPR(R4, inst.src2); SLW(R3, R3, R4); StoreGPR(inst.dest, R3); break;
	case IROp::Shr:
		LoadGPR(R3, inst.src1); LoadGPR(R4, inst.src2); SRW(R3, R3, R4); StoreGPR(inst.dest, R3); break;
	case IROp::Sar:
		LoadGPR(R3, inst.src1); LoadGPR(R4, inst.src2); SRAW(R3, R3, R4); StoreGPR(inst.dest, R3); break;
	case IROp::Ror:
		LoadGPR(R3, inst.src1); LoadGPR(R4, inst.src2); RLWNM(R3, R3, R4, 0, 31); StoreGPR(inst.dest, R3); break;
	case IROp::ShlImm:
		LoadGPR(R3, inst.src1); SLWI(R3, R3, sh); StoreGPR(inst.dest, R3); break;
	case IROp::ShrImm:
		LoadGPR(R3, inst.src1); SRWI(R3, R3, sh); StoreGPR(inst.dest, R3); break;
	case IROp::SarImm:
		LoadGPR(R3, inst.src1); SRAWI(R3, R3, sh); StoreGPR(inst.dest, R3); break;
	case IROp::RorImm:
		LoadGPR(R3, inst.src1); RLWINM(R3, R3, sh & 31, 0, 31); StoreGPR(inst.dest, R3); break;
	default:
		CompIR_Generic(inst); break;
	}
}

void PPCJitBackend::CompIR_Compare(IRInst inst) {
	// dst = (condition) ? 1 : 0
	LoadGPR(R3, inst.src1);
	LI(R5, 0);
	switch (inst.op) {
	case IROp::Slt:
		LoadGPR(R4, inst.src2); CMPW(R3, R4);
		break;
	case IROp::SltU:
		LoadGPR(R4, inst.src2); CMPLW(R3, R4);
		break;
	case IROp::SltConst:
		CMPWI(R3, (s32)inst.constant);
		break;
	case IROp::SltUConst:
		LI32(R4, inst.constant); CMPLW(R3, R4);
		break;
	default:
		CompIR_Generic(inst); return;
	}
	FixupBranch skip = BGE();  // not-less -> skip (uses CR0 set by CMP*)
	LI(R5, 1);
	SetJumpTarget(skip);
	StoreGPR(inst.dest, R5);
}

// Compute guest effective address (r[src1] + constant, masked, + membase) into dst.
void PPCJitBackend::EmitGuestPtr(PPCGen::PPCReg dst, u8 src1, u32 constant) {
	LoadGPR(dst, src1);
	if (constant != 0) {
		LI32(R4, constant);
		ADD(dst, dst, R4);
	}
	// MASKED_PSP_MEMORY: address & MEMVIEW32_MASK
	LI32(R4, (u32)Memory::MEMVIEW32_MASK);
	AND(dst, dst, R4);
	// + space->base
	LWZ(R4, CTXREG, (s32)OFF_SPACE);
	LWZ(R4, R4, (s32)offsetof(Memory::AddressSpace, base));
	ADD(dst, R4, dst);
}

void PPCJitBackend::CompIR_Load(IRInst inst) {
	switch (inst.op) {
	case IROp::Load8:
		EmitGuestPtr(R3, inst.src1, inst.constant);
		LBZ(R4, R3, 0); StoreGPR(inst.dest, R4); break;
	case IROp::Load8Ext:
		EmitGuestPtr(R3, inst.src1, inst.constant);
		LBZ(R4, R3, 0); EXTSB(R4, R4); StoreGPR(inst.dest, R4); break;
	case IROp::Load16:
		EmitGuestPtr(R3, inst.src1, inst.constant);
		LHBRX(R4, R0, R3); StoreGPR(inst.dest, R4); break;
	case IROp::Load16Ext:
		EmitGuestPtr(R3, inst.src1, inst.constant);
		LHBRX(R4, R0, R3); EXTSH(R4, R4); StoreGPR(inst.dest, R4); break;
	case IROp::Load32:
		EmitGuestPtr(R3, inst.src1, inst.constant);
		LWBRX(R4, R0, R3); StoreGPR(inst.dest, R4); break;
	case IROp::Load32Linked:
		EmitGuestPtr(R3, inst.src1, inst.constant);
		LWBRX(R4, R0, R3);
		if (inst.dest != MIPS_REG_ZERO)
			StoreGPR(inst.dest, R4);
		LI(R3, 1);
		STW(R3, CTXREG, (s32)OFF_LLBIT);
		break;
	default:
		CompIR_Generic(inst); break;
	}
}

void PPCJitBackend::CompIR_Store(IRInst inst) {
	switch (inst.op) {
	case IROp::Store8:
		EmitGuestPtr(R3, inst.src1, inst.constant);
		LoadGPR(R4, inst.src3); STB(R4, R3, 0); break;
	case IROp::Store16:
		EmitGuestPtr(R3, inst.src1, inst.constant);
		LoadGPR(R4, inst.src3); STHBRX(R4, R0, R3); break;
	case IROp::Store32:
		EmitGuestPtr(R3, inst.src1, inst.constant);
		LoadGPR(R4, inst.src3); STWBRX(R4, R0, R3); break;
	default:
		CompIR_Generic(inst); break;
	}
}


// ---- Native exits + block linking (#3) ----

void PPCJitBackend::WriteConstExit(uint32_t pc) {
	int block_num = FindBlockByStart(pc);
	const IRNativeBlock *nativeBlock = GetNativeBlock(block_num);

	int exitStart = (int)GetOffset(GetCodePointer());
	if (block_num >= 0 && jo.enableBlocklink && nativeBlock && nativeBlock->checkedOffset != 0) {
		BranchAbs(GetBasePtr() + nativeBlock->checkedOffset);  // linked block
	} else {
		LI32(R3, pc);
		BranchAbs(dispatcherPCInSCRATCH1_);
	}

	if (jo.enableBlocklink) {
		int len = (int)GetOffset(GetCodePointer()) - exitStart;
		if (len < MIN_BLOCK_EXIT_LEN) {
			ReserveCodeSpace(MIN_BLOCK_EXIT_LEN - len);
			len = MIN_BLOCK_EXIT_LEN;
		}
		AddLinkableExit(compilingBlockNum_, pc, exitStart, len);
	}
}

void PPCJitBackend::CompIR_Exit(IRInst inst) {
	switch (inst.op) {
	case IROp::ExitToConst:
		FlushAll();
		WriteConstExit(inst.constant);
		break;
	case IROp::ExitToPC:
		FlushAll();
		BranchAbs(dispatcherCheckCoreState_);  // mips->pc already set
		break;
	case IROp::ExitToReg:
		FlushAll();   // flush r[] before overwriting pc; pc value already read into R3
		LoadGPR(R3, inst.src1);
		STW(R3, CTXREG, (s32)OFF_PC);
		BranchAbs(dispatcherPCInSCRATCH1_);   // R3 = pc
		break;
	default:
		CompIR_Generic(inst); break;
	}
}

void PPCJitBackend::CompIR_ExitIf(IRInst inst) {
	// Conditional exits to inst.constant. Not-taken falls through.
	PPCGen::FixupBranch notTaken;
	switch (inst.op) {
	case IROp::ExitToConstIfEq:
	case IROp::ExitToConstIfNeq:
		LoadGPR(R3, inst.src1);
		LoadGPR(R4, inst.src2);
		CMPW(R3, R4);
		notTaken = (inst.op == IROp::ExitToConstIfEq) ? BNE() : BEQ();
		break;
	case IROp::ExitToConstIfGtZ:
		LoadGPR(R3, inst.src1); CMPWI(R3, 0); notTaken = BLE(); break;  // not >0
	case IROp::ExitToConstIfGeZ:
		LoadGPR(R3, inst.src1); CMPWI(R3, 0); notTaken = BLT(); break;  // not >=0
	case IROp::ExitToConstIfLtZ:
		LoadGPR(R3, inst.src1); CMPWI(R3, 0); notTaken = BGE(); break;  // not <0
	case IROp::ExitToConstIfLeZ:
		LoadGPR(R3, inst.src1); CMPWI(R3, 0); notTaken = BGT(); break;  // not <=0
	default:
		CompIR_Generic(inst); return;  // OptExit* / FP exits: generic
	}
	FlushAll();   // runs on both paths; WriteConstExit follows only when taken
	WriteConstExit(inst.constant);
	SetJumpTarget(notTaken);
}

void PPCJitBackend::OverwriteExit(int srcOffset, int len, int block_num) {
	const IRNativeBlock *nativeBlock = GetNativeBlock(block_num);
	if (!nativeBlock)
		return;

	u8 *writable = GetWritablePtrFromCodePtr(GetBasePtr()) + srcOffset;
	PPCEmitter emitter;
	emitter.SetCodePointer(GetBasePtr() + srcOffset, writable);
	PPCGen::FixupBranch b = emitter.B();
	emitter.SetJumpTargetTo(b, GetBasePtr() + nativeBlock->checkedOffset);
	int written = (int)(emitter.GetWritableCodePtr() - writable);
	int targetLen = len > MIN_BLOCK_EXIT_LEN ? len : MIN_BLOCK_EXIT_LEN;
	if (written < targetLen)
		emitter.ReserveCodeSpace(targetLen - written);
	PPCGen::FlushIcacheSection(GetBasePtr() + srcOffset, GetBasePtr() + srcOffset + targetLen);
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
	regs_.ClearAll();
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

	regs_.ClearAll();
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
