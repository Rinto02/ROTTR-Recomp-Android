// Roadmap step 27: Add CPUID, RDTSC, XGETBV.
// Pass: only implemented features are advertised.
#include "rottr/x64_runtime.h"
#include "x64_test_runner.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {
bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

constexpr uint64_t kBase = 0x1000;
constexpr size_t kMemSize = 0x1000;

struct Run {
    rottr_cpu cpu{};
    rottr::X64RunResult result{};
};

// Run `code` to completion with the given initial EAX/ECX.
Run runWith(uint64_t eax, uint64_t ecx, const std::vector<uint8_t>& code) {
    std::vector<uint8_t> memory(kMemSize, 0);
    std::memcpy(memory.data(), code.data(), code.size());
    rottr_cpu cpu{};
    rottr_cpu_reset(&cpu, kBase, kBase + 0x800);
    cpu.gpr[0] = eax;  // rax
    cpu.gpr[1] = ecx;  // rcx
    const rottr::X64GuestMemory guest{kBase, memory.data(), memory.size(), true, true};
    // Test the shipping backend: it is the path that reads x64_capabilities.h.
    auto result = rottr::runX64Backend(cpu, guest, 16);
    return Run{cpu, result};
}

std::string vendorString(const rottr_cpu& cpu) {
    char vendor[13] = {};
    uint32_t ebx = static_cast<uint32_t>(cpu.gpr[3]);
    uint32_t edx = static_cast<uint32_t>(cpu.gpr[2]);
    uint32_t ecx = static_cast<uint32_t>(cpu.gpr[1]);
    std::memcpy(vendor + 0, &ebx, 4);
    std::memcpy(vendor + 4, &edx, 4);
    std::memcpy(vendor + 8, &ecx, 4);
    return std::string(vendor, 12);
}

bool cpuidLeaf0() {
    const std::vector<uint8_t> code = {0x0f, 0xa2, 0xf4};  // cpuid; hlt
    Run run = runWith(0, 0, code);
    if (!expect(run.result.reason == rottr::X64StopReason::Halted,
                "CPUID leaf 0 must execute"))
        return false;
    uint32_t maxLeaf = static_cast<uint32_t>(run.cpu.gpr[0]);
    if (!expect(maxLeaf == 0x1FU, "CPUID leaf 0 must report basic leaf 0xD"))
        return false;
    if (!expect(vendorString(run.cpu) == "ROTTR-RECOMP",
                "CPUID must report the runtime's own vendor string"))
        return false;
    return true;
}

bool cpuidLeaf1AdvertisesImplementedFeatures() {
    const std::vector<uint8_t> code = {0x0f, 0xa2, 0xf4};
    Run run = runWith(1, 0, code);
    if (!expect(run.result.reason == rottr::X64StopReason::Halted,
                "CPUID leaf 1 must execute"))
        return false;
    uint32_t ecx = static_cast<uint32_t>(run.cpu.gpr[1]);
    uint32_t edx = static_cast<uint32_t>(run.cpu.gpr[2]);
    constexpr uint32_t expectedEcx =
        (1U << 0) | (1U << 1) | (1U << 9) | (1U << 12) | (1U << 13) |
        (1U << 19) | (1U << 20) | (1U << 23) | (1U << 25) | (1U << 26) |
        (1U << 27);
    // AVX (28) and F16C (29) must stay hidden while VEX support is incomplete.
    constexpr uint32_t expectedEdx =
        (1U << 0) | (1U << 4) | (1U << 24) | (1U << 25) | (1U << 26);
    if (!expect(ecx == expectedEcx, "CPUID leaf 1 ECX must match implemented features"))
        return false;
    if (!expect(edx == expectedEdx, "CPUID leaf 1 EDX must match implemented features"))
        return false;
    uint32_t ebx = static_cast<uint32_t>(run.cpu.gpr[3]);
    if (!expect(((ebx >> 16) & 0xffU) == 1U,
                "CPUID leaf 1 must report one logical processor"))
        return false;
    return true;
}

bool cpuidLeaf7BmiAndAvx2() {
    Run run = runWith(7, 0, {0x0f, 0xa2, 0xf4});
    constexpr uint32_t expectedEbx = (1U << 3) | (1U << 8);  // no AVX2
    if (!expect(run.result.reason == rottr::X64StopReason::Halted,
                "CPUID leaf 7 must execute")) return false;
    if (!expect(static_cast<uint32_t>(run.cpu.gpr[3]) == expectedEbx,
                "CPUID leaf 7 must advertise BMI1 and BMI2 only")) return false;
    return true;
}

