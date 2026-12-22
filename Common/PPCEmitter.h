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

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "Common/CommonTypes.h"

// PPC instruction emitter for the Xenon (Xbox 360) JIT backend.
//
// This covers the subset of the 64-bit PowerPC ISA that a MIPS->PPC JIT needs. The xenon
// runs a 64-bit ISA with a 32-bit ABI (-mcall-xsdk): pointers live in the low 32 bits of a
// register, and the upper half is not defined. Every encoding constant below was produced by
// powerpc-xsdk-elf-gcc -mcall-xsdk and checked with objdump; see tests/ppc_qemu.
//
// Bit numbering in the comments is the PowerPC convention (bit 0 = MSB), but all constants
// are plain little-endian-host u32 values in memory order.

int GetMemoryProtectPageSize();

namespace PPCGen {

enum PPCReg : int {
	R0 = 0, R1, R2, R3, R4, R5, R6, R7,
	R8, R9, R10, R11, R12, R13, R14, R15,
	R16, R17, R18, R19, R20, R21, R22, R23,
	R24, R25, R26, R27, R28, R29, R30, R31,
	INVALID_REG = 0x7FFFFFFF,
};

enum PPCFPReg : int {
	F0 = 0, F1, F2, F3, F4, F5, F6, F7,
	F8, F9, F10, F11, F12, F13, F14, F15,
	F16, F17, F18, F19, F20, F21, F22, F23,
	F24, F25, F26, F27, F28, F29, F30, F31,
};

enum PPCVRReg : int {
	V0 = 0, V1, V2, V3, V4, V5, V6, V7,
	V8, V9, V10, V11, V12, V13, V14, V15,
	V16, V17, V18, V19, V20, V21, V22, V23,
	V24, V25, V26, V27, V28, V29, V30, V31,
};

// Branch options (BO field).
enum : int {
	BO_DECREMENT = 16,
	BO_DECREMENT_IF_NOT_ZERO = 16,
	BO_DECREMENT_IF_ZERO = 18,
	BO_CONDITION_TRUE = 12,
	BO_CONDITION_FALSE = 4,
	BO_ALWAYS = 20,
};

// Condition register bit numbers as the hardware sees them: CR0's LT/GT/EQ/SO are 0-3,
// CR1's are 4-7, ... CR7's are 28-31.
inline int CRBit(int crField, int bit) { return crField * 4 + bit; }
enum : int { CR_LT = 0, CR_GT = 1, CR_EQ = 2, CR_SO = 3 };

enum class FixupType {
	B,      // 24-bit signed displacement, word aligned.
	BC,     // 14-bit signed displacement, word aligned.
};

struct FixupBranch {
	const u8 *ptr = nullptr;
	FixupType type = FixupType::B;
};

// Makes emitted bytes visible to instruction fetch. __builtin___clear_cache is a no-op on
// the xsdk GCC, so issue the sequence explicitly: every block, then sync, every block, then
// sync/isync. The 360's icache is not coherent with the data cache.
inline void FlushIcacheSection(const u8 *start, const u8 *end) {
#if defined(__powerpc__) || defined(__powerpc64__) || defined(__PPC__) || defined(_M_PPC)
	// dcbst writes the cache line back to memory; it must cover the whole range before sync.
	for (const u8 *p = start; p < end; p += 32) {
		__asm__ __volatile__("dcbst 0,%0" :: "r"(p) : "memory");
	}
	__asm__ __volatile__("sync" ::: "memory");
	// icbi drops the stale lines, then isync stops the current pipeline from running them.
	for (const u8 *p = start; p < end; p += 32) {
		__asm__ __volatile__("icbi 0,%0" :: "r"(p) : "memory");
	}
	__asm__ __volatile__("sync; isync" ::: "memory");
#else
	// Non-PPC hosts don't emit PPC; nothing to flush.
	(void)start;
	(void)end;
#endif
}

class PPCEmitter {
public:
	PPCEmitter() = default;
	explicit PPCEmitter(u8 *code) : code_(code), writable_(code) {}

	// Satisfies Common/CodeBlock.h: a readable/executable pointer plus a separate writable
	// pointer (they are the same on the 360, whose JIT pool is read/write/executable).
	void SetCodePointer(const u8 *ptr, u8 *writePtr) { code_ = const_cast<u8 *>(ptr); writable_ = writePtr; lastFlushEnd_ = code_; }
	u8 *GetCodePtr() const { return code_; }
	const u8 *GetCodePointer() const { return code_; }
	u8 *GetWritableCodePtr() { return writable_; }

	// ReserveCodeSpace fills the gap with NOPs so unfilled bytes are defined; Align* uses it.
	void ReserveCodeSpace(int bytes) {
		for (int i = 0; i < bytes / 4; i++)
			NOP();
	}
	const u8 *AlignCode16() {
		const uintptr_t aligned = ((uintptr_t)code_ + 15) & ~(uintptr_t)15;
		ReserveCodeSpace((int)(aligned - (uintptr_t)code_));
		return code_;
	}
	const u8 *AlignCodePage();
	void FlushIcache() { FlushIcacheSection(lastFlushEnd_, code_); lastFlushEnd_ = code_; }

	void Emit(u32 word) {
		std::memcpy(writable_, &word, sizeof(word));
		writable_ += sizeof(word);
		code_ += sizeof(word);
	}

	// ---- Simple arithmetic / logic (D-form) ----
	// addi rd,ra,si
	void ADDI(PPCReg rd, PPCReg ra, s32 si) { Emit(0x38000000u | Reg(rd) | RegA(ra) | Imm(si)); }
	void ADDIS(PPCReg rd, PPCReg ra, s32 si) { Emit(0x3C000000u | Reg(rd) | RegA(ra) | Imm(si)); }
	// addi rd,0,si
	void LI(PPCReg rd, s32 si) { ADDI(rd, R0, si); }
	// lis rd,hi
	void LIS(PPCReg rd, u32 hi) { Emit(0x3C000000u | Reg(rd) | (hi & 0xFFFF)); }

