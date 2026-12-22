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

#if PPSSPP_PLATFORM(XBOX360)
extern "C" {
#include <xsdk/log.h>
}
#endif

#include <algorithm>
#include <cstddef>
#include <cstring>

#include "Common/Log.h"
#include "Common/Log/LogManager.h"  // TEMP-DIAG hleCurrentThreadName
#include "Common/MemoryUtil.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/MemMap.h"
#include "Core/MIPS/MIPSTables.h"
#include "Core/MIPS/MIPSVFPUUtils.h"
#include "Core/MIPS/PPC/PPCJit.h"
#include "Core/MIPS/PPC/PPCVec4Perm.h"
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
	// Native integer/memory/compare/shift lowering plus linked exits; everything else
	// falls back to CompIR_Generic (DoIRInst).
	jo.enableBlocklink = true;
	jo.useStaticAlloc = true;
	jo.optimizeForInterpreter = false;

	AllocCodeSpace(NATIVE_CODE_SPACE_SIZE);
	regs_.Init(this);

#if PPSSPP_PLATFORM(XBOX360)
	// The dispatcher reads a block shadow entry for whatever PC it's handed, wild jumps
	// included, and there is no fault handler on this platform. Back the whole index range
	// while the JIT runs; the interpreter alone keeps the cheaper partial shadow.
	if (Memory::blockShadow) {
		if (!CommitMemoryPages(Memory::blockShadow, (size_t)Memory::BLOCK_SHADOW_MASK + 1)) {
			ERROR_LOG(Log::JIT, "Failed to commit the block shadow for the JIT");
		}
	}
#endif
	WARN_LOG(Log::JIT, "PPC IR JIT backend created (code space %d MB)", NATIVE_CODE_SPACE_SIZE >> 20);
#if PPSSPP_PLATFORM(XBOX360)
	xsdk_log_write("PPCJIT: backend created code=%d MB shadow=%p", NATIVE_CODE_SPACE_SIZE >> 20, (void *)Memory::blockShadow);
#endif
}

PPCJitBackend::~PPCJitBackend() {
}

// TEMP-DIAG: wake gate shared by the entry probes below.
static bool diagWakeEnabled = false;

// TEMP-DIAG: log runtime block entries (main thread, post-wake range).
static void ExecDiag(MIPSState *mips, u32 startPC) {
	if (!::hleCurrentThreadName || strcmp(::hleCurrentThreadName, "main"))
		return;
	static bool enabled = false;
	if (startPC == 0x088dd308) {
		enabled = true;
		diagWakeEnabled = true;
	}
	if (!enabled)
		return;
	static int n = 0;
	static u32 lastPC = 0xFFFFFFFF;
	if (startPC == lastPC)
		return;
	lastPC = startPC;
#if PPSSPP_TEMP_DIAG
	if (n < 400000)
		NOTICE_LOG(Log::JIT, "TEMP-DIAG execjit #%d %08x", ++n, startPC);
#endif
}

// TEMP-DIAG: log values at block 0891069c entry.
static void Diag69c(MIPSState *mips) {
	static int n = 0;
	if (++n > 20)
		return;
#if PPSSPP_TEMP_DIAG
	NOTICE_LOG(Log::JIT, "TEMP-DIAG 69c #%d a0=%08x s1=%08x a1=%08x global50=%08x global54=%08x", n,
		mips->r[4], mips->r[17], mips->r[5],
		Memory::ReadUnchecked_U32(0x089f7a50), Memory::ReadUnchecked_U32(0x089f7a54));
#endif
}

// TEMP-DIAG: log values at block 08910a6c entry.
static void DiagA6c(MIPSState *mips) {
	if (!diagWakeEnabled || !::hleCurrentThreadName || strcmp(::hleCurrentThreadName, "main"))
		return;
	static int n = 0;
	if (++n > 20)
		return;
#if PPSSPP_TEMP_DIAG
	NOTICE_LOG(Log::JIT, "TEMP-DIAG a6c #%d a0=%08x a1=%08x s1=%08x ra=%08x global50=%08x", n,
		mips->r[4], mips->r[5], mips->r[17], mips->r[31], Memory::ReadUnchecked_U32(0x089f7a50));
#endif
}

