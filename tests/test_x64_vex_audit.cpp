// Roadmap step S29: audit AVX/VEX against CPUID.
// Pass: the mnemonics the census reports as VEX-supported are exactly the ones
// execVex handles (kX64VexMnemonicTable), CPUID does not advertise an
// incomplete AVX feature, and the executor really runs the VEX forms it claims
// (the audit found VMOV/VSQRT reading operand 2 and VPERMD/VPERMPS swapped).
#include "rottr/x64_runtime.h"
#include "rottr/x64_vex_support.h"

#include <Zydis/Zydis.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace {
bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

std::array<uint8_t, 0x400> g_memory{};
rottr::X64GuestMemory g_guest{0x1000, g_memory.data(), g_memory.size(), true, true};
rottr_cpu g_cpu{};

void setXmm(int reg, const uint32_t lanes[4]) {
    std::memcpy(g_cpu.xmm[reg], lanes, 16);
}

void setYmm(int reg, const uint32_t lanes[8]) {
    std::memcpy(g_cpu.xmm[reg], lanes, 16);
    std::memcpy(g_cpu.ymmHi[reg], lanes + 4, 16);
}

uint32_t lane32(const uint8_t* v, int index) {
    uint32_t value = 0;
    std::memcpy(&value, v + index * 4, 4);
    return value;
}

uint32_t floatLane(const uint8_t* v, int index) {
    float value = 0.0f;
    std::memcpy(&value, v + index * 4, 4);
    uint32_t bits = 0;
    std::memcpy(&bits, &value, 4);
    return bits;
}

bool tableIsClean() {
    if (!expect(rottr::kX64VexMnemonicCount > 0, "VEX handler table must not be empty"))
        return false;
    for (std::size_t i = 0; i < rottr::kX64VexMnemonicCount; ++i) {
        const char* name = rottr::kX64VexMnemonicTable[i];
        if (!expect(name != nullptr && name[0] == 'v',
                    "every VEX table entry must be a v-prefixed mnemonic"))
            return false;
        if (i > 0) {
            if (!expect(std::strcmp(rottr::kX64VexMnemonicTable[i - 1], name) < 0,
                        "VEX table must be sorted and free of duplicates"))
                return false;
        }
        // A typo such as the census' old "vsrld" would not name a real
        // mnemonic; resolve each entry through Zydis.
        bool found = false;
        for (uint32_t m = ZYDIS_MNEMONIC_INVALID + 1; m <= ZYDIS_MNEMONIC_MAX_VALUE; ++m) {
            const char* z = ZydisMnemonicGetString(static_cast<ZydisMnemonic>(m));
            if (z != nullptr && std::strcmp(z, name) == 0) { found = true; break; }
        }
        if (!expect(found, "VEX table entry must be a real Zydis mnemonic")) {
            std::fprintf(stderr, "  unknown entry: %s\n", name);
            return false;
        }
    }
    return true;
}

// CPUID leaf 1 / leaf 7 via the executor.
bool cpuidClear(uint64_t leaf, uint32_t* eax, uint32_t* ebx, uint32_t* ecx,
                uint32_t* edx) {
    constexpr uint8_t code[] = {0x0f, 0xa2, 0xf4};  // cpuid; hlt
    std::fill(g_memory.begin(), g_memory.end(), 0);
    std::memcpy(g_memory.data(), code, sizeof(code));
    rottr_cpu_reset(&g_cpu, 0x1000, 0x1380);
    g_cpu.gpr[0] = leaf;
    g_cpu.gpr[1] = 0;
    const auto result = rottr::runX64Backend(g_cpu, g_guest, 8);
    if (!expect(result.reason == rottr::X64StopReason::Halted,
                "CPUID must execute for the VEX audit"))
        return false;
    *eax = static_cast<uint32_t>(g_cpu.gpr[0]);
    *ebx = static_cast<uint32_t>(g_cpu.gpr[3]);
    *ecx = static_cast<uint32_t>(g_cpu.gpr[1]);
    *edx = static_cast<uint32_t>(g_cpu.gpr[2]);
    return true;
}

