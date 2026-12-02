// Roadmap step S28: x87 floating-point unit.
// Pass: x87 instructions execute through the executor instead of being
// reported as unsupported, and produce correct x87 state/results. FINIT/FNINIT
// were missing from the executor and are filled in as part of this step.
#include "rottr/x64_bridge.h"
#include "rottr/x64_exec.h"
#include "rottr/x64_runtime.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace {
bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

void putExt80(uint8_t* p, uint16_t signExp, uint64_t significand) {
    for (int i = 0; i < 8; ++i)
        p[i] = static_cast<uint8_t>((significand >> (8 * i)) & 0xFFu);
    p[8] = static_cast<uint8_t>(signExp & 0xFFu);
    p[9] = static_cast<uint8_t>((signExp >> 8) & 0xFFu);
}

uint16_t readSignExp(const uint8_t* p) {
    return static_cast<uint16_t>(p[8] | (p[9] << 8));
}

uint64_t readSignificand(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}

// extFloat80 bit patterns (sign | biased-exponent | explicit-integer significand).
constexpr uint16_t kExpOne = 0x3FFFU;    // 1.0
constexpr uint16_t kExpTwo = 0x4000U;    // 2.0
constexpr uint16_t kExpFour = 0x4001U;   // 4.0
constexpr uint64_t kSigInt = 0x8000000000000000ULL;  // 1.0 fraction
constexpr uint64_t kSigOneHalf = 0xC000000000000000ULL;  // 1.5

std::array<uint8_t, 256> g_memory{};
rottr::X64GuestMemory g_guest{0x1000, g_memory.data(), g_memory.size(), true, true};
rottr_cpu g_cpu{};

rottr::X64RunResult run(const uint8_t* code, size_t n, size_t budget) {
    g_memory.fill(0);
    std::memcpy(g_memory.data(), code, n);
    rottr_cpu_reset(&g_cpu, 0x1000, 0x1080);
    return rottr::runX64Exec(g_cpu, g_guest, budget);
}

}  // namespace