bool cpuidXstateLeaves() {
    Run base = runWith(0xDU, 0, {0x0f, 0xa2, 0xf4});
    if (!expect(base.result.reason == rottr::X64StopReason::Halted,
                "CPUID leaf 0xD subleaf 0 must execute")) return false;
    if (!expect(static_cast<uint32_t>(base.cpu.gpr[0]) == 0x7U &&
                static_cast<uint32_t>(base.cpu.gpr[3]) == 832U &&
                static_cast<uint32_t>(base.cpu.gpr[1]) == 832U,
                "CPUID leaf 0xD must report x87/SSE/AVX and the 832-byte area"))
        return false;
    Run opt = runWith(0xDU, 1, {0x0f, 0xa2, 0xf4});
    if (!expect(static_cast<uint32_t>(opt.cpu.gpr[0]) == 1U,
                "CPUID leaf 0xD subleaf 1 must advertise XSAVEOPT")) return false;
    Run avx = runWith(0xDU, 2, {0x0f, 0xa2, 0xf4});
    if (!expect(static_cast<uint32_t>(avx.cpu.gpr[0]) == 256U &&
                static_cast<uint32_t>(avx.cpu.gpr[3]) == 576U,
                "CPUID leaf 0xD subleaf 2 must report the AVX component layout"))
        return false;
    return true;
}

bool cpuidBrandString() {
    char brand[49] = {};
    for (uint32_t leaf = 0x80000002U; leaf <= 0x80000004U; ++leaf) {
        Run run = runWith(leaf, 0, {0x0f, 0xa2, 0xf4});
        const uint32_t registers[4] = {
            static_cast<uint32_t>(run.cpu.gpr[0]),
            static_cast<uint32_t>(run.cpu.gpr[3]),
            static_cast<uint32_t>(run.cpu.gpr[1]),
            static_cast<uint32_t>(run.cpu.gpr[2])
        };
        std::memcpy(brand + (leaf - 0x80000002U) * 16U,
                    registers, sizeof(registers));
    }
    if (!expect(std::string(brand).find("ROTTR Recomp x86-64 Virtual CPU") == 0,
                "extended CPUID brand leaves must return the guest brand string"))
        return false;
    return true;
}

bool cpuidDeterministicCaches() {
    Run l1d = runWith(4, 0, {0x0f, 0xa2, 0xf4});
    const uint32_t l1dEax = static_cast<uint32_t>(l1d.cpu.gpr[0]);
    const uint32_t l1dEbx = static_cast<uint32_t>(l1d.cpu.gpr[3]);
    if (!expect((l1dEax & 0x1FU) == 1U && ((l1dEax >> 5U) & 7U) == 1U,
                "CPUID leaf 4 subleaf 0 must report L1 data cache")) return false;
    if (!expect((l1dEbx & 0xFFFU) == 63U &&
                (((l1dEbx >> 22U) & 0x3FFU) + 1U) == 8U &&
                static_cast<uint32_t>(l1d.cpu.gpr[1]) + 1U == 64U,
                "CPUID leaf 4 L1 data geometry must be 64-byte, 8-way, 64-set"))
        return false;

    Run l2 = runWith(4, 2, {0x0f, 0xa2, 0xf4});
    if (!expect((static_cast<uint32_t>(l2.cpu.gpr[0]) & 0x1FU) == 3U &&
                ((static_cast<uint32_t>(l2.cpu.gpr[0]) >> 5U) & 7U) == 2U &&
                static_cast<uint32_t>(l2.cpu.gpr[1]) + 1U == 1024U,
                "CPUID leaf 4 subleaf 2 must report the 512 KiB L2 cache"))
        return false;
    Run end = runWith(4, 3, {0x0f, 0xa2, 0xf4});
    if (!expect(end.cpu.gpr[0] == 0 && end.cpu.gpr[1] == 0 &&
                end.cpu.gpr[2] == 0 && end.cpu.gpr[3] == 0,
                "CPUID leaf 4 must terminate after the implemented caches"))
        return false;
    return true;
}

bool cpuidTopology() {
    Run smt = runWith(0x1FU, 0, {0x0f, 0xa2, 0xf4});
    if (!expect(static_cast<uint32_t>(smt.cpu.gpr[3]) == 1U &&
                static_cast<uint32_t>(smt.cpu.gpr[1]) == 0x100U,
                "CPUID topology subleaf 0 must report one SMT thread"))
        return false;
    Run core = runWith(0x1FU, 1, {0x0f, 0xa2, 0xf4});
    if (!expect(static_cast<uint32_t>(core.cpu.gpr[3]) == 1U &&
                static_cast<uint32_t>(core.cpu.gpr[1]) == 0x201U,
                "CPUID topology subleaf 1 must report one core"))
        return false;
    Run end = runWith(0x1FU, 2, {0x0f, 0xa2, 0xf4});
    if (!expect(end.cpu.gpr[0] == 0 && end.cpu.gpr[1] == 0 &&
                end.cpu.gpr[2] == 0 && end.cpu.gpr[3] == 0,
                "CPUID topology must terminate after core level"))
        return false;
    return true;
}

