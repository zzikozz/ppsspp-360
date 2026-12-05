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

// Register cache for the PPC JIT. The scaffolding backend runs every IR op through
// CompIR_Generic -> DoIRInst, which reads and writes MIPSState directly, so no guest
// register is cached yet. This is a minimal placeholder matching the other backends'
// shape; native ops added later will use it.
class PPCRegCache {
public:
	PPCRegCache() = default;

	void Init(PPCGen::PPCEmitter *emitter) { emitter_ = emitter; }

	void Start(u32 startPC, const IRInst *instructions, int count) {
		(void)startPC;
		(void)instructions;
		(void)count;
	}

	void SetIRIndex(int index) { (void)index; }
	void FlushAll() {}
	void FlushAll(bool gpr, bool fpr) {
		(void)gpr;
		(void)fpr;
	}

	void EmitSaveStaticRegisters() {}
	void EmitLoadStaticRegisters() {}

private:
	PPCGen::PPCEmitter *emitter_ = nullptr;
};