// TEMP-DIAG: log values at block 08993628 entry (post-wake, main only).
static void Diag93628(MIPSState *mips) {
	if (!diagWakeEnabled || !::hleCurrentThreadName || strcmp(::hleCurrentThreadName, "main"))
		return;
	static int n = 0;
	if (++n > 10)
		return;
#if PPSSPP_TEMP_DIAG
	NOTICE_LOG(Log::JIT, "TEMP-DIAG 3628 #%d a0=%08x a1=%08x a2=%08x a3=%08x s0=%08x s1=%08x s2=%08x s3=%08x s4=%08x s5=%08x s6=%08x s7=%08x sp=%08x ra=%08x lo=%08x hi=%08x", n,
		mips->r[4], mips->r[5], mips->r[6], mips->r[7], mips->r[16], mips->r[17], mips->r[18], mips->r[19], mips->r[20], mips->r[21], mips->r[22], mips->r[23], mips->r[29], mips->r[31], mips->lo, mips->hi);
#endif
}

// TEMP-DIAG: log values at spin block 08933a78 entry; dump pointed words when plausible.
static u32 DiagWord(u32 p) {
	if (p >= 0x04000000 && p < 0x0c000000)
		return Memory::ReadUnchecked_U32(p);
	return 0x11111111;
}
static void DiagSpin(MIPSState *mips) {
	if (!::hleCurrentThreadName || strcmp(::hleCurrentThreadName, "main"))
		return;
	static int n = 0;
	++n;
	static int printed = 0;
	if ((n > 30 && (n % 500) != 0) || ++printed > 500)
		return;
#if PPSSPP_TEMP_DIAG
	NOTICE_LOG(Log::JIT, "TEMP-DIAG spin #%d pc=%08x a0=%08x a1=%08x a2=%08x a3=%08x s0=%08x s1=%08x s2=%08x s3=%08x s4=%08x s5=%08x s6=%08x s7=%08x t0=%08x t1=%08x t2=%08x t3=%08x t4=%08x t5=%08x t6=%08x t7=%08x t8=%08x t9=%08x sp=%08x ra=%08x *a0=%08x *s0=%08x *s1=%08x *s2=%08x *s3=%08x *s4=%08x [sp10]=%08x [sp20]=%08x [sp28]=%08x *t4=%08x", n, mips->pc,
		mips->r[4], mips->r[5], mips->r[6], mips->r[7], mips->r[16], mips->r[17], mips->r[18], mips->r[19], mips->r[20], mips->r[21], mips->r[22], mips->r[23],
		mips->r[8], mips->r[9], mips->r[10], mips->r[11], mips->r[12], mips->r[13], mips->r[14], mips->r[15], mips->r[24], mips->r[25], mips->r[29], mips->r[31],
		DiagWord(mips->r[4]), DiagWord(mips->r[16]), DiagWord(mips->r[17]), DiagWord(mips->r[18]), DiagWord(mips->r[19]), DiagWord(mips->r[20]),
		DiagWord(mips->r[29] + 0x10), DiagWord(mips->r[29] + 0x20), DiagWord(mips->r[29] + 0x28), DiagWord(mips->r[12]));
#endif
}

// TEMP-DIAG: log values at block 0893d514 entry (faulting block).
static void DiagD514(MIPSState *mips) {
	if (!::hleCurrentThreadName || strcmp(::hleCurrentThreadName, "main"))
		return;
	static int n = 0;
	if (++n > 30)
		return;
#if PPSSPP_TEMP_DIAG
	NOTICE_LOG(Log::JIT, "TEMP-DIAG d514 #%d a0=%08x a1=%08x a2=%08x a3=%08x s0=%08x s1=%08x s2=%08x s3=%08x s4=%08x s5=%08x s6=%08x s7=%08x t0=%08x t1=%08x t2=%08x t3=%08x t4=%08x t5=%08x t6=%08x t7=%08x t8=%08x t9=%08x sp=%08x ra=%08x", n,
		mips->r[4], mips->r[5], mips->r[6], mips->r[7], mips->r[16], mips->r[17], mips->r[18], mips->r[19], mips->r[20], mips->r[21], mips->r[22], mips->r[23],
		mips->r[8], mips->r[9], mips->r[10], mips->r[11], mips->r[12], mips->r[13], mips->r[14], mips->r[15], mips->r[24], mips->r[25], mips->r[29], mips->r[31]);
#endif
}

// TEMP-DIAG: mid-block probe for 0891069c (values passed in registers, no flush).
static void Diag69cMid(MIPSState *mips, u32 stage, u32 a0, u32 s1, u32 a1) {
	static int n = 0;
	if (++n > 40)
		return;
#if PPSSPP_TEMP_DIAG
	NOTICE_LOG(Log::JIT, "TEMP-DIAG 69cmid #%d stage=%u a0=%08x s1=%08x a1=%08x global=%08x", n, stage,
		a0, s1, a1, Memory::ReadUnchecked_U32(0x089f7a50));
#endif
}