	// Loads a 32-bit (or pointer-sized) value. The upper half of the register becomes the
	// sign extension of bit 31, which is how the console defines a 32-bit pointer.
	void LI32(PPCReg rd, u32 value) {
		if ((s32)value == (s32)(s16)value) {
			LI(rd, (s32)(s16)value);
		} else {
			LIS(rd, value >> 16);
			ORI(rd, rd, value & 0xFFFF);
		}
	}
	// Like LI32, but zero-extends into the full register. LI32's lis+ori sign-extends
	// bit 31 into the upper half, which is a wild EA/branch target in 64-bit mode
	// (compiled code loads pointers with lwz for this reason). CLRLDI keeps this in
	// registers: the old STW/LWZ round trip used 0(r1), the Xenon back-chain word.
	void LI32Z(PPCReg rd, u32 value) {
		LI32(rd, value);
		CLRLDI(rd, rd, 32);
	}
	void LI64(PPCReg rd, u64 value) {
		if (value <= 0xFFFFFFFFull && (value >> 31) == 0) {
			LI32(rd, (u32)value);
			return;
		}
		LIS(rd, (u32)(value >> 48));
		ORI(rd, rd, (u32)(value >> 32) & 0xFFFF);
		SLDI(rd, rd, 32);
		ORIS(rd, rd, (u32)(value >> 16) & 0xFFFF);
		ORI(rd, rd, (u32)value & 0xFFFF);
	}

	void ORI(PPCReg ra, PPCReg rs, u32 ui) { Emit(0x60000000u | Reg(rs) | RegA(ra) | (ui & 0xFFFF)); }
	void ORIS(PPCReg ra, PPCReg rs, u32 ui) { Emit(0x64000000u | Reg(rs) | RegA(ra) | (ui & 0xFFFF)); }
	void ANDI(PPCReg ra, PPCReg rs, u32 ui) { Emit(0x70000000u | Reg(rs) | RegA(ra) | (ui & 0xFFFF)); }
	void ANDIS(PPCReg ra, PPCReg rs, u32 ui) { Emit(0x74000000u | Reg(rs) | RegA(ra) | (ui & 0xFFFF)); }
	void XORI(PPCReg ra, PPCReg rs, u32 ui) { Emit(0x68000000u | Reg(rs) | RegA(ra) | (ui & 0xFFFF)); }
	void XORIS(PPCReg ra, PPCReg rs, u32 ui) { Emit(0x6C000000u | Reg(rs) | RegA(ra) | (ui & 0xFFFF)); }
	void MULLI(PPCReg rd, PPCReg ra, s32 si) { Emit(0x1C000000u | Reg(rd) | RegA(ra) | Imm(si)); }

	// ---- Three-register arithmetic / logic (X-form) ----
	void ADD(PPCReg rd, PPCReg ra, PPCReg rb) { Emit(0x7C000214u | Reg(rd) | RegA(ra) | RegB(rb)); }
	void ADD_(PPCReg rd, PPCReg ra, PPCReg rb) { Emit(0x7C000215u | Reg(rd) | RegA(ra) | RegB(rb)); }
	void ADDC(PPCReg rd, PPCReg ra, PPCReg rb) { Emit(0x7C000014u | Reg(rd) | RegA(ra) | RegB(rb)); }
	void ADDE(PPCReg rd, PPCReg ra, PPCReg rb) { Emit(0x7C000114u | Reg(rd) | RegA(ra) | RegB(rb)); }
	void ADDME(PPCReg rd, PPCReg ra) { Emit(0x7C0001D4u | Reg(rd) | RegA(ra)); }
	void ADDZE(PPCReg rd, PPCReg ra) { Emit(0x7C000194u | Reg(rd) | RegA(ra)); }
	// subf rd,ra,rb -> rd = rb - ra
	void SUBF(PPCReg rd, PPCReg ra, PPCReg rb) { Emit(0x7C000050u | Reg(rd) | RegA(ra) | RegB(rb)); }
	// subfc rd,ra,rb -> rd = rb - ra, with carry
	void SUBFC(PPCReg rd, PPCReg ra, PPCReg rb) { Emit(0x7C000010u | Reg(rd) | RegA(ra) | RegB(rb)); }
	void SUBFE(PPCReg rd, PPCReg ra, PPCReg rb) { Emit(0x7C000110u | Reg(rd) | RegA(ra) | RegB(rb)); }
	void MULLW(PPCReg rd, PPCReg ra, PPCReg rb) { Emit(0x7C0001D6u | Reg(rd) | RegA(ra) | RegB(rb)); }
	void MULLD(PPCReg rd, PPCReg ra, PPCReg rb) { Emit(0x7C0001D2u | Reg(rd) | RegA(ra) | RegB(rb)); }
	void MULHW(PPCReg rd, PPCReg ra, PPCReg rb) { Emit(0x7C000096u | Reg(rd) | RegA(ra) | RegB(rb)); }
	void MULHWU(PPCReg rd, PPCReg ra, PPCReg rb) { Emit(0x7C000016u | Reg(rd) | RegA(ra) | RegB(rb)); }
	void DIVW(PPCReg rd, PPCReg ra, PPCReg rb) { Emit(0x7C0003D6u | Reg(rd) | RegA(ra) | RegB(rb)); }
	void DIVWU(PPCReg rd, PPCReg ra, PPCReg rb) { Emit(0x7C000396u | Reg(rd) | RegA(ra) | RegB(rb)); }
	void DIVD(PPCReg rd, PPCReg ra, PPCReg rb) { Emit(0x7C0003D2u | Reg(rd) | RegA(ra) | RegB(rb)); }
	void DIVDU(PPCReg rd, PPCReg ra, PPCReg rb) { Emit(0x7C000392u | Reg(rd) | RegA(ra) | RegB(rb)); }

