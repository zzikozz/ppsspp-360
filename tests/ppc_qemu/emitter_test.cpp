// Differential smoke test for Common/PPCEmitter.h: every block is emitted at runtime,
// flushed, and executed as a console-ABI (powerpc-xsdk-elf -mcall-xsdk) process under
// qemu-ppc64abi32. That makes the encodings, the Xenon frame, and the call path all
// observable on the Windows host without a 360.

#include "Common/PPCEmitter.h"
#include "Core/MIPS/PPC/PPCVec4Perm.h"

#include "host.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>

using namespace PPCGen;

namespace {

using Fn0 = u32 (*)();
using FnU32 = u32 (*)(u32);
using FnU64 = u64 (*)(u64);
using Fn0U64 = u64 (*)();
using FnU32x2 = u32 (*)(u32, u32);
using FnLoad = u32 (*)(const u8*);
using FnStore = void (*)(u32, u8*);
using FnPtr = void (*)(u32*);

int g_failures = 0;
int g_checks = 0;

// Sign bits for the Vec4 multiply/scale sequence tests (see the JIT's VMX lowering).
alignas(16) static const u32 kVmxSignMask[4] = { 0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u };

void Check(const char* name, bool ok, u64 got, u64 want) {
    ++g_checks;
    if (ok) {
        std::printf("PPC-EMIT OK   %-28s 0x%llx\n", name, (unsigned long long)got);
        return;
    }
    std::printf("PPC-EMIT FAIL %-28s got 0x%llx want 0x%llx\n", name,
                (unsigned long long)got, (unsigned long long)want);
    ++g_failures;
}

u32 TimesTwo(u32 x) { return x * 2; }
u64 PlusOne64(u64 x) { return x + 1; }
int Sum9(int a, int b, int c, int d, int e, int f, int g, int h, int i) {
    return a + b + c + d + e + f + g + h + i;
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("PPC-EMIT begin: xsdk ABI, %zu MiB pool\n", host::PoolBytes() >> 20);
    if (!host::PoolInit()) {
        std::printf("PPC-EMIT FAIL pool\n");
        return 1;
    }

    PPCEmitter e(static_cast<u8*>(host::PoolBase()));

    // 1. addi / li
    {
        const u8* const b = e.GetCodePtr();
        e.LI(R3, 40);
        e.ADDI(R3, R3, 2);
        e.BLR();
        e.FlushIcacheFrom(b);
        const u32 got = reinterpret_cast<Fn0>(b)();
        Check("li/addi", got == 42, got, 42);
    }

    // 2. lwz from memory
    {
        const u8* const b = e.GetCodePtr();
        e.LWZ(R3, R3, 0);
        e.BLR();
        e.FlushIcacheFrom(b);
        const u8 in[4] = {0x12, 0x34, 0x56, 0x78};
        const u32 got = reinterpret_cast<FnLoad>(b)(in);
        Check("lwz", got == 0x12345678u, got, 0x12345678u);
    }

    // 3. stw to memory
    {
        const u8* const b = e.GetCodePtr();
        e.STW(R3, R4, 0);
        e.BLR();
        e.FlushIcacheFrom(b);
        u8 out[4] = {};
        reinterpret_cast<FnStore>(b)(0x01020304u, out);
        const u32 bytes = (u32)out[0] << 24 | (u32)out[1] << 16 | (u32)out[2] << 8 | out[3];
        Check("stw", bytes == 0x01020304u, bytes, 0x01020304u);
    }

    // 4. cmpwi + beq, both directions
    {
        const u8* const b = e.GetCodePtr();
        e.CMPWI(R3, 7);
        const FixupBranch notSeven = e.BNE();
        e.LI(R3, 1);
        const FixupBranch done = e.B();
        e.SetJumpTarget(notSeven);
        e.LI(R3, 0);
        e.SetJumpTarget(done);
        e.BLR();
        e.FlushIcacheFrom(b);
        const u32 seven = reinterpret_cast<FnU32>(b)(7);
        const u32 six = reinterpret_cast<FnU32>(b)(6);
        Check("cmpwi/bne", seven == 1 && six == 0, (u64)seven << 1 | six, 0b10u);
    }

    // 5. blt is signed, not unsigned
    {
        const u8* const b = e.GetCodePtr();
        e.CMPWI(R3, 0);
        const FixupBranch negative = e.BLT();
        e.LI(R3, 0);
        const FixupBranch done = e.B();
        e.SetJumpTarget(negative);
        e.LI(R3, 1);
        e.SetJumpTarget(done);
        e.BLR();
        e.FlushIcacheFrom(b);
        const u32 neg = reinterpret_cast<FnU32>(b)(0xFFFFFFFFu);
        const u32 pos = reinterpret_cast<FnU32>(b)(5);
        Check("blt signed", neg == 1 && pos == 0, (u64)neg << 1 | pos, 0b10u);
    }

    // 6. sldi (MD-form), the 64-bit shift that distinguishes the ISA from PPC32
    {
        const u8* const b = e.GetCodePtr();
        e.SLDI(R3, R3, 32);
        e.ORI(R3, R3, 2);
        e.BLR();
        e.FlushIcacheFrom(b);
        const u64 got = reinterpret_cast<FnU64>(b)(1);
        Check("sldi", got == 0x100000002ull, got, 0x100000002ull);
    }

    // 7. srwi
    {
        const u8* const b = e.GetCodePtr();
        e.SRWI(R3, R3, 4);
        e.BLR();
        e.FlushIcacheFrom(b);
        const u32 got = reinterpret_cast<FnU32>(b)(0x12345678u);
        Check("srwi", got == 0x01234567u, got, 0x01234567u);
    }

    // 8. clrlwi
    {
        const u8* const b = e.GetCodePtr();
        e.CLRLWI(R3, R3, 8);
        e.BLR();
        e.FlushIcacheFrom(b);
        const u32 got = reinterpret_cast<FnU32>(b)(0xFFFFFFFFu);
        Check("clrlwi", got == 0x00FFFFFFu, got, 0x00FFFFFFu);
    }

    // 9. extsb / ext sh sign extension
    {
        const u8* const b = e.GetCodePtr();
        e.EXTSB(R3, R3);
        e.BLR();
        e.FlushIcacheFrom(b);
        const u32 got = reinterpret_cast<FnU32>(b)(0xFFu);
        Check("extsb", got == 0xFFFFFFFFu, got, 0xFFFFFFFFu);

        const u8* const c = e.GetCodePtr();
        e.EXTSH(R3, R3);
        e.BLR();
        e.FlushIcacheFrom(c);
        const u32 got2 = reinterpret_cast<FnU32>(c)(0x8000u);
        Check("extsh", got2 == 0xFFFF8000u, got2, 0xFFFF8000u);
    }

    // 10. extsw
    {
        const u8* const b = e.GetCodePtr();
        e.EXTSW(R3, R3);
        e.BLR();
        e.FlushIcacheFrom(b);
        const u64 got = reinterpret_cast<FnU64>(b)(0xFFFFFFFFull);
        Check("extsw", got == 0xFFFFFFFFFFFFFFFFull, got, 0xFFFFFFFFFFFFFFFFull);
    }

    // 11. li64 constant materialization
    {
        const u8* const b = e.GetCodePtr();
        e.LI64(R3, 0x123456789ABCDEF0ull);
        e.BLR();
        e.FlushIcacheFrom(b);
        const u64 got = reinterpret_cast<FnU64>(b)(0);
        Check("li64", got == 0x123456789ABCDEF0ull, got, 0x123456789ABCDEF0ull);
    }

    // 12. call a C++ helper through the Xenon frame
    {
        const u8* const b = e.GetCodePtr();
        e.CallFrame();
        e.LI(R3, 21);
        e.CallFunction(R12, reinterpret_cast<const void*>(&TimesTwo));
        e.ADDI(R3, R3, 1);
        e.ReturnFrame();
        e.FlushIcacheFrom(b);
        const u32 got = reinterpret_cast<Fn0>(b)();
        Check("call helper", got == 43, got, 43);
    }

    // 13. 64-bit argument into a helper, proving the frame keeps the whole register
    {
        const u8* const b = e.GetCodePtr();
        e.CallFrame();
        e.LI(R3, 1);
        e.SLDI(R3, R3, 32);
        e.ORI(R3, R3, 2);
        e.CallFunction(R12, reinterpret_cast<const void*>(&PlusOne64));
        e.ReturnFrame();
        e.FlushIcacheFrom(b);
        const u64 got = reinterpret_cast<Fn0U64>(b)();
        Check("call helper64", got == 0x100000003ull, got, 0x100000003ull);
    }

    // 14. lwarx/stwcx. retry loop
    {
        const u8* const b = e.GetCodePtr();
        const u8* const start = e.GetCodePtr();
        e.LWARX(R5, R0, R3);
        e.ADDI(R5, R5, 1);
        e.STWCX(R5, R0, R3);
        const FixupBranch retry = e.BNE();
        e.BLR();
        e.SetJumpTargetTo(retry, start);
        e.FlushIcacheFrom(b);
        u32 counter = 0;
        for (int i = 0; i < 1000; ++i) {
            reinterpret_cast<FnPtr>(b)(&counter);
        }
        Check("lwarx/stwcx", counter == 1000, counter, 1000);
    }

    // 15. patch the first word, flush, and rerun
    {
        const u8* const b = e.GetCodePtr();
        e.LI(R3, 1);
        e.BLR();
        e.FlushIcacheFrom(b);
        const u32 before = reinterpret_cast<Fn0>(b)();
        const u32 patched = 0x38600002u;  // li r3,2
        std::memcpy(const_cast<u8*>(b), &patched, sizeof(patched));
        e.FlushIcacheFrom(b);
        const u32 after = reinterpret_cast<Fn0>(b)();
        Check("patch+flush", before == 1 && after == 2,
              (u64)after << 32 | before, 2ull << 32 | 1ull);
    }

    // 16. 9th argument goes to the stack slot at 84(r1)
    {
        const int frame = PPCEmitter::FrameForArgs(9);
        const u8* const b = e.GetCodePtr();
        e.CallFrame(frame);
        e.LI(R3, 1);
        e.LI(R4, 2);
        e.LI(R5, 3);
        e.LI(R6, 4);
        e.LI(R7, 5);
        e.LI(R8, 6);
        e.LI(R9, 7);
        e.LI(R10, 8);
        e.LI(R11, 9);
        e.STW(R11, R1, 84);
        e.CallFunction(R12, reinterpret_cast<const void*>(&Sum9));
        e.ReturnFrame(frame);
        e.FlushIcacheFrom(b);
        const u32 got = reinterpret_cast<Fn0>(b)();
        Check("9th stack arg", got == 45, got, 45);
    }

    // 17. mullw / divwu / neg
    {
        const u8* const b = e.GetCodePtr();
        e.MULLW(R3, R3, R4);
        e.BLR();
        e.FlushIcacheFrom(b);
        const u32 got = reinterpret_cast<FnU32x2>(b)(6, 7);
        Check("mullw", got == 42, got, 42);

        const u8* const c = e.GetCodePtr();
        e.DIVWU(R3, R3, R4);
        e.BLR();
        e.FlushIcacheFrom(c);
        const u32 got2 = reinterpret_cast<FnU32x2>(c)(100, 7);
        Check("divwu", got2 == 14, got2, 14);

        const u8* const d = e.GetCodePtr();
        e.NEG(R3, R3);
        e.BLR();
        e.FlushIcacheFrom(d);
        const u32 got3 = reinterpret_cast<FnU32>(d)(5);
        Check("neg", got3 == 0xFFFFFFFBu, got3, 0xFFFFFFFBu);
    }

    // 18. lwbrx, the MIPS big-endian word load
    {
        const u8* const b = e.GetCodePtr();
        e.LWBRX(R3, R0, R3);
        e.BLR();
        e.FlushIcacheFrom(b);
        const u8 in[4] = {1, 2, 3, 4};
        const u32 got = reinterpret_cast<FnLoad>(b)(in);
        Check("lwbrx", got == 0x04030201u, got, 0x04030201u);
    }

    // 19. cmpw between two registers
    {
        const u8* const b = e.GetCodePtr();
        e.CMPW(R3, R4);
        const FixupBranch ge = e.BGE();
        e.LI(R3, 0);
        const FixupBranch done = e.B();
        e.SetJumpTarget(ge);
        e.LI(R3, 1);
        e.SetJumpTarget(done);
        e.BLR();
        e.FlushIcacheFrom(b);
        const u32 less = reinterpret_cast<FnU32x2>(b)(3, 5);
        const u32 equal = reinterpret_cast<FnU32x2>(b)(5, 5);
        const u32 greater = reinterpret_cast<FnU32x2>(b)(7, 5);
        Check("cmpw/bge", less == 0 && equal == 1 && greater == 1,
              (u64)less << 2 | (u64)equal << 1 | greater, 0b011u);
    }

    // 20. frame survives nested emitted -> C++ -> emitted calls
    {
        // A second emitted block that itself calls TimesTwo, invoked from C++ twice.
        const u8* const b = e.GetCodePtr();
        e.CallFrame();
        e.LI(R3, 100);
        e.CallFunction(R12, reinterpret_cast<const void*>(&TimesTwo));
        e.ReturnFrame();
        e.FlushIcacheFrom(b);
        const u32 first = reinterpret_cast<Fn0>(b)();
        const u32 second = reinterpret_cast<Fn0>(b)();
        Check("frame repeat", first == 200 && second == 200,
              (u64)first << 32 | second, 200ull << 32 | 200ull);
    }

    // 21. single precision FP arithmetic, one result per block
    {
        auto loadTwoFloats = [&]() {
            e.LIS(R3, 0x3FC0);        // 1.5f
            e.STW(R3, R1, 32);
            e.LFS(F1, R1, 32);
            e.LIS(R4, 0x4020);        // 2.5f
            e.STW(R4, R1, 36);
            e.LFS(F2, R1, 36);
        };
        auto returnF1Bits = [&]() {
            e.STFS(F1, R1, 40);
            e.LWZ(R3, R1, 40);
            e.BLR();
        };
        const u8* const b = e.GetCodePtr();
        loadTwoFloats();
        e.FADDS(F1, F1, F2);          // 4.0
        returnF1Bits();
        e.FlushIcacheFrom(b);
        const u32 add = reinterpret_cast<Fn0>(b)();
        Check("fadds", add == 0x40800000u, add, 0x40800000u);

        const u8* const c = e.GetCodePtr();
        loadTwoFloats();
        e.FMULS(F1, F1, F2);          // 3.75
        returnF1Bits();
        e.FlushIcacheFrom(c);
        const u32 mul = reinterpret_cast<Fn0>(c)();
        Check("fmuls", mul == 0x40700000u, mul, 0x40700000u);

        const u8* const d = e.GetCodePtr();
        loadTwoFloats();
        e.FSUBS(F1, F2, F1);          // 1.0
        returnF1Bits();
        e.FlushIcacheFrom(d);
        const u32 sub = reinterpret_cast<Fn0>(d)();
        Check("fsubs", sub == 0x3F800000u, sub, 0x3F800000u);
    }

    // 22. fmadds and double-precision path
    {
        const u8* const b = e.GetCodePtr();
        e.LIS(R3, 0x4000);        // 2.0f
        e.STW(R3, R1, 32);
        e.LFS(F1, R1, 32);
        e.LIS(R4, 0x4040);        // 3.0f
        e.STW(R4, R1, 36);
        e.LFS(F2, R1, 36);
        e.LIS(R5, 0x3F80);        // 1.0f
        e.STW(R5, R1, 40);
        e.LFS(F3, R1, 40);
        e.FMADDS(F4, F1, F2, F3); // 2*3+1 = 7
        e.STFS(F4, R1, 44);
        e.LWZ(R3, R1, 44);
        e.BLR();
        e.FlushIcacheFrom(b);
        const u32 got = reinterpret_cast<Fn0>(b)();
        Check("fmadds", got == 0x40E00000u, got, 0x40E00000u);
    }

    // 23. fctiwz/fcfid/convert round trip
    {
        const u8* const b = e.GetCodePtr();
        e.LIS(R3, 0x4014);        // 2.3125f
        e.STW(R3, R1, 32);
        e.LFS(F1, R1, 32);
        e.FCTIWZ(F2, F1);         // -> 2
        e.STFD(F2, R1, 40);
        e.LWZ(R3, R1, 44);        // low word on BE = the integer
        e.BLR();
        e.FlushIcacheFrom(b);
        const u32 got = reinterpret_cast<Fn0>(b)();
        Check("fctiwz", got == 2, got, 2);
    }

    // 24. the decoder's int -> float path: STD, LFD, FCFID, FRSP, STFS
    {
        const u8* const b = e.GetCodePtr();
        e.STWU(R1, R1, -64);
        e.LI(R3, 300);
        e.STD(R3, R1, 32);
        e.LFD(F1, R1, 32);
        e.FCFID(F1, F1);
        e.FRSP(F1, F1);
        e.STFS(F1, R1, 40);
        e.LWZ(R3, R1, 40);
        e.ADDI(R1, R1, 64);
        e.BLR();
        e.FlushIcacheFrom(b);
        const u32 got = reinterpret_cast<Fn0>(b)();
        Check("std/lfd/fcfid/frsp", got == 0x43960000u, got, 0x43960000u);
    }

    // 25. CLRLDI zero-extends the low 32 bits into a full 64-bit register
    {
        const u8* const b = e.GetCodePtr();
        e.CLRLDI(R3, R3, 32);
        e.BLR();
        e.FlushIcacheFrom(b);
        const u64 got = reinterpret_cast<FnU64>(b)(0xFFFFFFFF12345678ull);
        Check("clrldi", got == 0x12345678ull, got, 0x12345678ull);
    }

    // 26. LI32Z (LI32 + CLRLDI) leaves a clean zero-extended pointer value
    {
        const u8* const b = e.GetCodePtr();
        e.CallFrame();
        e.LI32Z(R3, 0x80000000u);
        e.ReturnFrame();
        e.FlushIcacheFrom(b);
        const u64 got = reinterpret_cast<Fn0U64>(b)();
        Check("li32z", got == 0x80000000ull, got, 0x80000000ull);
    }

    // 27. the shift lowering: CLRLWI masks the count to five bits (SLW/SRW/SRAW
    //     themselves take a six-bit count on 64-bit PowerPC), like MIPS shamt & 31
    {
        const u8* const b = e.GetCodePtr();
        e.CLRLWI(R4, R4, 27);
        e.SLW(R3, R3, R4);
        e.BLR();
        e.FlushIcacheFrom(b);
        const u32 slw32 = reinterpret_cast<FnU32x2>(b)(1, 32);
        const u32 slw33 = reinterpret_cast<FnU32x2>(b)(1, 33);
        Check("slw count 32/33", slw32 == 1 && slw33 == 2,
              (u64)slw32 << 32 | slw33, 1ull << 32 | 2ull);

        const u8* const c = e.GetCodePtr();
        e.CLRLWI(R4, R4, 27);
        e.SRW(R3, R3, R4);
        e.BLR();
        e.FlushIcacheFrom(c);
        const u32 srw32 = reinterpret_cast<FnU32x2>(c)(0x80000000u, 32);
        const u32 srw33 = reinterpret_cast<FnU32x2>(c)(0x80000000u, 33);
        Check("srw count 32/33", srw32 == 0x80000000u && srw33 == 0x40000000u,
              (u64)srw32 << 32 | srw33, 0x80000000ull << 32 | 0x40000000ull);

        const u8* const d = e.GetCodePtr();
        e.CLRLWI(R4, R4, 27);
        e.SRAW(R3, R3, R4);
        e.BLR();
        e.FlushIcacheFrom(d);
        const u32 sraw32 = reinterpret_cast<FnU32x2>(d)(0x80000000u, 32);
        const u32 sraw33 = reinterpret_cast<FnU32x2>(d)(0x80000000u, 33);
        Check("sraw count 32/33", sraw32 == 0x80000000u && sraw33 == 0xC0000000u,
              (u64)sraw32 << 32 | sraw33, 0x80000000ull << 32 | 0xC0000000ull);
    }

    // 28. the Ror lowering: rlwnm with 32 - count, count 0 means no rotation
    {
        const u8* const b = e.GetCodePtr();
        e.LI(R5, 32);
        e.SUBF(R4, R4, R5);
        e.RLWNM(R3, R3, R4, 0, 31);
        e.BLR();
        e.FlushIcacheFrom(b);
        const u32 ror0 = reinterpret_cast<FnU32x2>(b)(1, 0);
        const u32 ror1 = reinterpret_cast<FnU32x2>(b)(1, 1);
        Check("ror 0/1", ror0 == 1 && ror1 == 0x80000000u,
              (u64)ror0 << 32 | ror1, 1ull << 32 | 0x80000000ull);
    }

    // 29. CMPWI/CMPLW compare the low 32 bits even when the upper half is zero (LWZ)
    {
        const u8* const b = e.GetCodePtr();
        e.CLRLDI(R3, R3, 32);  // upper 32 bits zero, low word 0x80000000
        e.CMPWI(R3, 0);
        const FixupBranch notNeg = e.BGE();
        e.LI(R3, 1);
        const FixupBranch done = e.B();
        e.SetJumpTarget(notNeg);
        e.LI(R3, 0);
        e.SetJumpTarget(done);
        e.BLR();
        e.FlushIcacheFrom(b);
        const u32 got = reinterpret_cast<FnU32>(b)(0x80000000u);
        Check("cmpwi zero-ext signed", got == 1, got, 1);

        const u8* const c = e.GetCodePtr();
        e.CLRLDI(R3, R3, 32);
        e.LI32(R4, 0x7FFFFFFFu);
        e.CMPLW(R3, R4);
        const FixupBranch notGreater = e.BLE();
        e.LI(R3, 1);
        const FixupBranch done2 = e.B();
        e.SetJumpTarget(notGreater);
        e.LI(R3, 0);
        e.SetJumpTarget(done2);
        e.BLR();
        e.FlushIcacheFrom(c);
        const u32 got2 = reinterpret_cast<FnU32>(c)(0x80000000u);
        Check("cmplw unsigned", got2 == 1, got2, 1);
    }

    // 30. VMX: vector load/store, float add/sub, integer logic
    {
        using FnVec3 = void (*)(const float *, const float *, float *);
        const u8 *const b = e.GetCodePtr();
        e.LVX(V0, R0, R3);
        e.LVX(V1, R0, R4);
        e.VADDFP(V2, V0, V1);
        e.STVX(V2, R0, R5);
        e.BLR();
        e.FlushIcacheFrom(b);
        alignas(16) const float a[4] = { 1.0f, -2.5f, 3.0f, 0.25f };
        alignas(16) const float c[4] = { 10.0f, 0.5f, -1.0f, 4.0f };
        alignas(16) float out[4] = {};
        reinterpret_cast<FnVec3>(b)(a, c, out);
        const bool ok = out[0] == 11.0f && out[1] == -2.0f && out[2] == 2.0f && out[3] == 4.25f;
        Check("vmx vaddfp", ok, ok ? 1 : 0, 1);

        const u8 *const d = e.GetCodePtr();
        e.LVX(V0, R0, R3);
        e.LVX(V1, R0, R4);
        e.VSUBFP(V2, V0, V1);
        e.STVX(V2, R0, R5);
        e.BLR();
        e.FlushIcacheFrom(d);
        alignas(16) float out2[4] = {};
        reinterpret_cast<FnVec3>(d)(a, c, out2);
        const bool ok2 = out2[0] == -9.0f && out2[1] == -3.0f && out2[2] == 4.0f && out2[3] == -3.75f;
        Check("vmx vsubfp", ok2, ok2 ? 1 : 0, 1);

        using FnVecU32 = void (*)(const u32 *, const u32 *, u32 *);
        const u8 *const f = e.GetCodePtr();
        e.LVX(V0, R0, R3);
        e.LVX(V1, R0, R4);
        e.VXOR(V2, V0, V1);
        e.VAND(V3, V2, V0);
        e.VOR(V4, V2, V1);
        e.STVX(V3, R0, R5);
        e.BLR();
        e.FlushIcacheFrom(f);
        alignas(16) const u32 ia[4] = { 0x0F0F0F0F, 0xFFFFFFFF, 0x12345678, 0x80000000 };
        alignas(16) const u32 ib[4] = { 0x00FF00FF, 0x00000000, 0x87654321, 0x80000001 };
        alignas(16) u32 iout[4] = {};
        reinterpret_cast<FnVecU32>(f)(ia, ib, iout);
        const bool ok3 = iout[0] == ((ia[0] ^ ib[0]) & ia[0]) && iout[1] == 0xFFFFFFFFu &&
            iout[2] == ((ia[2] ^ ib[2]) & ia[2]) && iout[3] == ((ia[3] ^ ib[3]) & ia[3]);
        Check("vmx vand/vxor", ok3, ok3 ? 1 : 0, 1);
    }

    // 31. VMX: vmaddfp vD = vA * vC + vB, and vspltw/vperm
    {
        using FnVec3 = void (*)(const float *, const float *, float *);
        const u8 *const b = e.GetCodePtr();
        e.LVX(V0, R0, R3);   // a
        e.LVX(V1, R0, R4);   // b
        e.LVX(V2, R0, R5);   // c
        e.VMADDFP(V3, V0, V2, V1);  // a * c + b
        e.STVX(V3, R0, R5);         // overwrite c with the result
        e.BLR();
        e.FlushIcacheFrom(b);
        alignas(16) const float a[4] = { 2.0f, 3.0f, -1.0f, 0.5f };
        alignas(16) const float bb[4] = { 1.0f, -1.0f, 4.0f, 8.0f };
        alignas(16) float cc[4] = { 10.0f, 10.0f, 10.0f, 10.0f };
        reinterpret_cast<FnVec3>(b)(a, bb, cc);
        const bool ok = cc[0] == 21.0f && cc[1] == 29.0f && cc[2] == -6.0f && cc[3] == 13.0f;
        Check("vmx vmaddfp", ok, ok ? 1 : 0, 1);

        const u8 *const d = e.GetCodePtr();
        e.LVX(V0, R0, R3);
        e.VSPLTW(V1, V0, 2);
        e.STVX(V1, R0, R4);
        e.BLR();
        e.FlushIcacheFrom(d);
        alignas(16) const float src[4] = { 1.0f, 2.0f, 3.0f, 4.0f };
        alignas(16) float splat[4] = {};
        reinterpret_cast<FnVec3>(d)(src, splat, splat);
        const bool ok2 = splat[0] == 3.0f && splat[1] == 3.0f && splat[2] == 3.0f && splat[3] == 3.0f;
        Check("vmx vspltw", ok2, ok2 ? 1 : 0, 1);

        // vperm with a control vector that reverses the four words.
        const u8 *const g = e.GetCodePtr();
        e.LVX(V0, R0, R3);
        e.LVX(V1, R0, R4);  // control
        e.VPERM(V2, V0, V0, V1);
        e.STVX(V2, R0, R5);
        e.BLR();
        e.FlushIcacheFrom(g);
        alignas(16) const float vals[4] = { 10.0f, 20.0f, 30.0f, 40.0f };
        alignas(16) const u8 control[16] = { 12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3 };
        alignas(16) float perm[4] = {};
        reinterpret_cast<FnVec3>(g)(vals, (const float *)control, perm);
        const bool ok3 = perm[0] == 40.0f && perm[1] == 30.0f && perm[2] == 20.0f && perm[3] == 10.0f;
        Check("vmx vperm", ok3, ok3 ? 1 : 0, 1);
    }

    // 32. VMX float compares: all-ones where true, zero otherwise (and zero when unordered)
    {
        using FnVec3 = void (*)(const float *, const float *, float *);
        const u8 *const b = e.GetCodePtr();
        e.LVX(V0, R0, R3);
        e.LVX(V1, R0, R4);
        e.VCMPGTFP(V2, V0, V1);
        e.VCMPGEFP(V3, V0, V1);
        e.STVX(V2, R0, R5);
        e.BLR();
        e.FlushIcacheFrom(b);
        alignas(16) const float a[4] = { 1.0f, 2.0f, 3.0f, 4.0f };
        alignas(16) const float c[4] = { 1.0f, 3.0f, 2.0f, 4.0f };
        alignas(16) u32 out[4] = {};
        reinterpret_cast<FnVec3>(b)(a, c, (float *)out);
        const bool ok = out[0] == 0 && out[1] == 0 && out[2] == 0xFFFFFFFFu && out[3] == 0;
        Check("vmx vcmpgtfp", ok, ok ? 1 : 0, 1);

        const u8 *const d = e.GetCodePtr();
        e.LVX(V0, R0, R3);
        e.LVX(V1, R0, R4);
        e.VCMPGEFP(V2, V0, V1);
        e.STVX(V2, R0, R5);
        e.BLR();
        e.FlushIcacheFrom(d);
        alignas(16) u32 out2[4] = {};
        reinterpret_cast<FnVec3>(d)(a, c, (float *)out2);
        const bool ok2 = out2[0] == 0xFFFFFFFFu && out2[1] == 0 && out2[2] == 0xFFFFFFFFu && out2[3] == 0xFFFFFFFFu;
        Check("vmx vcmpgefp", ok2, ok2 ? 1 : 0, 1);

        alignas(16) const float nanv[4] = { NAN, NAN, NAN, NAN };
        const u8 *const g = e.GetCodePtr();
        e.LVX(V0, R0, R3);
        e.LVX(V1, R0, R4);
        e.VCMPGTFP(V2, V0, V1);
        e.STVX(V2, R0, R5);
        e.BLR();
        e.FlushIcacheFrom(g);
        alignas(16) u32 out3[4] = {};
        reinterpret_cast<FnVec3>(g)(nanv, c, (float *)out3);
        const bool ok3 = out3[0] == 0 && out3[1] == 0 && out3[2] == 0 && out3[3] == 0;
        Check("vmx vcmpgtfp nan", ok3, ok3 ? 1 : 0, 1);
    }

    // 33. VMX: the JIT's Vec4Mul sequence (vmaddfp + zero-sign fix) matches scalar *
    {
        using FnVec3 = void (*)(const float *, const float *, float *);
        auto emitMulSeq = [&]() {
            e.LVX(V0, R0, R3);
            e.LVX(V1, R0, R4);
            e.VXOR(V3, V3, V3);
            e.VMADDFP(V2, V0, V1, V3);
            e.VCMPEQFP(V4, V2, V3);
            e.VXOR(V5, V0, V1);
            e.LI32(R7, (u32)(uintptr_t)kVmxSignMask);
            e.LVX(V6, R0, R7);
            e.VAND(V5, V5, V6);
            e.VAND(V5, V5, V4);
            e.VOR(V2, V2, V5);
            e.STVX(V2, R0, R5);
        };
        const u8 *const b = e.GetCodePtr();
        emitMulSeq();
        e.BLR();
        e.FlushIcacheFrom(b);
        alignas(16) const float ma[4] = { 1.5f, -2.0f, 0.0f, -0.0f };
        alignas(16) const float mb[4] = { 2.0f, 3.0f, -1.0f, 5.0f };
        alignas(16) float mout[4] = {};
        reinterpret_cast<FnVec3>(b)(ma, mb, mout);
        bool ok = true;
        for (int i = 0; i < 4; i++) {
            float want = ma[i] * mb[i];
            u32 wantBits, gotBits;
            std::memcpy(&wantBits, &want, 4);
            std::memcpy(&gotBits, &mout[i], 4);
            ok = ok && wantBits == gotBits;
        }
        Check("vmx vec4mul seq", ok, ok ? 1 : 0, 1);

        // The scale variant: splat lane 2 of the second quad, then multiply.
        const u8 *const d = e.GetCodePtr();
        e.LVX(V0, R0, R3);
        e.LVX(V1, R0, R4);
        e.VSPLTW(V1, V1, 2);
        e.VXOR(V3, V3, V3);
        e.VMADDFP(V2, V0, V1, V3);
        e.VCMPEQFP(V4, V2, V3);
        e.VXOR(V5, V0, V1);
        e.LI32(R7, (u32)(uintptr_t)kVmxSignMask);
        e.LVX(V6, R0, R7);
        e.VAND(V5, V5, V6);
        e.VAND(V5, V5, V4);
        e.VOR(V2, V2, V5);
        e.STVX(V2, R0, R5);
        e.BLR();
        e.FlushIcacheFrom(d);
        alignas(16) const float sa[4] = { 0.0f, -0.0f, 2.5f, -1.25f };
        alignas(16) const float sb[4] = { 1.0f, 2.0f, -2.0f, 4.0f };  // lane 2 = -2
        alignas(16) float sout[4] = {};
        reinterpret_cast<FnVec3>(d)(sa, sb, sout);
        bool ok2 = true;
        for (int i = 0; i < 4; i++) {
            float want = sa[i] * sb[2];
            u32 wantBits, gotBits;
            std::memcpy(&wantBits, &want, 4);
            std::memcpy(&gotBits, &sout[i], 4);
            ok2 = ok2 && wantBits == gotBits;
        }
        Check("vmx vec4scale seq", ok2, ok2 ? 1 : 0, 1);
    }

    // 34. VMX: the JIT's Vec4Blend/Vec4Shuffle VPERM sequences over every mask/shuffle
    {
        using FnVec3 = void (*)(const float *, const float *, float *);
        alignas(16) const float ba[4] = { 1.0f, 2.0f, 3.0f, 4.0f };
        alignas(16) const float bb[4] = { 10.0f, 20.0f, 30.0f, 40.0f };
        alignas(16) float bout[4] = {};
        bool blendOk = true;
        for (int mask = 0; mask < 16; mask++) {
            const u8 *const p = e.GetCodePtr();
            e.LVX(V0, R0, R3);
            e.LVX(V1, R0, R4);
            e.LI32(R7, (u32)(uintptr_t)vec4PermTables.blend[mask]);
            e.LVX(V2, R0, R7);
            e.VPERM(V3, V0, V1, V2);
            e.STVX(V3, R0, R5);
            e.BLR();
            e.FlushIcacheFrom(p);
            reinterpret_cast<FnVec3>(p)(ba, bb, bout);
            for (int i = 0; i < 4; i++) {
                const float want = ((mask >> i) & 1) ? bb[i] : ba[i];
                blendOk = blendOk && bout[i] == want;
            }
        }
        Check("vmx vec4blend table", blendOk, blendOk ? 1 : 0, 1);

        bool shuffleOk = true;
        for (int shuf = 0; shuf < 256; shuf++) {
            const u8 *const p = e.GetCodePtr();
            e.LVX(V0, R0, R3);
            e.LI32(R7, (u32)(uintptr_t)vec4PermTables.shuffle[shuf]);
            e.LVX(V2, R0, R7);
            e.VPERM(V3, V0, V0, V2);
            e.STVX(V3, R0, R5);
            e.BLR();
            e.FlushIcacheFrom(p);
            reinterpret_cast<FnVec3>(p)(ba, ba, bout);
            for (int i = 0; i < 4; i++) {
                const float want = ba[(shuf >> (i * 2)) & 3];
                shuffleOk = shuffleOk && bout[i] == want;
            }
        }
        Check("vmx vec4shuffle table", shuffleOk, shuffleOk ? 1 : 0, 1);
    }

    // 35. VMX: vcfsx matches (float)int * 2^-scale
    {
        using FnVec2 = void (*)(const u32 *, float *);
        const u8 *const b = e.GetCodePtr();
        e.LVX(V0, R0, R3);
        e.VCFSX(V1, 3, V0);
        e.STVX(V1, R0, R4);
        e.BLR();
        e.FlushIcacheFrom(b);
        alignas(16) const u32 in[4] = { 1, 0xFFFFFFF0u, 0x7FFFFFFFu, 0x80000000u };  // 1, -16, INT_MAX, INT_MIN
        alignas(16) float out[4] = {};
        reinterpret_cast<FnVec2>(b)(in, out);
        bool ok = true;
        for (int i = 0; i < 4; i++) {
            const float want = (float)(int)in[i] * (1.0f / 8.0f);
            ok = ok && out[i] == want;
        }
        Check("vmx vcfsx scaled", ok, ok ? 1 : 0, 1);
    }

    const std::size_t used = (std::size_t)(e.GetCodePtr() - static_cast<u8*>(host::PoolBase()));
    std::printf("PPC-EMIT used %zu bytes of %zu\n", used, host::PoolBytes());
    if (g_failures == 0) {
        std::printf("PPC-EMIT PASS %d/%d\n", g_checks, g_checks);
        return 0;
    }
    std::printf("PPC-EMIT FAIL %d/%d checks failed\n", g_failures, g_checks);
    return 1;
}