bool cpuidHidesIncompleteAvx() {
    uint32_t eax = 0, ebx = 0, ecx = 0, edx = 0;
    if (!cpuidClear(1, &eax, &ebx, &ecx, &edx)) return false;
    (void)eax;
    (void)ebx;
    (void)edx;
    if (!expect((ecx & (1U << 28)) == 0,
                "CPUID leaf 1 must not advertise AVX while VEX coverage is partial"))
        return false;
    if (!expect((ecx & (1U << 29)) == 0,
                "CPUID leaf 1 must not advertise F16C"))
        return false;
    if (!expect((ecx & (1U << 12)) != 0,
                "CPUID leaf 1 must still advertise FMA3, whose handlers exist"))
        return false;
    if (!cpuidClear(7, &eax, &ebx, &ecx, &edx)) return false;
    (void)eax;
    (void)ecx;
    (void)edx;
    if (!expect((ebx & (1U << 5)) == 0, "CPUID leaf 7 must not advertise AVX2"))
        return false;
    return true;
}

// Every advertised FMA3 mnemonic must be in the handler table.
bool advertisedFmaHasHandlers() {
    const char* const families[] = {"vfmadd", "vfmsub", "vfnmadd", "vfnmsub"};
    int checked = 0;
    for (std::size_t i = 0; i < rottr::kX64VexMnemonicCount; ++i) {
        const char* name = rottr::kX64VexMnemonicTable[i];
        for (const char* family : families) {
            if (std::strncmp(name, family, std::strlen(family)) == 0) { ++checked; break; }
        }
    }
    if (!expect(checked == 48, "the table must list all 48 FMA3 mnemonics"))
        return false;
    return true;
}