	void NEG(PPCReg rd, PPCReg ra) { Emit(0x7C0000D0u | Reg(rd) | RegA(ra)); }
	void MR(PPCReg rd, PPCReg rs) { OR(rd, rs, rs); }

	// and rd,rs,rb etc.: destination is RA, first source is RS.
	void AND(PPCReg ra, PPCReg rs, PPCReg rb) { Emit(0x7C000038u | Reg(rs) | RegA(ra) | RegB(rb)); }
	void ANDC(PPCReg ra, PPCReg rs, PPCReg rb) { Emit(0x7C000078u | Reg(rs) | RegA(ra) | RegB(rb)); }
	void OR(PPCReg ra, PPCReg rs, PPCReg rb) { Emit(0x7C000378u | Reg(rs) | RegA(ra) | RegB(rb)); }
	void ORC(PPCReg ra, PPCReg rs, PPCReg rb) { Emit(0x7C000338u | Reg(rs) | RegA(ra) | RegB(rb)); }
	void XOR(PPCReg ra, PPCReg rs, PPCReg rb) { Emit(0x7C000278u | Reg(rs) | RegA(ra) | RegB(rb)); }
	void NOR(PPCReg ra, PPCReg rs, PPCReg rb) { Emit(0x7C0000F8u | Reg(rs) | RegA(ra) | RegB(rb)); }
	void NAND(PPCReg ra, PPCReg rs, PPCReg rb) { Emit(0x7C0003B8u | Reg(rs) | RegA(ra) | RegB(rb)); }
	void EQV(PPCReg ra, PPCReg rs, PPCReg rb) { Emit(0x7C000238u | Reg(rs) | RegA(ra) | RegB(rb)); }

	void SLW(PPCReg ra, PPCReg rs, PPCReg rb) { Emit(0x7C000030u | Reg(rs) | RegA(ra) | RegB(rb)); }
	void SRW(PPCReg ra, PPCReg rs, PPCReg rb) { Emit(0x7C000430u | Reg(rs) | RegA(ra) | RegB(rb)); }
	void SRAW(PPCReg ra, PPCReg rs, PPCReg rb) { Emit(0x7C000630u | Reg(rs) | RegA(ra) | RegB(rb)); }
	void SLD(PPCReg ra, PPCReg rs, PPCReg rb) { Emit(0x7C000036u | Reg(rs) | RegA(ra) | RegB(rb)); }
	void SRD(PPCReg ra, PPCReg rs, PPCReg rb) { Emit(0x7C000436u | Reg(rs) | RegA(ra) | RegB(rb)); }
	void SRAD(PPCReg ra, PPCReg rs, PPCReg rb) { Emit(0x7C000634u | Reg(rs) | RegA(ra) | RegB(rb)); }

	void CNTLZW(PPCReg ra, PPCReg rs) { Emit(0x7C000034u | Reg(rs) | RegA(ra)); }
	void EXTSB(PPCReg ra, PPCReg rs) { Emit(0x7C000774u | Reg(rs) | RegA(ra)); }
	void EXTSH(PPCReg ra, PPCReg rs) { Emit(0x7C000734u | Reg(rs) | RegA(ra)); }
	void EXTSW(PPCReg ra, PPCReg rs) { Emit(0x7C0007B4u | Reg(rs) | RegA(ra)); }

	// ---- Immediate shifts / rotates ----
	// M-form: the shift and both masks are 5-bit values.
	void RLWINM(PPCReg ra, PPCReg rs, int sh, int mb, int me) {
		Emit(0x54000000u | Reg(rs) | RegA(ra) | ((u32)(sh & 31) << 11) | ((u32)(mb & 31) << 6) | ((u32)(me & 31) << 1));
	}
	void RLWIMI(PPCReg ra, PPCReg rs, int sh, int mb, int me) {
		Emit(0x50000000u | Reg(rs) | RegA(ra) | ((u32)(sh & 31) << 11) | ((u32)(mb & 31) << 6) | ((u32)(me & 31) << 1));
	}
	void RLWNM(PPCReg ra, PPCReg rs, PPCReg rb, int mb, int me) {
		Emit(0x5C000000u | Reg(rs) | RegA(ra) | RegB(rb) | ((u32)(mb & 31) << 6) | ((u32)(me & 31) << 1));
	}
	void SLWI(PPCReg ra, PPCReg rs, int sh) { RLWINM(ra, rs, sh, 0, 31 - sh); }
	void SRWI(PPCReg ra, PPCReg rs, int sh) { RLWINM(ra, rs, 32 - sh, sh, 31); }
	void ROTLWI(PPCReg ra, PPCReg rs, int sh) { RLWINM(ra, rs, sh, 0, 31); }
	void CLRLWI(PPCReg ra, PPCReg rs, int n) { RLWINM(ra, rs, 0, n, 31); }
	void CLRRWI(PPCReg ra, PPCReg rs, int n) { RLWINM(ra, rs, 0, 0, 31 - n); }
	void SRAWI(PPCReg ra, PPCReg rs, int sh) { Emit(0x7C000670u | Reg(rs) | RegA(ra) | ((u32)(sh & 31) << 11)); }