bool cpuidExtendedCacheLeaves() {
    Run l1 = runWith(0x80000005ULL, 0, {0x0f, 0xa2, 0xf4});
    if (!expect(static_cast<uint32_t>(l1.cpu.gpr[1]) == 0x20080140U &&
                static_cast<uint32_t>(l1.cpu.gpr[2]) == 0x20080140U,
                "extended CPUID leaf 5 must report 32 KiB L1 caches"))
        return false;
    Run l2 = runWith(0x80000006ULL, 0, {0x0f, 0xa2, 0xf4});
    if (!expect(static_cast<uint32_t>(l2.cpu.gpr[1]) == 0x02006140U,
                "extended CPUID leaf 6 must report 512 KiB L2 cache"))
        return false;
    return true;
}

bool cpuidExtendedFeatureBits() {
    Run run = runWith(0x80000001ULL, 0, {0x0f, 0xa2, 0xf4});
    if (!expect(static_cast<uint32_t>(run.cpu.gpr[1]) == (1U << 5),
                "extended CPUID must advertise LZCNT")) return false;
    if (!expect(static_cast<uint32_t>(run.cpu.gpr[2]) ==
                    ((1U << 27) | (1U << 29)),
                "extended CPUID must advertise RDTSCP and long mode")) return false;
    return true;
}

bool cpuidExtended() {
    const std::vector<uint8_t> code = {0x0f, 0xa2, 0xf4};
    Run run = runWith(0x80000000ULL, 0, code);
    if (!expect(run.result.reason == rottr::X64StopReason::Halted,
                "CPUID extended leaf must execute"))
        return false;
    if (!expect(static_cast<uint32_t>(run.cpu.gpr[0]) == 0x80000006U,
                "CPUID 0x80000000 must report the implemented extended leaf"))
        return false;
    return true;
}

bool cpuidUnknownLeafIsZero() {
    const std::vector<uint8_t> code = {0x0f, 0xa2, 0xf4};
    Run run = runWith(0x12345678ULL, 0, code);
    if (!expect(run.result.reason == rottr::X64StopReason::Halted,
                "unknown CPUID leaf must execute"))
        return false;
    if (!expect(run.cpu.gpr[0] == 0 && run.cpu.gpr[1] == 0 &&
                    run.cpu.gpr[2] == 0 && run.cpu.gpr[3] == 0,
                "unknown CPUID leaf must return zeros"))
        return false;
    return true;
}

bool rdtscMonotonic() {
    // rdtsc; mov rbx,rax; mov rsi,rdx; rdtsc; hlt
    const std::vector<uint8_t> code = {
        0x0f, 0x31,
        0x48, 0x89, 0xc3,
        0x48, 0x89, 0xd6,
        0x0f, 0x31,
        0xf4,
    };
    Run run = runWith(0, 0, code);
    if (!expect(run.result.reason == rottr::X64StopReason::Halted,
                "RDTSC program must halt"))
        return false;
    uint64_t t1 = (run.cpu.gpr[6] << 32) | (run.cpu.gpr[3] & 0xffffffffULL);
    uint64_t t2 = (run.cpu.gpr[2] << 32) | (run.cpu.gpr[0] & 0xffffffffULL);
    if (!expect(t2 >= t1, "RDTSC must be monotonic"))
        return false;
    if (!expect(t1 != 0, "RDTSC must return a nonzero timestamp"))
        return false;
    // EDX:EAX must be zero-extended writes, not leave stale high bits.
    if (!expect((run.cpu.gpr[0] >> 32) == 0 && (run.cpu.gpr[2] >> 32) == 0,
                "RDTSC must write only EDX:EAX"))
        return false;
    return true;
}

bool xgetbvSupported() {
    // mov ecx,0; xgetbv; hlt
    const std::vector<uint8_t> code = {
        0xb9, 0x00, 0x00, 0x00, 0x00,
        0x0f, 0x01, 0xd0,
        0xf4,
    };
    Run run = runWith(0, 0, code);
    if (!expect(run.result.reason == rottr::X64StopReason::Halted,
                "XGETBV must execute"))
        return false;
    uint64_t xcr0 = (run.cpu.gpr[2] << 32) | (run.cpu.gpr[0] & 0xffffffffULL);
    if (!expect(xcr0 == 0x7,
                "XGETBV must report the implemented x87/SSE/AVX state mask"))
        return false;
    return true;
}
}  // namespace

int main() {
    if (!cpuidLeaf0()) return 1;
    if (!cpuidBrandString()) return 1;
    if (!cpuidDeterministicCaches()) return 1;
    if (!cpuidTopology()) return 1;
    if (!cpuidExtendedCacheLeaves()) return 1;
    if (!cpuidLeaf1AdvertisesImplementedFeatures()) return 1;
    if (!cpuidLeaf7BmiAndAvx2()) return 1;
    if (!cpuidXstateLeaves()) return 1;
    if (!cpuidExtended()) return 1;
    if (!cpuidExtendedFeatureBits()) return 1;
    if (!cpuidUnknownLeafIsZero()) return 1;
    if (!rdtscMonotonic()) return 1;
    if (!xgetbvSupported()) return 1;
    std::puts("OK (capability CPUID leaves, rdtsc monotonic, xgetbv)");
    return 0;
}