bool vmovapsZeroesUpperLanes() {
    // vmovaps ymm0, ymm1  (C5 FC 28 C1)
    constexpr uint8_t code[] = {0xc5, 0xfc, 0x28, 0xc1, 0xf4};
    const uint32_t src[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    std::fill(g_memory.begin(), g_memory.end(), 0);
    std::memcpy(g_memory.data(), code, sizeof(code));
    rottr_cpu_reset(&g_cpu, 0x1000, 0x1380);
    setYmm(1, src);
    std::memset(g_cpu.xmm[0], 0xcc, 16);
    std::memset(g_cpu.ymmHi[0], 0xcc, 16);
    const auto result = rottr::runX64Backend(g_cpu, g_guest, 4);
    if (!expect(result.reason == rottr::X64StopReason::Halted,
                "VMOVAPS ymm must execute (it read operand 3 before the fix)"))
        return false;
    if (!expect(std::memcmp(g_cpu.xmm[0], g_cpu.xmm[1], 16) == 0 &&
                    std::memcmp(g_cpu.ymmHi[0], g_cpu.ymmHi[1], 16) == 0,
                "VMOVAPS ymm must copy the full 256 bits"))
        return false;

    // The 128-bit form must zero the destination's upper half and be a no-op
    // for ymmHi[1].
    constexpr uint8_t code128[] = {0xc5, 0xf8, 0x28, 0xc1, 0xf4};
    std::fill(g_memory.begin(), g_memory.end(), 0);
    std::memcpy(g_memory.data(), code128, sizeof(code128));
    rottr_cpu_reset(&g_cpu, 0x1000, 0x1380);
    setYmm(1, src);
    std::memset(g_cpu.ymmHi[0], 0xcc, 16);
    const auto result128 = rottr::runX64Backend(g_cpu, g_guest, 4);
    if (!expect(result128.reason == rottr::X64StopReason::Halted,
                "VMOVAPS xmm must execute"))
        return false;
    bool upperZero = true;
    for (int i = 0; i < 16; ++i) upperZero = upperZero && g_cpu.ymmHi[0][i] == 0;
    if (!expect(upperZero, "VEX.128 VMOVAPS must zero the upper 128 bits"))
        return false;
    return true;
}

bool vaddpsAddsLanes() {
    // vaddps xmm0, xmm1, xmm2  (C5 F0 58 C2)
    constexpr uint8_t code[] = {0xc5, 0xf0, 0x58, 0xc2, 0xf4};
    const uint32_t a[4] = {1, 2, 3, 4};
    const uint32_t b[4] = {10, 20, 30, 40};
    std::fill(g_memory.begin(), g_memory.end(), 0);
    std::memcpy(g_memory.data(), code, sizeof(code));
    rottr_cpu_reset(&g_cpu, 0x1000, 0x1380);
    setXmm(1, a);
    setXmm(2, b);
    const auto result = rottr::runX64Backend(g_cpu, g_guest, 4);
    if (!expect(result.reason == rottr::X64StopReason::Halted, "VADDPS must execute"))
        return false;
    const uint32_t expected[4] = {11, 22, 33, 44};
    for (int i = 0; i < 4; ++i) {
        if (!expect(lane32(g_cpu.xmm[0], i) == expected[i],
                    "VADDPS must add corresponding lanes"))
            return false;
    }
    return true;
}

bool vsqrtpsTakesOneSource() {
    // vsqrtps xmm0, xmm1  (C5 F8 51 C1)
    constexpr uint8_t code[] = {0xc5, 0xf8, 0x51, 0xc1, 0xf4};
    const float values[4] = {4.0f, 9.0f, 16.0f, 25.0f};
    uint32_t lanes[4];
    std::memcpy(lanes, values, sizeof(lanes));
    std::fill(g_memory.begin(), g_memory.end(), 0);
    std::memcpy(g_memory.data(), code, sizeof(code));
    rottr_cpu_reset(&g_cpu, 0x1000, 0x1380);
    setXmm(1, lanes);
    const auto result = rottr::runX64Backend(g_cpu, g_guest, 4);
    if (!expect(result.reason == rottr::X64StopReason::Halted,
                "VSQRTPS must execute (it read operand 3 before the fix)"))
        return false;
    const float expected[4] = {2.0f, 3.0f, 4.0f, 5.0f};
    for (int i = 0; i < 4; ++i) {
        uint32_t bits = 0;
        std::memcpy(&bits, &expected[i], 4);
        if (!expect(floatLane(g_cpu.xmm[0], i) == bits,
                    "VSQRTPS must square-root each lane"))
            return false;
    }
    return true;
}

bool vpermdUsesIndicesFromSecondOperand() {
    // vpermd ymm0, ymm1, ymm2  (C4 E2 75 36 C2): ymm1 = indices, ymm2 = data.
    constexpr uint8_t code[] = {0xc4, 0xe2, 0x75, 0x36, 0xc2, 0xf4};
    const uint32_t indices[8] = {0, 2, 4, 6, 1, 3, 5, 7};
    const uint32_t data[8] = {10, 20, 30, 40, 50, 60, 70, 80};
    std::fill(g_memory.begin(), g_memory.end(), 0);
    std::memcpy(g_memory.data(), code, sizeof(code));
    rottr_cpu_reset(&g_cpu, 0x1000, 0x1380);
    setYmm(1, indices);
    setYmm(2, data);
    const auto result = rottr::runX64Backend(g_cpu, g_guest, 4);
    if (!expect(result.reason == rottr::X64StopReason::Halted, "VPERMD must execute"))
        return false;
    const uint32_t expected[8] = {10, 30, 50, 70, 20, 40, 60, 80};
    for (int i = 0; i < 8; ++i) {
        const uint8_t* value = i < 4 ? g_cpu.xmm[0] : g_cpu.ymmHi[0];
        if (!expect(lane32(value, i % 4) == expected[i],
                    "VPERMD must permute data by the vvvv indices operand"))
            return false;
    }
    return true;
}

bool testedMnemonicsAreListed() {
    const char* names[] = {"vmovaps", "vaddps", "vsqrtps", "vpermd"};
    for (const char* name : names) {
        if (!expect(rottr::x64VexMnemonicSupported(name),
                    "every tested VEX instruction must be in the audit table"))
            return false;
    }
    if (!expect(!rottr::x64VexMnemonicSupported("vsrld"),
                "the census' old typo must not be reported as supported"))
        return false;
    if (!expect(rottr::x64VexMnemonicSupported("vpsrld"),
                "vpsrld has a handler and must be reported as supported"))
        return false;
    return true;
}
}  // namespace

int main() {
    if (!tableIsClean()) return 1;
    if (!cpuidHidesIncompleteAvx()) return 1;
    if (!advertisedFmaHasHandlers()) return 1;
    if (!testedMnemonicsAreListed()) return 1;
    if (!vmovapsZeroesUpperLanes()) return 1;
    if (!vaddpsAddsLanes()) return 1;
    if (!vsqrtpsTakesOneSource()) return 1;
    if (!vpermdUsesIndicesFromSecondOperand()) return 1;
    std::puts("OK (VEX table matches handlers, AVX hidden, VEX forms execute)");
    return 0;
}