	// MD-form shift amounts are 6 bits. The high bit lives in bit 1 of the word and the
	// field's high bit lives in bit 5; verified against the xsdk assembler for 0/31/32/63.
	void RLDICL(PPCReg ra, PPCReg rs, int sh, int mb) {
		Emit(0x78000000u | Reg(rs) | RegA(ra) | MDShift(sh) | MDMask(mb));
	}
	void RLDICR(PPCReg ra, PPCReg rs, int sh, int me) {
		Emit(0x78000004u | Reg(rs) | RegA(ra) | MDShift(sh) | MDMask(me));
	}
	void RLDIMI(PPCReg ra, PPCReg rs, int sh, int mb) {
		Emit(0x7800000Cu | Reg(rs) | RegA(ra) | MDShift(sh) | MDMask(mb));
	}
	void SLDI(PPCReg ra, PPCReg rs, int sh) { RLDICR(ra, rs, sh, 63 - sh); }
	void SRDI(PPCReg ra, PPCReg rs, int sh) { RLDICL(ra, rs, 64 - sh, sh); }
	void CLRLDI(PPCReg ra, PPCReg rs, int n) { RLDICL(ra, rs, 0, n); }
	void CLRRDI(PPCReg ra, PPCReg rs, int n) { RLDICR(ra, rs, 0, 63 - n); }

	// ---- Compares ----
	// cmpwi bf,ra,si
	void CMPWI(PPCReg ra, s32 si, int crField = 0) {
		Emit(0x2C000000u | ((u32)(crField & 7) << 23) | RegA(ra) | Imm(si));
	}
	void CMPDI(PPCReg ra, s32 si, int crField = 0) {
		Emit(0x2C200000u | ((u32)(crField & 7) << 23) | RegA(ra) | Imm(si));
	}
	void CMPLWI(PPCReg ra, u32 ui, int crField = 0) {
		Emit(0x28000000u | ((u32)(crField & 7) << 23) | RegA(ra) | (ui & 0xFFFF));
	}
	void CMPLDI(PPCReg ra, u32 ui, int crField = 0) {
		Emit(0x28200000u | ((u32)(crField & 7) << 23) | RegA(ra) | (ui & 0xFFFF));
	}
	// cmpw bf,ra,rb
	void CMPW(PPCReg ra, PPCReg rb, int crField = 0) {
		Emit(0x7C000000u | ((u32)(crField & 7) << 23) | RegA(ra) | RegB(rb));
	}
	void CMPD(PPCReg ra, PPCReg rb, int crField = 0) {
		Emit(0x7C200000u | ((u32)(crField & 7) << 23) | RegA(ra) | RegB(rb));
	}
	void CMPLW(PPCReg ra, PPCReg rb, int crField = 0) {
		Emit(0x7C000040u | ((u32)(crField & 7) << 23) | RegA(ra) | RegB(rb));
	}
	void CMPLD(PPCReg ra, PPCReg rb, int crField = 0) {
		Emit(0x7C200040u | ((u32)(crField & 7) << 23) | RegA(ra) | RegB(rb));
	}

	// ---- Loads and stores (D-form / DS-form) ----
	void LWZ(PPCReg rd, PPCReg ra, s32 d) { Emit(0x80000000u | Reg(rd) | RegA(ra) | Imm(d)); }
	void LWZU(PPCReg rd, PPCReg ra, s32 d) { Emit(0x84000000u | Reg(rd) | RegA(ra) | Imm(d)); }
	void LBZ(PPCReg rd, PPCReg ra, s32 d) { Emit(0x88000000u | Reg(rd) | RegA(ra) | Imm(d)); }
	void LHZ(PPCReg rd, PPCReg ra, s32 d) { Emit(0xA0000000u | Reg(rd) | RegA(ra) | Imm(d)); }
	void LHA(PPCReg rd, PPCReg ra, s32 d) { Emit(0xA8000000u | Reg(rd) | RegA(ra) | Imm(d)); }
	void STW(PPCReg rs, PPCReg ra, s32 d) { Emit(0x90000000u | Reg(rs) | RegA(ra) | Imm(d)); }
	void STWU(PPCReg rs, PPCReg ra, s32 d) { Emit(0x94000000u | Reg(rs) | RegA(ra) | Imm(d)); }
	void STB(PPCReg rs, PPCReg ra, s32 d) { Emit(0x98000000u | Reg(rs) | RegA(ra) | Imm(d)); }
	void STH(PPCReg rs, PPCReg ra, s32 d) { Emit(0xB0000000u | Reg(rs) | RegA(ra) | Imm(d)); }
	void LFD(PPCFPReg fd, PPCReg ra, s32 d) { Emit(0xC8000000u | Reg(fd) | RegA(ra) | Imm(d)); }
	void LFS(PPCFPReg fd, PPCReg ra, s32 d) { Emit(0xC0000000u | Reg(fd) | RegA(ra) | Imm(d)); }
	void STFD(PPCFPReg fs, PPCReg ra, s32 d) { Emit(0xD8000000u | Reg(fs) | RegA(ra) | Imm(d)); }
	void STFS(PPCFPReg fs, PPCReg ra, s32 d) { Emit(0xD0000000u | Reg(fs) | RegA(ra) | Imm(d)); }
	void LFDU(PPCFPReg fd, PPCReg ra, s32 d) { Emit(0xCC000000u | Reg(fd) | RegA(ra) | Imm(d)); }
	void LFSU(PPCFPReg fd, PPCReg ra, s32 d) { Emit(0xC4000000u | Reg(fd) | RegA(ra) | Imm(d)); }
	void STFDU(PPCFPReg fs, PPCReg ra, s32 d) { Emit(0xDC000000u | Reg(fs) | RegA(ra) | Imm(d)); }
	void STFSU(PPCFPReg fs, PPCReg ra, s32 d) { Emit(0xD4000000u | Reg(fs) | RegA(ra) | Imm(d)); }
	void LHAU(PPCReg rd, PPCReg ra, s32 d) { Emit(0xAC000000u | Reg(rd) | RegA(ra) | Imm(d)); }

