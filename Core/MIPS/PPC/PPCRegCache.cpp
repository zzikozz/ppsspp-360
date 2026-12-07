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

#include "Core/MIPS/PPC/PPCRegCache.h"
#include "Core/MIPS/MIPS.h"

using namespace PPCGen;

static constexpr size_t OFF_R = offsetof(MIPSState, r);
static constexpr PPCReg CTXREG = R31;

int PPCRegCache::FindSlot(u8 ir) const {
	if (ir == MIPS_REG_ZERO)
		return -1;
	for (int k = 0; k < NUM_CACHED; ++k) {
		if (slots_[k].irReg == (int)ir)
			return k;
	}
	return -1;
}

int PPCRegCache::AllocSlot() {
	// Free slot first.
	for (int k = 0; k < NUM_CACHED; ++k) {
		if (slots_[k].irReg == IR_REG_NONE)
			return k;
	}
	// Evict least-recently-used; flush if dirty.
	int victim = 0;
	int bestAge = slots_[0].age;
	for (int k = 1; k < NUM_CACHED; ++k) {
		if (slots_[k].age < bestAge) {
			bestAge = slots_[k].age;
			victim = k;
		}
	}
	FlushSlot(victim);
	slots_[victim].irReg = IR_REG_NONE;
	return victim;
}

void PPCRegCache::FlushSlot(int k) {
	if (k < 0 || k >= NUM_CACHED)
		return;
	Slot &s = slots_[k];
	if (s.irReg == IR_REG_NONE || !s.valid)
		return;
	if (!s.dirty)
		return;
	PPCReg h = (PPCReg)(FIRST_HOST_REG + k);
	emitter_->STW(h, CTXREG, (s32)(OFF_R + (size_t)s.irReg * 4));
	s.dirty = false;
}

PPCReg PPCRegCache::MapGPR(u8 ir) {
	if (ir == MIPS_REG_ZERO) {
		// r0 is hardwired zero; move literal into a scratch-like cached reg? Callers expect
		// a real reg. Load zero into a fresh slot marked valid+dirty=false.
	}
	int k = FindSlot(ir);
	if (k >= 0) {
		slots_[k].age = ++tick_;
		return (PPCReg)(FIRST_HOST_REG + k);
	}
	k = AllocSlot();
	Slot &s = slots_[k];
	PPCReg h = (PPCReg)(FIRST_HOST_REG + k);
	if (ir != MIPS_REG_ZERO) {
		emitter_->LWZ(h, CTXREG, (s32)(OFF_R + (size_t)ir * 4));
	} else {
		emitter_->LI(h, 0);
	}
	s.irReg = (int)ir;
	s.valid = true;
	s.dirty = false;
	s.age = ++tick_;
	return h;
}

PPCReg PPCRegCache::MapDirtyGPR(u8 ir) {
	if (ir == MIPS_REG_ZERO) {
		return (PPCReg)FIRST_HOST_REG;   // discard writes to r0; caller must not rely
	}
	int k = FindSlot(ir);
	if (k < 0)
		k = AllocSlot();
	Slot &s = slots_[k];
	s.irReg = (int)ir;
	s.valid = true;
	s.dirty = true;
	s.age = ++tick_;
	return (PPCReg)(FIRST_HOST_REG + k);
}

void PPCRegCache::StoreGPR(u8 ir, PPCReg h) {
	if (ir == MIPS_REG_ZERO)
		return;
	int k;
	if ((int)h >= FIRST_HOST_REG && (int)h < FIRST_HOST_REG + NUM_CACHED) {
		k = (int)h - FIRST_HOST_REG;
	} else {
		k = FindSlot(ir);
		if (k < 0)
			k = AllocSlot();
		emitter_->MR((PPCReg)(FIRST_HOST_REG + k), h);
	}
	Slot &s = slots_[k];
	s.irReg = (int)ir;
	s.valid = true;
	s.dirty = true;
	s.age = ++tick_;
}

void PPCRegCache::FlushAll() {
	for (int k = 0; k < NUM_CACHED; ++k) {
		FlushSlot(k);
		slots_[k].irReg = IR_REG_NONE;
		slots_[k].valid = false;
		slots_[k].dirty = false;
	}
}

void PPCRegCache::ClearAll() {
	for (int k = 0; k < NUM_CACHED; ++k) {
		slots_[k].irReg = IR_REG_NONE;
		slots_[k].valid = false;
		slots_[k].dirty = false;
		slots_[k].age = 0;
	}
}

// `PPCAsm` provides the stack area; offsets are (k+1)*4 relative to a dedicated save block.
void PPCRegCache::EmitSaveStaticRegisters() {
	// Implemented by PPCAsm calling STW directly; kept for parity.
}

void PPCRegCache::EmitLoadStaticRegisters() {
}

#endif // PPSSPP_ARCH(PPC)