// TEMP-DIAG: call without flushing the regcache (callee-saved slots survive).
void PPCJitBackend::CallCppNoFlushDiag(const void *func) {
	LI32Z(SCRATCH1, (u32)(uintptr_t)func);
	MTCTR(SCRATCH1);
	BCTRL();
}

// TEMP-DIAG: log loop-check values at block 08995cb0 entry.
static void LoopDiag(MIPSState *mips) {
	static int n = 0;
	if (++n > 50 && (n % 1000) != 0)
		return;
	u32 a0 = mips->r[4];   // a0
	u32 s5 = mips->r[21];  // s5
	u32 s3 = mips->r[19];  // s3
	u32 f8 = Memory::ReadUnchecked_U32(a0 + 8);
	u32 s3_10 = Memory::ReadUnchecked_U32(s3 + 0x10);
	u32 s3_8 = Memory::ReadUnchecked_U32(s3 + 8);
	u32 s3_0 = Memory::ReadUnchecked_U32(s3);
#if PPSSPP_TEMP_DIAG
	NOTICE_LOG(Log::JIT, "TEMP-DIAG loop #%d a0=%08x *(a0+8)=%08x s5=%08x s3=%08x *(s3)=%08x *(s3+8)=%08x *(s3+10)=%08x pc=%08x", n, a0, f8, s5, s3, s3_0, s3_8, s3_10, mips->pc);
#endif
}

void PPCJitBackend::CallCpp(const void *func) {
	regs_.FlushAll();   // anything outside emitted code can read/write MIPSState
	LI32Z(SCRATCH1, (u32)(uintptr_t)func);
	MTCTR(SCRATCH1);
	BCTRL();
}