	// ---- Floating point (A-form / X-form) ----
	// Single precision: fadds fd,fa,fb
	void FADDS(PPCFPReg fd, PPCFPReg fa, PPCFPReg fb) { Emit(0xEC00002Au | Reg(fd) | RegA(fa) | RegB(fb)); }
	void FSUBS(PPCFPReg fd, PPCFPReg fa, PPCFPReg fb) { Emit(0xEC000028u | Reg(fd) | RegA(fa) | RegB(fb)); }
	void FMULS(PPCFPReg fd, PPCFPReg fa, PPCFPReg fc) { Emit(0xEC000032u | Reg(fd) | RegA(fa) | RegC(fc)); }
	void FDIVS(PPCFPReg fd, PPCFPReg fa, PPCFPReg fb) { Emit(0xEC000024u | Reg(fd) | RegA(fa) | RegB(fb)); }
	// fmadds fd,fa,fc,fb -> fd = fa * fc + fb
	void FMADDS(PPCFPReg fd, PPCFPReg fa, PPCFPReg fc, PPCFPReg fb) { Emit(0xEC00003Au | Reg(fd) | RegA(fa) | RegB(fb) | RegC(fc)); }
	// Double precision
	void FADD(PPCFPReg fd, PPCFPReg fa, PPCFPReg fb) { Emit(0xFC00002Au | Reg(fd) | RegA(fa) | RegB(fb)); }
	void FSUB(PPCFPReg fd, PPCFPReg fa, PPCFPReg fb) { Emit(0xFC000028u | Reg(fd) | RegA(fa) | RegB(fb)); }
	void FMUL(PPCFPReg fd, PPCFPReg fa, PPCFPReg fc) { Emit(0xFC000032u | Reg(fd) | RegA(fa) | RegC(fc)); }
	void FDIV(PPCFPReg fd, PPCFPReg fa, PPCFPReg fb) { Emit(0xFC000024u | Reg(fd) | RegA(fa) | RegB(fb)); }
	// fmadd fd,fa,fc,fb -> fd = fa * fc + fb
	void FMADD(PPCFPReg fd, PPCFPReg fa, PPCFPReg fc, PPCFPReg fb) { Emit(0xFC00003Au | Reg(fd) | RegA(fa) | RegB(fb) | RegC(fc)); }
	void FMSUB(PPCFPReg fd, PPCFPReg fa, PPCFPReg fc, PPCFPReg fb) { Emit(0xFC000038u | Reg(fd) | RegA(fa) | RegB(fb) | RegC(fc)); }

	// frsp fd,fb: round to single precision
	void FRSP(PPCFPReg fd, PPCFPReg fb) { Emit(0xFC000018u | Reg(fd) | RegB(fb)); }
	// Round to integer (to double), then convert.
	void FRIM(PPCFPReg fd, PPCFPReg fb) { Emit(0xFC0003D0u | Reg(fd) | RegB(fb)); }
	void FRIP(PPCFPReg fd, PPCFPReg fb) { Emit(0xFC000390u | Reg(fd) | RegB(fb)); }
	void FRIZ(PPCFPReg fd, PPCFPReg fb) { Emit(0xFC000350u | Reg(fd) | RegB(fb)); }
	// fctiwz fd,fb: convert to 32-bit int (round to zero); result in the low half of the FPR.
	void FCTIWZ(PPCFPReg fd, PPCFPReg fb) { Emit(0xFC00001Eu | Reg(fd) | RegB(fb)); }
	// fcfid fd,fb: convert 64-bit integer to double
	void FCFID(PPCFPReg fd, PPCFPReg fb) { Emit(0xFC00069Cu | Reg(fd) | RegB(fb)); }
	// fmr fd,fb
	void FMR(PPCFPReg fd, PPCFPReg fb) { Emit(0xFC000090u | Reg(fd) | RegB(fb)); }
	void FNEG(PPCFPReg fd, PPCFPReg fb) { Emit(0xFC000050u | Reg(fd) | RegB(fb)); }
	void FABS(PPCFPReg fd, PPCFPReg fb) { Emit(0xFC000210u | Reg(fd) | RegB(fb)); }

	// ---- AltiVec (VMX) ----
	// Encodings from powerpc-xsdk-elf-gcc -mcpu=cell -maltivec, checked in tests/ppc_qemu.
	void LVX(PPCVRReg vd, PPCReg ra, PPCReg rb) { Emit(0x7C0000CEu | Reg(vd) | RegA(ra) | RegB(rb)); }
	void LVXL(PPCVRReg vd, PPCReg ra, PPCReg rb) { Emit(0x7C0002CEu | Reg(vd) | RegA(ra) | RegB(rb)); }
	void STVX(PPCVRReg vs, PPCReg ra, PPCReg rb) { Emit(0x7C0001CEu | Reg(vs) | RegA(ra) | RegB(rb)); }
	void STVXL(PPCVRReg vs, PPCReg ra, PPCReg rb) { Emit(0x7C0003CEu | Reg(vs) | RegA(ra) | RegB(rb)); }
	void LVEWX(PPCVRReg vd, PPCReg ra, PPCReg rb) { Emit(0x7C00008Eu | Reg(vd) | RegA(ra) | RegB(rb)); }
	void LVEBX(PPCVRReg vd, PPCReg ra, PPCReg rb) { Emit(0x7C00000Eu | Reg(vd) | RegA(ra) | RegB(rb)); }
	void STVEBX(PPCVRReg vs, PPCReg ra, PPCReg rb) { Emit(0x7C00010Eu | Reg(vs) | RegA(ra) | RegB(rb)); }
	void VADDUWM(PPCVRReg vd, PPCVRReg va, PPCVRReg vb) { Emit(0x10000080u | Reg(vd) | RegA(va) | RegB(vb)); }
	void VSUBUWM(PPCVRReg vd, PPCVRReg va, PPCVRReg vb) { Emit(0x10000480u | Reg(vd) | RegA(va) | RegB(vb)); }
	void VXOR(PPCVRReg vd, PPCVRReg va, PPCVRReg vb) { Emit(0x100004C4u | Reg(vd) | RegA(va) | RegB(vb)); }
	void VAND(PPCVRReg vd, PPCVRReg va, PPCVRReg vb) { Emit(0x10000404u | Reg(vd) | RegA(va) | RegB(vb)); }
	void VOR(PPCVRReg vd, PPCVRReg va, PPCVRReg vb) { Emit(0x10000484u | Reg(vd) | RegA(va) | RegB(vb)); }
	void VANDC(PPCVRReg vd, PPCVRReg va, PPCVRReg vb) { Emit(0x10000444u | Reg(vd) | RegA(va) | RegB(vb)); }

