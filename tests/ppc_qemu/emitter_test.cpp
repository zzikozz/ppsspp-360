// Differential smoke test for Common/PPCEmitter.h: every block is emitted at runtime,
// flushed, and executed as a console-ABI (powerpc-xsdk-elf -mcall-xsdk) process under
// qemu-ppc64abi32. That makes the encodings, the Xenon frame, and the call path all
// observable on the Windows host without a 360.

#include "Common/PPCEmitter.h"

#include "host.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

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

    const std::size_t used = (std::size_t)(e.GetCodePtr() - static_cast<u8*>(host::PoolBase()));
    std::printf("PPC-EMIT used %zu bytes of %zu\n", used, host::PoolBytes());
    if (g_failures == 0) {
        std::printf("PPC-EMIT PASS %d/%d\n", g_checks, g_checks);
        return 0;
    }
    std::printf("PPC-EMIT FAIL %d/%d checks failed\n", g_failures, g_checks);
    return 1;
}
