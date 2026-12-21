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

#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

#include "Common/CodeBlock.h"
#include "Core/MemMap.h"
#include "Core/MIPS/MIPS.h"
#include "Common/PPCEmitter.h"
#include "Core/MIPS/IR/IRJit.h"
#include "Core/MIPS/IR/IRNativeCommon.h"
#include "Core/MIPS/JitCommon/JitState.h"
#include "Core/MIPS/JitCommon/JitCommon.h"
#include "Core/MIPS/PPC/PPCRegCache.h"

namespace MIPSComp {

// CodeBlock<PPCGen::PPCEmitter> with a trap poison for invalidated slots.
class PPCCodeBlock : public CodeBlock<PPCGen::PPCEmitter> {
private:
	void PoisonMemory(int offset, int end) override {
		// tw 31,r0,r0: unconditional trap.
		const u32 trap = 0x7FE00008u;
		u8 *const w = GetWritablePtrFromCodePtr(region + offset);
		u8 *const wEnd = GetWritablePtrFromCodePtr(region + end);
		for (u8 *p = w; p + 4 <= wEnd; p += 4) {
			std::memcpy(p, &trap, sizeof(trap));
		}
	}
};

// PowerPC (Xbox 360 / Xenon) native IR backend.
//
// Native lowering for integer ops, memory, compares, shifts and linked exits; every
// other CompIR_* falls back to CompIR_Generic, which emits a call to
// IRNativeBackend::DoIRInst for the IR instruction, preserving correctness while sharing
// all of IRJit's frontend, block table, and linking.
class PPCJitBackend : public PPCCodeBlock, public IRNativeBackend {
public:
	PPCJitBackend(JitOptions &jo);
	~PPCJitBackend();

	bool DescribeCodePtr(const u8 *ptr, std::string &name) const override;

	void GenerateFixedCode(MIPSState *mipsState) override;
	bool CompileBlock(int block_num, u32 startPC, const IRInst *instructions, int count) override;
	void ClearAllBlocks() override;
	void InvalidateBlock(int block_num) override;

protected:
	void GetFixedCodeLabels(std::vector<IRNativeFixedCodeLabel> &labels) const override;

	const CodeBlockCommon &CodeBlock() const override {
		return *this;
	}

private:
	void CallCpp(const void *func);
	void CallCppNoFlushDiag(const void *func);  // TEMP-DIAG

	// Native integer + memory helpers (PPCJit.cpp)
	void FlushAll();
	void LoadGPR(PPCGen::PPCReg dst, u8 src);
	void StoreGPR(u8 dst, PPCGen::PPCReg src);
	void EmitGuestPtr(PPCGen::PPCReg dst, u8 src1, u32 constant);

	// VMX helpers for the Vec4 ops (PPCJit.cpp).
	bool Vec4Aligned(u8 reg) const { return (reg & 3) == 0; }
	void VecLoad(PPCGen::PPCVRReg vd, u8 reg);
	void VecStore(PPCGen::PPCVRReg vd, u8 reg);
	void VecLoadConst(PPCGen::PPCVRReg vd, const void *addr);

	void BranchAbs(const u8 *target) {
		PPCGen::FixupBranch b = B();
		SetJumpTargetTo(b, target);
	}
	void BranchAbsCond(PPCGen::FixupBranch branch, const u8 *target) {
		SetJumpTargetTo(branch, target);
	}

	void WriteConstExit(uint32_t pc);
	void OverwriteExit(int srcOffset, int len, int block_num) override;

	// ---- CompIR_* : native integer/memory/exits below; the rest fall back to CompIR_Generic ----

	// Native + linked exits, integer, memory; all other ops below fall back to CompIR_Generic.
	void CompIR_Basic(IRInst inst) override;
	void CompIR_Arith(IRInst inst) override;
	void CompIR_Logic(IRInst inst) override;
	void CompIR_Assign(IRInst inst) override;
	void CompIR_Shift(IRInst inst) override;
	void CompIR_Compare(IRInst inst) override;
	void CompIR_Exit(IRInst inst) override;
	void CompIR_ExitIf(IRInst inst) override;
	void CompIR_Load(IRInst inst) override;
	void CompIR_Store(IRInst inst) override;
	void CompIR_Generic(IRInst inst) override;
	void CompIR_Bits(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_Breakpoint(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_CondAssign(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_CondStore(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_Div(IRInst inst) override;
	void CompIR_FArith(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_FAssign(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_FCompare(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_FCondAssign(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_FCvt(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_FLoad(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_FRound(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_FSat(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_FSpecial(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_FStore(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_HiLo(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_Interpret(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_KernelLoadStore(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_LoadShift(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_Mult(IRInst inst) override;
	void CompIR_RoundingMode(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_StoreShift(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_System(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_Transfer(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_ValidateAddress(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_VecArith(IRInst inst) override;
	void CompIR_VecAssign(IRInst inst) override;
	void CompIR_VecHoriz(IRInst inst) override;
	void CompIR_VecLoad(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_VecPack(IRInst inst) override { CompIR_Generic(inst); }
	void CompIR_VecStore(IRInst inst) override { CompIR_Generic(inst); }

	JitOptions &jo;
	PPCRegCache regs_;

	// CTXREG = R31, JITBASEREG = R30 in emitted code.
	const u8 *outerLoop_ = nullptr;
	const u8 *outerLoopPCInSCRATCH1_ = nullptr;
	const u8 *dispatcherCheckCoreState_ = nullptr;
	const u8 *dispatcherPCInSCRATCH1_ = nullptr;
	const u8 *dispatcherNoCheck_ = nullptr;

	int jitStartOffset_ = 0;
	int compilingBlockNum_ = -1;
};

class PPCJit : public IRNativeJit {
public:
	PPCJit(MIPSState *mipsState)
		: IRNativeJit(mipsState), ppcBackend_(jo) {
		Init(ppcBackend_);
	}

private:
	PPCJitBackend ppcBackend_;
};

} // namespace MIPSComp