	// Floating point.
	void VADDFP(PPCVRReg vd, PPCVRReg va, PPCVRReg vb) { Emit(0x1000000Au | Reg(vd) | RegA(va) | RegB(vb)); }
	void VSUBFP(PPCVRReg vd, PPCVRReg va, PPCVRReg vb) { Emit(0x1000004Au | Reg(vd) | RegA(va) | RegB(vb)); }
	void VMAXFP(PPCVRReg vd, PPCVRReg va, PPCVRReg vb) { Emit(0x1000040Au | Reg(vd) | RegA(va) | RegB(vb)); }
	void VMINFP(PPCVRReg vd, PPCVRReg va, PPCVRReg vb) { Emit(0x1000044Au | Reg(vd) | RegA(va) | RegB(vb)); }
	// Compare: all-ones per lane where the predicate holds, zero otherwise (false when unordered).
	void VCMPEQFP(PPCVRReg vd, PPCVRReg va, PPCVRReg vb) { Emit(0x100000C6u | Reg(vd) | RegA(va) | RegB(vb)); }
	void VCMPGTFP(PPCVRReg vd, PPCVRReg va, PPCVRReg vb) { Emit(0x100002C6u | Reg(vd) | RegA(va) | RegB(vb)); }
	void VCMPGEFP(PPCVRReg vd, PPCVRReg va, PPCVRReg vb) { Emit(0x100001C6u | Reg(vd) | RegA(va) | RegB(vb)); }
	void VSPLTW(PPCVRReg vd, PPCVRReg vb, int uimm) { Emit(0x1000028Cu | Reg(vd) | RegB(vb) | ((u32)(uimm & 3) << 16)); }
	void VSPLTH(PPCVRReg vd, PPCVRReg vb, int uimm) { Emit(0x1000024Cu | Reg(vd) | RegB(vb) | ((u32)(uimm & 7) << 16)); }
	void VSPLTB(PPCVRReg vd, PPCVRReg vb, int uimm) { Emit(0x1000020Cu | Reg(vd) | RegB(vb) | ((u32)(uimm & 15) << 16)); }
	void VSPLTISW(PPCVRReg vd, int simm) { Emit(0x1000038Cu | Reg(vd) | (((u32)simm & 0x1F) << 16)); }
	// vcfsx/vcfux/vctsxs/vctuxs vd,uimm,vb: the UIMM sits in the VB field, the source in VA.
	// vcfsx/vcfux/vctsxs/vctuxs vD,vB,UIMM: the immediate sits in the vA field.
	void VCFSX(PPCVRReg vd, int uimm, PPCVRReg vb) { Emit(0x1000034Au | Reg(vd) | RegB(vb) | ((u32)(uimm & 31) << 16)); }
	void VCFUX(PPCVRReg vd, int uimm, PPCVRReg vb) { Emit(0x1000030Au | Reg(vd) | RegB(vb) | ((u32)(uimm & 31) << 16)); }
	void VCTSXS(PPCVRReg vd, int uimm, PPCVRReg vb) { Emit(0x100003CAu | Reg(vd) | RegB(vb) | ((u32)(uimm & 31) << 16)); }
	void VCTUXS(PPCVRReg vd, int uimm, PPCVRReg vb) { Emit(0x1000038Au | Reg(vd) | RegB(vb) | ((u32)(uimm & 31) << 16)); }
	void VMADDFP(PPCVRReg vd, PPCVRReg va, PPCVRReg vc, PPCVRReg vb) { Emit(0x1000082Eu | Reg(vd) | RegA(va) | RegB(vb) | RegC(vc)); }
	void VNMSUBFP(PPCVRReg vd, PPCVRReg va, PPCVRReg vc, PPCVRReg vb) { Emit(0x1000082Fu | Reg(vd) | RegA(va) | RegB(vb) | RegC(vc)); }
	// vperm vD,vA,vB,vC - the XO is 0x2B; bit 6 belongs to the vC field.
	void VPERM(PPCVRReg vd, PPCVRReg va, PPCVRReg vb, PPCVRReg vc) { Emit(0x1000002Bu | Reg(vd) | RegA(va) | RegB(vb) | RegC(vc)); }
	void VSLDOI(PPCVRReg vd, PPCVRReg va, PPCVRReg vb, int sh) { Emit(0x1000002Cu | Reg(vd) | RegA(va) | RegB(vb) | ((u32)(sh & 15) << 6)); }
	void VMRGHW(PPCVRReg vd, PPCVRReg va, PPCVRReg vb) { Emit(0x1000008Cu | Reg(vd) | RegA(va) | RegB(vb)); }
	void VMRGLW(PPCVRReg vd, PPCVRReg va, PPCVRReg vb) { Emit(0x1000018Cu | Reg(vd) | RegA(va) | RegB(vb)); }
	void VMRGHB(PPCVRReg vd, PPCVRReg va, PPCVRReg vb) { Emit(0x1000000Cu | Reg(vd) | RegA(va) | RegB(vb)); }
	void VMRGLB(PPCVRReg vd, PPCVRReg va, PPCVRReg vb) { Emit(0x1000010Cu | Reg(vd) | RegA(va) | RegB(vb)); }
	void VPKSWSS(PPCVRReg vd, PPCVRReg va, PPCVRReg vb) { Emit(0x100001CEu | Reg(vd) | RegA(va) | RegB(vb)); }
	void VPKSWUS(PPCVRReg vd, PPCVRReg va, PPCVRReg vb) { Emit(0x1000014Eu | Reg(vd) | RegA(va) | RegB(vb)); }
	void VPKUWUS(PPCVRReg vd, PPCVRReg va, PPCVRReg vb) { Emit(0x100000CEu | Reg(vd) | RegA(va) | RegB(vb)); }
	// DS-form: the low two displacement bits must be zero.
	void LD(PPCReg rd, PPCReg ra, s32 d) { Emit(0xE8000000u | Reg(rd) | RegA(ra) | (u32)(d & 0xFFFC)); }
	void STD(PPCReg rs, PPCReg ra, s32 d) { Emit(0xF8000000u | Reg(rs) | RegA(ra) | (u32)(d & 0xFFFC)); }