bool PPCJitBackend::CompileBlock(int block_num, u32 startPC, const IRInst *instructions, int count) {
	if (GetSpaceLeft() < 0x800)
		return false;

	BeginWrite(std::min(GetSpaceLeft(), (size_t)(count * 32 + 64)));

	const u8 *blockCheckedStart = GetCodePointer();

	// Linked exits enter at checkedOffset, where the downcount is checked; the block shadow
	// enters at entryOffset, after it, since the dispatcher has checked already.
	bool wroteCheckedOffset = false;
	if (jo.enableBlocklink && !jo.useBackJump) {
		SetBlockCheckedOffset(block_num, (int)GetOffset(GetCodePointer()));
		wroteCheckedOffset = true;

		LWZ(SCRATCH1, CTXREG, (s32)offsetof(MIPSState, downcount));
		CMPWI(SCRATCH1, 0);
		FixupBranch normalEntry = BGE();
		LI32(R3, startPC);
		BranchAbs(outerLoopPCInSCRATCH1_);
		SetJumpTarget(normalEntry);
	}

	const u8 *blockStart = GetCodePointer();
	SetBlockEntry(block_num, startPC, (int)GetOffset(blockStart));
	compilingBlockNum_ = block_num;


#if PPSSPP_TEMP_DIAG
	// TEMP-DIAG: probe values at 08993628 entry.
	if (startPC == 0x08993628) {
		MR(R3, CTXREG);
		CallCpp((const void *)&Diag93628);
	}

	// TEMP-DIAG: probe values at faulting block 0893d514 entry.
	if (startPC == 0x0893d514) {
		MR(R3, CTXREG);
		CallCpp((const void *)&DiagD514);
	}

	// TEMP-DIAG: probe values at spin block entries.
	if (startPC == 0x08933a78 || startPC == 0x08939b08 || startPC == 0x0893401c || startPC == 0x08935808) {
		MR(R3, CTXREG);
		CallCpp((const void *)&DiagSpin);
	}

	// TEMP-DIAG: probe values at 08910a6c entry.
	if (startPC == 0x08910a6c) {
		MR(R3, CTXREG);
		CallCpp((const void *)&DiagA6c);
	}
#endif


	regs_.Start(startPC, instructions, count);
	// TEMP-DIAG: trace blocks compiled in the post-wake path range.
	if (startPC >= 0x088dd300 && startPC < 0x08997000) {
		static int diagCompile = 0;
#if PPSSPP_TEMP_DIAG
		if (++diagCompile <= 500)
			NOTICE_LOG(Log::JIT, "TEMP-DIAG compile #%d %08x", diagCompile, startPC);
#endif
	}

	std::vector<const u8 *> &addresses = irAddresses_;
	addresses.clear();
	for (int i = 0; i < count; ++i) {
		const IRInst &inst = instructions[i];
		regs_.SetIRIndex(i);
		addresses.push_back(GetCodePtr());

		CompileIRInst(inst);

		// TEMP-DIAG: non-flushing probes in 0891069c after Load32 (idx3) and SltUConst (idx10).
#if PPSSPP_TEMP_DIAG
		if (false && startPC == 0x0891069c && (i == 3 || i == 10 || i == 11 || i == 12)) {
			MR(R3, CTXREG);
			LI32(R4, (u32)i);
			LoadGPR(R5, MIPS_REG_A0);
			LoadGPR(R6, MIPS_REG_S1);
			LoadGPR(R7, MIPS_REG_A1);
			CallCppNoFlushDiag((const void *)&Diag69cMid);
		}
#endif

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
	if (!wroteCheckedOffset) {
		SetBlockCheckedOffset(block_num, (int)GetOffset(GetCodePointer()));
	}

	RecordIRAddresses(block_num, addresses);

#if PPSSPP_TEMP_DIAG
	// TEMP-DIAG: dump IR for blocks in the delay-loop neighborhood.
	if ((startPC >= 0x08995b00 && startPC < 0x08995e00) || (startPC >= 0x088dd1a0 && startPC < 0x088dd260) || (startPC >= 0x08910600 && startPC < 0x08910b00) || (startPC >= 0x08993500 && startPC < 0x08993800) || (startPC >= 0x08933800 && startPC < 0x08936200) || (startPC >= 0x08939b00 && startPC < 0x0893a200) || (startPC >= 0x0893d000 && startPC < 0x0893e000) || (startPC >= 0x08940100 && startPC < 0x08940200) || (startPC >= 0x0893f100 && startPC < 0x0893f200) || (startPC >= 0x088b2000 && startPC < 0x088b3000)) {
		NOTICE_LOG(Log::JIT, "TEMP-DIAG IRBLOCK %08x", startPC);
		for (int i = 0; i < count; ++i) {
			char buf[256];
			DisassembleIR(buf, sizeof(buf), instructions[i]);
			NOTICE_LOG(Log::JIT, "IR %s", buf);
		}
	}

	// TEMP-DIAG: map pool offsets to guest blocks (fault-address lookup).
	{
		static int coff = 0;
		if (++coff <= 100000) {
			const IRNativeBlock *nb = GetNativeBlock(block_num);
			NOTICE_LOG(Log::JIT, "TEMP-DIAG coff #%d block=%d pc=%08x entry=%d checked=%d start=%d len=%d", coff, block_num, startPC,
				nb ? nb->entryOffset : -1, nb ? nb->checkedOffset : -1, GetBlockCodeStart(block_num), len);
		}
	}
#endif

	regs_.FlushAll();   // safety; block should already flush at its exit

	EndWrite();
	// Flush from the checked prologue, not just the entry: when the prologue sits in the
	// previous block's cache line, that line is otherwise never invalidated and linked
	// entries execute stale bytes there.
	PPCGen::FlushIcacheSection(blockCheckedStart, GetCodePointer());
#if PPSSPP_PLATFORM(XBOX360) && PPSSPP_TEMP_DIAG
	// TEMP-DIAG: dump emitted bytes for faulting block 088b25f8 (from checked prologue).
	if (startPC == 0x088b25f8) {
		const u8 *p = GetBasePtr() + GetNativeBlock(block_num)->checkedOffset;
		const u8 *e = GetCodePointer();
		NOTICE_LOG(Log::JIT, "PPCBLOCK25 bs=%d be=%d", GetNativeBlock(block_num)->checkedOffset, (int)(e - p));
		for (const u8 *q = p; q < e; q += 4) {
			u32 w;
			memcpy(&w, q, 4);
			NOTICE_LOG(Log::JIT, "PB25 %04x %08x", (unsigned)(q - p), w);
		}
	}
	// TEMP-DIAG: dump emitted bytes for block 0891069c.
	if (startPC == 0x0891069c) {
		const u8 *p = GetBasePtr() + GetBlockCodeStart(block_num);
		const u8 *e = GetCodePointer();
		NOTICE_LOG(Log::JIT, "PPCBLOCK69 bs=%d be=%d", GetBlockCodeStart(block_num), (int)(e - p));
		for (const u8 *q = p; q < e; q += 4) {
			u32 w;
			memcpy(&w, q, 4);
			NOTICE_LOG(Log::JIT, "PB69 %04x %08x", (unsigned)(q - p), w);
		}
	}
#endif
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
	// The Xenon ABI passes the 64-bit argument whole in r3 and mips in r4 (verified by
	// compiling a forwarding callee: the compiler combines hi/lo into r3 and moves the
	// pointer argument into r4 before the bl).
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
static constexpr size_t OFF_LO = offsetof(MIPSState, lo);
static constexpr size_t OFF_HI = offsetof(MIPSState, hi);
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
	// SLW/SRW/SRAW take a 6-bit count on 64-bit PowerPC; MIPS (and IR) mask it to 5.
	case IROp::Shl:
		LoadGPR(R3, inst.src1); LoadGPR(R4, inst.src2); CLRLWI(R4, R4, 27); SLW(R3, R3, R4); StoreGPR(inst.dest, R3); break;
	case IROp::Shr:
		LoadGPR(R3, inst.src1); LoadGPR(R4, inst.src2); CLRLWI(R4, R4, 27); SRW(R3, R3, R4); StoreGPR(inst.dest, R3); break;
	case IROp::Sar:
		LoadGPR(R3, inst.src1); LoadGPR(R4, inst.src2); CLRLWI(R4, R4, 27); SRAW(R3, R3, R4); StoreGPR(inst.dest, R3); break;
	case IROp::Ror:
		// IR rotates right; RLWNM rotates left by its count, which masks to 5 bits.
		LoadGPR(R3, inst.src1); LoadGPR(R4, inst.src2); LI(R5, 32); SUBF(R4, R4, R5); RLWNM(R3, R3, R4, 0, 31); StoreGPR(inst.dest, R3); break;
	case IROp::ShlImm:
		LoadGPR(R3, inst.src1); SLWI(R3, R3, sh); StoreGPR(inst.dest, R3); break;
	case IROp::ShrImm:
		LoadGPR(R3, inst.src1); SRWI(R3, R3, sh); StoreGPR(inst.dest, R3); break;
	case IROp::SarImm:
		LoadGPR(R3, inst.src1); SRAWI(R3, R3, sh); StoreGPR(inst.dest, R3); break;
	case IROp::RorImm:
		LoadGPR(R3, inst.src1); RLWINM(R3, R3, (32 - sh) & 31, 0, 31); StoreGPR(inst.dest, R3); break;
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
		// CMPWI would only compare against a sign-extended 16-bit immediate, but the
		// constant here can be any 32-bit value (e.g. folded from a constant register).
		LI32(R4, inst.constant); CMPW(R3, R4);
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

void PPCJitBackend::CompIR_Mult(IRInst inst) {
	switch (inst.op) {
	case IROp::Mult:
	case IROp::MultU:
		LoadGPR(R3, inst.src1);
		LoadGPR(R4, inst.src2);
		MULLW(R5, R3, R4);
		if (inst.op == IROp::Mult) {
			MULHW(R6, R3, R4);
		} else {
			MULHWU(R6, R3, R4);
		}
		STW(R5, CTXREG, (s32)OFF_LO);
		STW(R6, CTXREG, (s32)OFF_HI);
		break;
	default:
		CompIR_Generic(inst);
		break;
	}
}

void PPCJitBackend::CompIR_Div(IRInst inst) {
	if (inst.op != IROp::Div && inst.op != IROp::DivU) {
		CompIR_Generic(inst);
		return;
	}
	const bool isSigned = inst.op == IROp::Div;

	LoadGPR(R3, inst.src1);  // numerator
	LoadGPR(R4, inst.src2);  // denominator

	// Zero, and for signed the INT_MIN / -1 overflow, have defined results in the
	// interpreter that DIVW doesn't give, so they are branched around.
	CMPWI(R4, 0);
	FixupBranch byZero = BEQ();

	if (isSigned) {
		LI32(R5, 0x80000000);
		CMPW(R3, R5);
		FixupBranch notMin = BNE();
		CMPWI(R4, -1);
		FixupBranch notOverflow = BNE();
		// DIVW is undefined here; the remainder below still gives hi = 0 from
		// this quotient (lo = 0x80000000), which is the hardware result.
		FixupBranch haveQuotient = B();
		SetJumpTarget(notOverflow);
		SetJumpTarget(notMin);
		DIVW(R5, R3, R4);
		SetJumpTarget(haveQuotient);
	} else {
		DIVWU(R5, R3, R4);
	}
	// hi = numerator - quotient * denominator: the remainder on every path
	// reaching here, without a second divide.
	MULLW(R6, R4, R5);
	SUBF(R6, R6, R3);
	STW(R5, CTXREG, (s32)OFF_LO);
	STW(R6, CTXREG, (s32)OFF_HI);
	FixupBranch normalDone = B();

	SetJumpTarget(byZero);
	if (isSigned) {
		// lo = numerator < 0 ? 1 : -1, hi = numerator.
		CMPWI(R3, 0);
		LI(R5, -1);
		LI(R6, 1);
		FixupBranch nonNegative = BGE();
		MR(R5, R6);
		SetJumpTarget(nonNegative);
	} else {
		// lo = numerator <= 0xFFFF ? 0xFFFF : -1, hi = numerator.
		CMPLWI(R3, 0xFFFF);
		LI(R5, -1);
		FixupBranch greater = BGT();
		LI32(R5, 0xFFFF);
		SetJumpTarget(greater);
	}
	STW(R5, CTXREG, (s32)OFF_LO);
	STW(R3, CTXREG, (s32)OFF_HI);
	SetJumpTarget(normalDone);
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
#ifdef NO_MMAP
	// Only the ranges backing real PSP memory are committed (Memory::g_arenaBackedPages);
	// redirect the rest to the dummy zero page (see Memory::ArenaPtr).
	SRWI(R5, dst, 12);
	LI32Z(R4, (u32)(uintptr_t)Memory::g_arenaBackedPages);
	ADD(R5, R4, R5);
	LBZ(R5, R5, 0);
	CMPWI(R5, 0);
	PPCGen::FixupBranch backed = BNE();
	ANDI(R5, dst, 0xFFFF);
	LI32Z(R4, (u32)(uintptr_t)Memory::ArenaStrayPage());
	ADD(dst, R4, R5);
	PPCGen::FixupBranch strayDone = B();
	SetJumpTarget(backed);
#endif
	// + space->base
	LWZ(R4, CTXREG, (s32)OFF_SPACE);
	LWZ(R4, R4, (s32)offsetof(Memory::AddressSpace, base));
	ADD(dst, R4, dst);
#ifdef NO_MMAP
	SetJumpTarget(strayDone);
#endif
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


// ---- Vec4 / VFPU lowering with VMX ----
//
// A Vec4 IR op reads or writes four consecutive VFPU registers starting at
// inst.src1/src2/dest. MIPSState keeps f/v contiguous and 16-byte aligned, so a
// register number that is a multiple of 4 is a 16-byte aligned effective address,
// which is what LVX/STVX require; anything else falls back to the IR interpreter.
// v0-v19 are volatile in the Xenon ABI, so the vector scratch never needs saving.
//
// Float caveat: VMX arithmetic runs with the VSCR's denormal mode and its own NaN
// rules, while the interpreter uses the scalar FPU. The values agree except for
// denormals and NaN payloads.

alignas(16) static const float vec4One[4] = { 1.0f, 1.0f, 1.0f, 1.0f };

void PPCJitBackend::VecLoad(PPCGen::PPCVRReg vd, u8 reg) {
	ADDI(R12, CTXREG, (s32)(OFF_F + (size_t)reg * 4));
	LVX(vd, R0, R12);
}

void PPCJitBackend::VecStore(PPCGen::PPCVRReg vd, u8 reg) {
	ADDI(R12, CTXREG, (s32)(OFF_F + (size_t)reg * 4));
	STVX(vd, R0, R12);
}

void PPCJitBackend::VecLoadConst(PPCGen::PPCVRReg vd, const void *addr) {
	LI32Z(R12, (u32)(uintptr_t)addr);
	LVX(vd, R0, R12);
}

void PPCJitBackend::CompIR_VecAssign(IRInst inst) {
	switch (inst.op) {
	case IROp::Vec4Mov:
		if (!Vec4Aligned(inst.dest) || !Vec4Aligned(inst.src1)) {
			CompIR_Generic(inst);
			return;
		}
		VecLoad(V0, inst.src1);
		VecStore(V0, inst.dest);
		break;
	case IROp::Vec4Init:
		if (!Vec4Aligned(inst.dest) || inst.src1 >= 8) {
			CompIR_Generic(inst);
			return;
		}
		VecLoadConst(V0, vec4InitValues[inst.src1]);
		VecStore(V0, inst.dest);
		break;
	case IROp::Vec4Shuffle:
		if (!Vec4Aligned(inst.dest) || !Vec4Aligned(inst.src1)) {
			CompIR_Generic(inst);
			return;
		}
		VecLoad(V0, inst.src1);
		VecLoadConst(V1, vec4PermTables.shuffle[inst.src2 & 0xFF]);
		VPERM(V2, V0, V0, V1);
		VecStore(V2, inst.dest);
		break;
	case IROp::Vec4Blend:
		if (!Vec4Aligned(inst.dest) || !Vec4Aligned(inst.src1) || !Vec4Aligned(inst.src2)) {
			CompIR_Generic(inst);
			return;
		}
		VecLoad(V0, inst.src1);
		VecLoad(V1, inst.src2);
		VecLoadConst(V2, vec4PermTables.blend[inst.constant & 0xF]);
		VPERM(V3, V0, V1, V2);
		VecStore(V3, inst.dest);
		break;
	default:
		CompIR_Generic(inst);
		break;
	}
}

void PPCJitBackend::CompIR_VecArith(IRInst inst) {
	switch (inst.op) {
	case IROp::Vec4Add:
	case IROp::Vec4Sub:
	case IROp::Vec4Slt:
	case IROp::Vec4Sge:
		if (!Vec4Aligned(inst.dest) || !Vec4Aligned(inst.src1) || !Vec4Aligned(inst.src2)) {
			CompIR_Generic(inst);
			return;
		}
		VecLoad(V0, inst.src1);
		VecLoad(V1, inst.src2);
		switch (inst.op) {
		case IROp::Vec4Add:
			VADDFP(V2, V0, V1);
			break;
		case IROp::Vec4Sub:
			VSUBFP(V2, V0, V1);
			break;
		case IROp::Vec4Slt:
			// b > a is a < b; VCMP*FP is false when unordered, like the interpreter's <.
			VCMPGTFP(V2, V1, V0);
			VecLoadConst(V3, vec4One);
			VAND(V2, V2, V3);
			break;
		case IROp::Vec4Sge:
			VCMPGEFP(V2, V0, V1);
			VecLoadConst(V3, vec4One);
			VAND(V2, V2, V3);
			break;
		default:
			_assert_msg_(false, "unreachable");
			break;
		}
		VecStore(V2, inst.dest);
		break;
	case IROp::Vec4Neg:
		if (!Vec4Aligned(inst.dest) || !Vec4Aligned(inst.src1)) {
			CompIR_Generic(inst);
			return;
		}
		VecLoad(V0, inst.src1);
		VecLoadConst(V1, signBits);
		VXOR(V2, V0, V1);
		VecStore(V2, inst.dest);
		break;
	case IROp::Vec4Abs:
		if (!Vec4Aligned(inst.dest) || !Vec4Aligned(inst.src1)) {
			CompIR_Generic(inst);
			return;
		}
		VecLoad(V0, inst.src1);
		VecLoadConst(V1, noSignMask);
		VAND(V2, V0, V1);
		VecStore(V2, inst.dest);
		break;
	case IROp::Vec4Mul:
	case IROp::Vec4Scale:
	{
		// VMX has no plain float multiply, and vmaddfp with a +0 addend turns a
		// -0.0 product into +0.0, so put the operands' sign back on zero lanes.
		if (!Vec4Aligned(inst.dest) || !Vec4Aligned(inst.src1)) {
			CompIR_Generic(inst);
			return;
		}
		if (inst.op == IROp::Vec4Mul && !Vec4Aligned(inst.src2)) {
			CompIR_Generic(inst);
			return;
		}
		VecLoad(V0, inst.src1);
		if (inst.op == IROp::Vec4Mul) {
			VecLoad(V1, inst.src2);
		} else {
			// The scalar can be any lane of any register: load its aligned quad, then splat.
			VecLoad(V1, inst.src2 & ~3);
			VSPLTW(V1, V1, inst.src2 & 3);
		}
		VXOR(V3, V3, V3);
		VMADDFP(V2, V0, V1, V3);
		VCMPEQFP(V4, V2, V3);
		VXOR(V5, V0, V1);
		VecLoadConst(V6, signBits);
		VAND(V5, V5, V6);
		VAND(V5, V5, V4);
		VOR(V2, V2, V5);
		VecStore(V2, inst.dest);
		break;
	}
	case IROp::Vec4CvtScaledSW:
		if (!Vec4Aligned(inst.dest) || !Vec4Aligned(inst.src1)) {
			CompIR_Generic(inst);
			return;
		}
		VecLoad(V0, inst.src1);
		VCFSX(V1, inst.src2 & 0x1F, V0);
		VecStore(V1, inst.dest);
		break;
	default:
		CompIR_Generic(inst);
		break;
	}
}

void PPCJitBackend::CompIR_VecHoriz(IRInst inst) {
	switch (inst.op) {
	case IROp::Vec4VfpuDot:
		// Call the bit-exact PSP dot product directly instead of going through
		// IRInterpret for the single IR instruction.
		ADDI(R3, CTXREG, (s32)(OFF_F + (size_t)inst.src1 * 4));
		ADDI(R4, CTXREG, (s32)(OFF_F + (size_t)inst.src2 * 4));
		CallCpp((const void *)&vfpu_dot);
		ADDI(R12, CTXREG, (s32)(OFF_F + (size_t)inst.dest * 4));
		STFS(F1, R12, 0);
		break;
	case IROp::Vec4VfpuMultiDot:
		ADDI(R3, CTXREG, (s32)(OFF_F + (size_t)inst.dest * 4));
		ADDI(R4, CTXREG, (s32)(OFF_F + (size_t)inst.src1 * 4));
		ADDI(R5, CTXREG, (s32)(OFF_F + (size_t)inst.src2 * 4));
		LI(R6, IRMULTIDOT_TERMS(inst.constant));
		LI(R7, (inst.constant & IRMULTIDOT_TRANSPOSED) != 0 ? 1 : 0);
		CallCpp((const void *)&vfpu_multi_dot);
		break;
	default:
		CompIR_Generic(inst);
		break;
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
	// Load the operands, then flush, then compare+branch: the flush must run on BOTH
	// paths (like ARM64), because our FlushAll clears the tracker. Flushing only on
	// the taken path lost dirty results whenever the branch was not taken.
	switch (inst.op) {
	case IROp::ExitToConstIfEq:
	case IROp::ExitToConstIfNeq:
		LoadGPR(R3, inst.src1);
		LoadGPR(R4, inst.src2);
		break;
	case IROp::ExitToConstIfGtZ:
	case IROp::ExitToConstIfGeZ:
	case IROp::ExitToConstIfLtZ:
	case IROp::ExitToConstIfLeZ:
		LoadGPR(R3, inst.src1);
		break;
	default:
		CompIR_Generic(inst); return;  // OptExit* / FP exits: generic
	}
	FlushAll();
	PPCGen::FixupBranch notTaken;
	switch (inst.op) {
	case IROp::ExitToConstIfEq:
		CMPW(R3, R4);
		notTaken = BNE();
		break;
	case IROp::ExitToConstIfNeq:
		CMPW(R3, R4);
		notTaken = BEQ();
		break;
	case IROp::ExitToConstIfGtZ:
		CMPWI(R3, 0); notTaken = BLE(); break;  // not >0
	case IROp::ExitToConstIfGeZ:
		CMPWI(R3, 0); notTaken = BLT(); break;  // not >=0
	case IROp::ExitToConstIfLtZ:
		CMPWI(R3, 0); notTaken = BGE(); break;  // not <0
	case IROp::ExitToConstIfLeZ:
		CMPWI(R3, 0); notTaken = BGT(); break;  // not <=0
	default:
		_assert_msg_(false, "unreachable");
		break;
	}
	WriteConstExit(inst.constant);
	SetJumpTarget(notTaken);
}

void PPCJitBackend::OverwriteExit(int srcOffset, int len, int block_num) {
	const IRNativeBlock *nativeBlock = GetNativeBlock(block_num);
	if (!nativeBlock)
		return;
	{
		static int nlink = 0;
#if PPSSPP_TEMP_DIAG
		if (++nlink <= 100000)
			NOTICE_LOG(Log::JIT, "TEMP-DIAG link #%d src=%d len=%d block=%d pc=%08x checked=%d", nlink, srcOffset, len, block_num, nativeBlock->startPC, nativeBlock->checkedOffset);
#endif
	}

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
#if PPSSPP_TEMP_DIAG
	NOTICE_LOG(Log::JIT, "TEMP-DIAG inval block=%d pc=%08x entry=%d", block_num, nativeBlock->startPC, nativeBlock->entryOffset);
#endif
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
