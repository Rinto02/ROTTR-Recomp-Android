#pragma once

#include <stdint.h>

#define ROTTR_X64_XCR0_SUPPORTED_MASK UINT64_C(0x7)

#ifdef __cplusplus
namespace rottr {

enum class X64CpuidRegister : uint8_t { Eax, Ebx, Ecx, Edx };

struct X64CpuidFeature {
    const char* family;
    uint32_t leaf;
    uint32_t subleaf;
    X64CpuidRegister reg;
    uint32_t mask;
};

// Only complete executor families are exposed to the guest.
inline constexpr X64CpuidFeature kX64CpuidFeatureTable[] = {
    {"x87/fpu",       0x1, 0, X64CpuidRegister::Edx, 1U << 0},
    {"rdtsc",         0x1, 0, X64CpuidRegister::Edx, 1U << 4},
    {"fxsave/fxrstor",0x1, 0, X64CpuidRegister::Edx, 1U << 24},
    {"sse",           0x1, 0, X64CpuidRegister::Edx, 1U << 25},
    {"sse2",          0x1, 0, X64CpuidRegister::Edx, 1U << 26},
    {"sse3",          0x1, 0, X64CpuidRegister::Ecx, 1U << 0},
    {"pclmulqdq",     0x1, 0, X64CpuidRegister::Ecx, 1U << 1},
    {"ssse3",         0x1, 0, X64CpuidRegister::Ecx, 1U << 9},
    {"fma3",          0x1, 0, X64CpuidRegister::Ecx, 1U << 12},
    {"cmpxchg16b",    0x1, 0, X64CpuidRegister::Ecx, 1U << 13},
    {"sse4.1",        0x1, 0, X64CpuidRegister::Ecx, 1U << 19},
    {"sse4.2",        0x1, 0, X64CpuidRegister::Ecx, 1U << 20},
    {"popcnt",        0x1, 0, X64CpuidRegister::Ecx, 1U << 23},
    {"aes",           0x1, 0, X64CpuidRegister::Ecx, 1U << 25},
    {"xsave",         0x1, 0, X64CpuidRegister::Ecx, 1U << 26},
    {"osxsave",       0x1, 0, X64CpuidRegister::Ecx, 1U << 27},
    // avx/f16c deliberately omitted: VEX form support is minimal (only VMOV* handled).
    // avx2 similarly omitted until full VEX decoding is implemented.
    {"bmi1",          0x7, 0, X64CpuidRegister::Ebx, 1U << 3},
    // {"avx2",          0x7, 0, X64CpuidRegister::Ebx, 1U << 5},
    {"bmi2",          0x7, 0, X64CpuidRegister::Ebx, 1U << 8},
    {"x87-state",     0xD, 0, X64CpuidRegister::Eax, 1U << 0},
    {"sse-state",     0xD, 0, X64CpuidRegister::Eax, 1U << 1},
    {"avx-state",     0xD, 0, X64CpuidRegister::Eax, 1U << 2},
    {"xsaveopt",      0xD, 1, X64CpuidRegister::Eax, 1U << 0},
    {"lzcnt",         0x80000001U, 0, X64CpuidRegister::Ecx, 1U << 5},
    {"rdtscp",        0x80000001U, 0, X64CpuidRegister::Edx, 1U << 27},
    {"long-mode",     0x80000001U, 0, X64CpuidRegister::Edx, 1U << 29},
};

constexpr uint32_t x64CpuidFeatureMask(uint32_t leaf, uint32_t subleaf,
                                       X64CpuidRegister reg) {
    uint32_t mask = 0;
    for (const auto& feature : kX64CpuidFeatureTable) {
        if (feature.leaf == leaf && feature.subleaf == subleaf &&
            feature.reg == reg)
            mask |= feature.mask;
    }
    return mask;
}

inline constexpr uint64_t kX64Xcr0SupportedMask =
    ROTTR_X64_XCR0_SUPPORTED_MASK;
inline constexpr uint32_t kX64BasicMaxLeaf = 0x1FU;
inline constexpr uint32_t kX64ExtendedMaxLeaf = 0x80000006U;
inline constexpr uint32_t kX64XsaveHeaderOffset = 512U;
inline constexpr uint32_t kX64XsaveAreaBaseSize = 576U;
inline constexpr uint32_t kX64XsaveAvxOffset = 576U;
inline constexpr uint32_t kX64XsaveAvxSize = 256U;
inline constexpr uint32_t kX64XsaveAreaMaxSize = 832U;

static_assert(x64CpuidFeatureMask(0xDU, 0, X64CpuidRegister::Eax) ==
              kX64Xcr0SupportedMask, "CPUID xstate bits must match XCR0");

}  // namespace rottr
#endif
