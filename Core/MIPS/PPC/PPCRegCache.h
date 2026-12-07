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

#include "Common/CommonTypes.h"
#include "Common/PPCEmitter.h"
#include "Core/MIPS/IR/IRInst.h"
#include "Core/MIPS/JitCommon/JitState.h"

// GPR register cache for the PPC JIT (#4 scaffolding).
//
// Caches MIPSState::r[] entries in nonvolatile host regs r14-r29 across IR
// instructions in a block. Source reads fill a cached reg; writes mark it dirty.
// FlushAll writes dirty regs back and drops all cached state; call it before
// anything that can read/write MIPSState outside emitted code (CallCpp,
// CompIR_Generic, exits, syscalls, etc.) and reload lazily afterwards.
//
// Not cached: mips->f/v/t contents, lo/hi, llBit, pc, downcount, space, VFPU,
// FP regs; r[0] is never allocated. FP/Vec stay in MIPSState.
class PPCRegCache {
public:
	static constexpr int NUM_CACHED = 16;         // r14..r29
	static constexpr int FIRST_HOST_REG = 14;     // r30=JITBASE, r31=CTX
	static constexpr int IR_REG_NONE = -1;

	void Init(PPCGen::PPCEmitter *emitter) { emitter_ = emitter; }

	void Start(u32 startPC, const IRInst *instructions, int count) {
		(void)startPC;
		(void)instructions;
		(void)count;
		ClearAll();
	}

	void SetIRIndex(int index) { (void)index; }

	// Find or allocate a cached host reg holding mips->r[ir]. Emits a load if not cached.
	PPCGen::PPCReg MapGPR(u8 ir);
	// Find or allocate a cached host reg for writing mips->r[ir]; old value not loaded.
	PPCGen::PPCReg MapDirtyGPR(u8 ir);
	// Record that host reg `h` (scratch result) is the new value of r[ir], dirty.
	void StoreGPR(u8 ir, PPCGen::PPCReg h);

	// Write back dirty cached regs and clear cache. Returns scratch regs unmodified.
	void FlushAll();
	void ClearAll();

	void EmitSaveStaticRegisters();   // save r14..r29 to stack offsets known to caller
	void EmitLoadStaticRegisters();   // restore r14..r29

private:
	struct Slot {
		int irReg = IR_REG_NONE;   // which mips->r[i]; IR_REG_NONE = free
		bool dirty = false;
		bool valid = false;        // host reg holds current value
		int age = 0;
	};

	Slot slots_[NUM_CACHED];
	int tick_ = 0;
	PPCGen::PPCEmitter *emitter_ = nullptr;

	int FindSlot(u8 ir) const;
	int AllocSlot();               // may flush victim
	void FlushSlot(int k);
};

// Contents saved/restored across `enterDispatcher` when jo.useStaticAlloc.
inline constexpr int kPPCRegCacheSaveRegs[] = {
	14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,
};