	void LWARX(PPCReg rd, PPCReg ra, PPCReg rb) { Emit(0x7C000028u | Reg(rd) | RegA(ra) | RegB(rb)); }
	void STWCX(PPCReg rd, PPCReg ra, PPCReg rb) { Emit(0x7C00012Du | Reg(rd) | RegA(ra) | RegB(rb)); }
	void LWBRX(PPCReg rd, PPCReg ra, PPCReg rb) { Emit(0x7C00042Cu | Reg(rd) | RegA(ra) | RegB(rb)); }
	void STWBRX(PPCReg rd, PPCReg ra, PPCReg rb) { Emit(0x7C00052Cu | Reg(rd) | RegA(ra) | RegB(rb)); }
	void LHBRX(PPCReg rd, PPCReg ra, PPCReg rb) { Emit(0x7C00062Cu | Reg(rd) | RegA(ra) | RegB(rb)); }
	void STHBRX(PPCReg rd, PPCReg ra, PPCReg rb) { Emit(0x7C00072Cu | Reg(rd) | RegA(ra) | RegB(rb)); }

	// ---- Branches ----
	// Unconditional, displacement patched by SetJumpTarget. BL also writes LR.
	FixupBranch B() {
		const u8 *p = code_;
		Emit(0x48000000u);
		return { p, FixupType::B };
	}
	FixupBranch BL() {
		const u8 *p = code_;
		Emit(0x48000001u);
		return { p, FixupType::B };
	}
	FixupBranch BC(int bo, int bi) {
		const u8 *p = code_;
		Emit(0x40000000u | ((u32)(bo & 31) << 21) | ((u32)(bi & 31) << 16));
		return { p, FixupType::BC };
	}
	FixupBranch BEQ(int crField = 0) { return BC(BO_CONDITION_TRUE, CRBit(crField, CR_EQ)); }
	FixupBranch BNE(int crField = 0) { return BC(BO_CONDITION_FALSE, CRBit(crField, CR_EQ)); }
	FixupBranch BLT(int crField = 0) { return BC(BO_CONDITION_TRUE, CRBit(crField, CR_LT)); }
	FixupBranch BGE(int crField = 0) { return BC(BO_CONDITION_FALSE, CRBit(crField, CR_LT)); }
	FixupBranch BGT(int crField = 0) { return BC(BO_CONDITION_TRUE, CRBit(crField, CR_GT)); }
	FixupBranch BLE(int crField = 0) { return BC(BO_CONDITION_FALSE, CRBit(crField, CR_GT)); }

	void BLR() { Emit(0x4E800020u); }
	void BLRL() { Emit(0x4E800021u); }
	void BCTR() { Emit(0x4E800420u); }
	void BCTRL() { Emit(0x4E800421u); }

	bool BInRange(const u8 *target) const {
		const ptrdiff_t delta = target - code_;
		return delta >= -(1 << 25) && delta < (1 << 25);
	}

	void SetJumpTarget(FixupBranch fixup) {
		SetJumpTargetTo(fixup, code_);
	}

	void SetJumpTargetTo(FixupBranch fixup, const u8 *target) {
		u8 *const at = const_cast<u8 *>(fixup.ptr) + (writable_ - code_);
		u32 word;
		std::memcpy(&word, at, sizeof(word));
		const ptrdiff_t delta = target - fixup.ptr;
		if (fixup.type == FixupType::B) {
			assert((delta & 3) == 0);
			assert(delta >= -(1 << 25) && delta < (1 << 25));
			word = (word & ~0x03FFFFFCu) | ((u32)delta & 0x03FFFFFCu);
		} else {
			assert((delta & 3) == 0);
			assert(delta >= -(1 << 15) && delta < (1 << 15));
			word = (word & ~0xFFFCu) | ((u32)delta & 0xFFFCu);
		}
		std::memcpy(at, &word, sizeof(word));
	}