int main() {
    int failures = 0;

    // ---- FNINIT was not handled by the executor (it falls through to
    // ---- Flow::Fail), so this must fail before the gap is filled.
    {
        constexpr uint8_t code[] = {
            0xd9, 0xe3,   // fninit
            0xf4,         // hlt
        };
        const auto result = run(code, sizeof(code), 8);
        if (!expect(result.reason == rottr::X64StopReason::Halted,
                    "FNINIT must execute in the executor")) {
            std::fprintf(stderr, "  reason=%s fault=0x%llx\n",
                         rottr::describeX64StopReason(result.reason),
                         static_cast<unsigned long long>(result.faultAddress));
            return 1;
        }
        if (!expect(g_cpu.fcw == 0x037FU, "FNINIT must reset the control word"))
            return 1;
        if (!expect(g_cpu.fsw == 0x0000U, "FNINIT must reset the status word"))
            return 1;
        if (!expect(g_cpu.ftw == 0xFFFFU, "FNINIT must mark all x87 regs empty"))
            return 1;
    }

    // ---- FLD m80real / FSTP m80real round trip of 3.5.
    {
        // rax = data buffer (0x200); fld [rax]; fstp [rax+16]; hlt
        constexpr uint8_t code[] = {
            0x48, 0xb8, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  // mov rax, 0x200
            0xd9, 0x04, 0x40,                                            // fld tword ptr [rax]
            0xd9, 0x1c, 0x40,                                            // fstp tword ptr [rax+16]
            0xf4,                                                        // hlt
        };
        putExt80(&g_memory[0x200], kExpTwo, kSigInt | kSigOneHalf);  // 3.0
        const auto result = run(code, sizeof(code), 16);
        if (!expect(result.reason == rottr::X64StopReason::Halted,
                    "FLD/FSTP round trip must execute"))
            return 1;
        if (!expect(readSignExp(&g_memory[0x210]) == kExpTwo &&
                        readSignificand(&g_memory[0x210]) ==
                            (kSigInt | kSigOneHalf),
                    "FSTP must store the value FLD loaded"))
            return 1;
    }

    // ---- FCHS flips the sign of ST(0): 3.0 -> -3.0.
    {
        constexpr uint8_t code[] = {
            0x48, 0xb8, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  // mov rax, 0x200
            0xd9, 0x04, 0x40,                                            // fld [rax]
            0xd9, 0xe0,                                                  // fchs
            0xd9, 0x1c, 0x40,                                            // fstp [rax+16]
            0xf4,
        };
        putExt80(&g_memory[0x200], kExpTwo, kSigInt | kSigOneHalf);  // 3.0
        const auto result = run(code, sizeof(code), 16);
        if (!expect(result.reason == rottr::X64StopReason::Halted,
                    "FCHS must execute"))
            return 1;
        if (!expect(readSignExp(&g_memory[0x210]) == (kExpTwo | 0x8000U) &&
                        readSignificand(&g_memory[0x210]) ==
                            (kSigInt | kSigOneHalf),
                    "FCHS must flip the sign bit only"))
            return 1;
    }

    // ---- FABS clears the sign of ST(0): -3.0 -> 3.0.
    {
        constexpr uint8_t code[] = {
            0x48, 0xb8, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  // mov rax, 0x200
            0xd9, 0x04, 0x40,                                            // fld [rax]
            0xd9, 0xe1,                                                  // fabs
            0xd9, 0x1c, 0x40,                                            // fstp [rax+16]
            0xf4,
        };
        putExt80(&g_memory[0x200], kExpTwo | 0x8000U,
                 kSigInt | kSigOneHalf);  // -3.0
        const auto result = run(code, sizeof(code), 16);
        if (!expect(result.reason == rottr::X64StopReason::Halted,
                    "FABS must execute"))
            return 1;
        if (!expect(readSignExp(&g_memory[0x210]) == kExpTwo &&
                        readSignificand(&g_memory[0x210]) ==
                            (kSigInt | kSigOneHalf),
                    "FABS must clear the sign bit only"))
            return 1;
    }

    // ---- FSQRT(4.0) -> 2.0.
    {
        constexpr uint8_t code[] = {
            0x48, 0xb8, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  // mov rax, 0x200
            0xd9, 0x04, 0x40,                                            // fld [rax]
            0xd9, 0xfa,                                                  // fsqrt
            0xd9, 0x1c, 0x40,                                            // fstp [rax+16]
            0xf4,
        };
        putExt80(&g_memory[0x200], kExpFour, kSigInt);  // 4.0
        const auto result = run(code, sizeof(code), 32);
        if (!expect(result.reason == rottr::X64StopReason::Halted,
                    "FSQRT must execute"))
            return 1;
        if (!expect(readSignExp(&g_memory[0x210]) == kExpTwo &&
                        readSignificand(&g_memory[0x210]) == kSigInt,
                    "FSQRT(4.0) must equal 2.0"))
            return 1;
    }

    // ---- FLDCW / FNSTCW control-word round trip.
    {
        constexpr uint8_t code[] = {
            0x48, 0xb8, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  // mov rax, 0x200
            0xd9, 0x2c, 0x40,                                            // fldcw [rax]
            0xd9, 0x3c, 0x40,                                            // fnstcw [rax+2]
            0xf4,
        };
        g_memory[0x200] = 0x3F;
        g_memory[0x201] = 0x03;
        const auto result = run(code, sizeof(code), 16);
        if (!expect(result.reason == rottr::X64StopReason::Halted,
                    "FLDCW/FNSTCW must execute"))
            return 1;
        if (!expect(g_cpu.fcw == 0x037FU, "FLDCW must load the control word"))
            return 1;
        if (!expect(g_memory[0x202] == 0x3F && g_memory[0x203] == 0x03,
                    "FNSTCW must store the control word"))
            return 1;
    }

    // ---- FXCH swaps ST(0) and ST(1): load 1.0 then 2.0, swap, store -> 2.0.
    {
        constexpr uint8_t code[] = {
            0x48, 0xb8, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  // mov rax, 0x200
            0xd9, 0x04, 0x40,                                            // fld [rax]        (st0=1.0)
            0xdc, 0x04, 0x40,                                            // fld [rax+8]      (st0=2.0, st1=1.0)
            0xd9, 0xc9,                                                  // fxch             (st0=1.0, st1=2.0)
            0xdd, 0x1c, 0x40,                                            // fstp [rax+16]    (store st0=1.0? no: after fxch st0=1.0)
            0xf4,
        };
        putExt80(&g_memory[0x200], kExpOne, kSigInt);      // 1.0
        putExt80(&g_memory[0x208], kExpTwo, kSigInt);      // 2.0
        const auto result = run(code, sizeof(code), 24);
        if (!expect(result.reason == rottr::X64StopReason::Halted,
                    "FXCH must execute"))
            return 1;
        if (!expect(readSignExp(&g_memory[0x210]) == kExpOne &&
                        readSignificand(&g_memory[0x210]) == kSigInt,
                    "FXCH must swap ST(0) and ST(1)"))
            return 1;
    }

    if (failures != 0) {
        std::fprintf(stderr, "FAIL: %d checks failed\n", failures);
        return 1;
    }
    std::puts("OK");
    return 0;
}