	// ---- Calls ----
	// The Xenon ABI hands the callee a save slot in the *caller's* frame at 4(r1): a
	// function entered with r1 = C does stwu r1,-size(r1) and writes LR to size+4(r1) ==
	// C+4. So a block that calls out must own a frame of at least 8 bytes, or the callee
	// overwrites the LR its C++ caller saved. aarch64/x86 hosts don't have this problem.
	//
	// size should be 16-byte aligned and at least 80; the ABI also gives the callee
	// outgoing stack argument slots at 84+8k(r1), low word of each slot.
	void CallFrame(int size = 80) {
		assert((size & 15) == 0);
		assert(size >= 8);
		MFLR(R0);
		STWU(R1, R1, -size);
		STW(R0, R1, size + 4);
	}

	// Restores LR, drops the frame and returns to the block's caller.
	void ReturnFrame(int size = 80) {
		assert((size & 15) == 0);
		LWZ(R0, R1, size + 4);
		ADDI(R1, R1, size);
		MTLR(R0);
		BLR();
	}

	// Indirect call through CTR. CallFrame() must already be active (see above).
	void CallFunction(PPCReg scratch, const void *func) {
		LI32(scratch, (u32)(uintptr_t)func);
		MTCTR(scratch);
		BCTRL();
	}

	// Frame size for a call with `argc` arguments: 8 register slots, then 8 bytes of stack
	// per extra argument, on top of the 80-byte Xenon frame.
	static int FrameForArgs(int argc) {
		const int stack = argc > 8 ? argc - 8 : 0;
		return (80 + 8 * stack + 15) & ~15;
	}

	// ---- System / special registers ----
	void MFCR(PPCReg rd) { Emit(0x7C000026u | Reg(rd)); }
	void MTCRF(int fxm, PPCReg rs) { Emit(0x7C000120u | Reg(rs) | ((u32)(fxm & 0xFF) << 12)); }
	void MFSPR(PPCReg rd, int spr) {
		Emit(0x7C0002A6u | Reg(rd) | (((u32)(spr & 31)) << 16) | (((u32)(spr >> 5) & 31) << 11));
	}
	void MTSPR(int spr, PPCReg rs) {
		Emit(0x7C0003A6u | Reg(rs) | (((u32)(spr & 31)) << 16) | (((u32)(spr >> 5) & 31) << 11));
	}
	void MFLR(PPCReg rd) { MFSPR(rd, 8); }
	void MTLR(PPCReg rs) { MTSPR(8, rs); }
	void MFCTR(PPCReg rd) { MFSPR(rd, 9); }
	void MTCTR(PPCReg rs) { MTSPR(9, rs); }

	void SYNC() { Emit(0x7C0004ACu); }
	void ISYNC() { Emit(0x4C00012Cu); }
	void ICBI(PPCReg ra, PPCReg rb) { Emit(0x7C0007ACu | RegA(ra) | RegB(rb)); }
	void DCBST(PPCReg ra, PPCReg rb) { Emit(0x7C00006Cu | RegA(ra) | RegB(rb)); }
	void SC() { Emit(0x44000002u); }
	void NOP() { Emit(0x60000000u); }

	// ---- Condition register logical ops ----
	void CRAND(int bt, int ba, int bb) { Emit(0x4C000202u | CRRegs(bt, ba, bb)); }
	void CRANDC(int bt, int ba, int bb) { Emit(0x4C000102u | CRRegs(bt, ba, bb)); }
	void CREQV(int bt, int ba, int bb) { Emit(0x4C000242u | CRRegs(bt, ba, bb)); }
	void CRNAND(int bt, int ba, int bb) { Emit(0x4C0001C2u | CRRegs(bt, ba, bb)); }
	void CRNOR(int bt, int ba, int bb) { Emit(0x4C000042u | CRRegs(bt, ba, bb)); }
	void CROR(int bt, int ba, int bb) { Emit(0x4C000382u | CRRegs(bt, ba, bb)); }
	void CRORC(int bt, int ba, int bb) { Emit(0x4C000342u | CRRegs(bt, ba, bb)); }
	void CRXOR(int bt, int ba, int bb) { Emit(0x4C000182u | CRRegs(bt, ba, bb)); }

	// Flushes everything emitted since `start` (inclusive) through the current position.
	void FlushIcacheFrom(const u8 *start) {
		FlushIcacheSection(start, code_);
	}

private:
	static u32 Reg(int r) { return ((u32)(r & 31)) << 21; }
	static u32 RegA(int r) { return ((u32)(r & 31)) << 16; }
	static u32 RegB(int r) { return ((u32)(r & 31)) << 11; }
	static u32 RegC(int r) { return ((u32)(r & 31)) << 6; }
	static u32 Imm(s32 i) { return (u32)i & 0xFFFF; }
	static u32 MDShift(int sh) { return ((u32)(sh & 31) << 11) | (((u32)sh >> 5) & 1) << 1; }
	static u32 MDMask(int m) { return ((u32)(m & 31) << 6) | ((((u32)m >> 5) & 1) << 5); }
	static u32 CRRegs(int bt, int ba, int bb) {
		return ((u32)(bt & 31) << 21) | ((u32)(ba & 31) << 16) | ((u32)(bb & 31) << 11);
	}

	u8 *code_ = nullptr;
	u8 *writable_ = nullptr;
	u8 *lastFlushEnd_ = nullptr;
};

inline const u8 *PPCEmitter::AlignCodePage() {
	const int page_size = GetMemoryProtectPageSize();
	const uintptr_t cur = (uintptr_t)code_;
	const uintptr_t aligned = (cur + (uintptr_t)page_size - 1) & ~((uintptr_t)page_size - 1);
	ReserveCodeSpace((int)(aligned - cur));
	return code_;
}

}  // namespace PPCGen
