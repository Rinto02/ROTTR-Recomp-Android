#include "rottr/arm64_block_cache.h"
#include "rottr/x64_cpu_backend.h"
#include "rottr/x64_runtime.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;
using Clock = std::chrono::steady_clock;

void appendMovAdd(Bytes& out) {
    out.push_back(0x48);
    out.push_back(0xb8);
    out.push_back(5);
    for (int i = 1; i < 8; ++i) out.push_back(0);
    out.insert(out.end(), {0x48, 0x83, 0xc0, 0x07});
}

uint64_t execute(bool cached, rottr::X64GuestMemory& memory,
                 rottr::arm64::BlockCache* cache) {
    rottr_cpu cpu{};
    cpu.rip = memory.base;
    if (cached) {
        rottr::arm64::runX64Translated(cpu, memory, 2, *cache);
    } else {
        rottr::arm64::runX64Translated(cpu, memory, 2);
    }
    return cpu.gpr[0];
}

// A tight counted loop, so throughput is measured inside one backend call
// instead of per-call overhead: xor eax,eax; inc rax; cmp rax,imm32; jne -8.
Bytes loopProgram() {
    Bytes out = {
        0x48, 0x31, 0xC0,                    // xor rax, rax
        0x48, 0x83, 0xC0, 0x01,              // inc rax
        0x48, 0x3D, 0, 0, 0, 0,              // cmp rax, imm32
        0x75, 0xF8,                          // jne -8 (back to inc)
    };
    constexpr uint32_t kIterations = 1000000;
    std::memcpy(&out[9], &kIterations, sizeof(kIterations));
    out.resize(0x40, 0);
    return out;
}

}  // namespace

int main() {
    if (!rottr::arm64::hasArm64TranslationBackend()) {
        std::puts("SKIP: host is not AArch64; native benchmark did not run");
        return 77;
    }

    Bytes bytes;
    appendMovAdd(bytes);
    bytes.resize(0x100, 0);
    rottr::X64GuestMemory memory{0x1000, bytes.data(), bytes.size(), true, true};

    constexpr int iterations = 2000;
    const uint64_t uncached = execute(false, memory, nullptr);

    rottr::arm64::BlockCache cache;
    const uint64_t cached = execute(true, memory, &cache);
    if (uncached != cached || cached != 12) {
        std::printf("FAIL: cached and uncached results differ (%llu vs %llu)\n",
                    static_cast<unsigned long long>(uncached),
                    static_cast<unsigned long long>(cached));
        return 1;
    }

    const auto uncachedStart = Clock::now();
    for (int i = 0; i < iterations; ++i) {
        if (execute(false, memory, nullptr) != cached) return 1;
    }
    const auto uncachedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                Clock::now() - uncachedStart).count();

    const auto cachedStart = Clock::now();
    for (int i = 0; i < iterations; ++i) {
        if (execute(true, memory, &cache) != cached) return 1;
    }
    const auto cachedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                              Clock::now() - cachedStart).count();

    if (cache.stats().hits == 0) {
        std::puts("FAIL: benchmark did not hit cached blocks");
        return 1;
    }
    std::printf("uncached=%lldms cached=%lldms hits=%zu\n",
                static_cast<long long>(uncachedNs / 1000000),
                static_cast<long long>(cachedNs / 1000000), cache.stats().hits);

    // S32: the >=300 MIPS target is measured on the active CPU backend, so name
    // it and report millions of guest instructions per second.
    constexpr double kInstructionsPerRun = 2.0;  // mov + add
    const double cachedSeconds = static_cast<double>(cachedNs) / 1e9;
    const double mips = cachedSeconds > 0.0
                                ? (iterations * kInstructionsPerRun) /
                                          cachedSeconds / 1e6
                                : 0.0;
    std::printf("backend=%s active=%s mips=%.2f\n",
                rottr::cpuBackendName(rottr::activeCpuBackend()),
                rottr::hasExternalCpuBackend() ? "external" : "built-in", mips);

    // S32: the >=300 MIPS target is a throughput number, so measure one tight
    // counted loop through the production backend instead of many short calls.
    Bytes loop = loopProgram();
    rottr::X64GuestMemory loopMemory{0x8000, loop.data(), loop.size(), true, true};
    rottr_cpu loopCpu{};
    loopCpu.rip = loopMemory.base;
    constexpr uint64_t kBudget = 3000000;  // 1,000,000 iterations x 3 ops
    const auto loopStart = Clock::now();
    const rottr::X64RunResult loopResult =
            rottr::runX64Backend(loopCpu, loopMemory, kBudget);
    const auto loopNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            Clock::now() - loopStart).count();
    if (loopResult.reason != rottr::X64StopReason::InstructionBudgetExceeded ||
        loopResult.instructionsExecuted == 0 || loopNs <= 0) {
        std::printf("FAIL: loop benchmark stopped on %d after %llu instructions\n",
                    static_cast<int>(loopResult.reason),
                    static_cast<unsigned long long>(
                            loopResult.instructionsExecuted));
        return 1;
    }
    const double loopSeconds = static_cast<double>(loopNs) / 1e9;
    const double loopMips =
            static_cast<double>(loopResult.instructionsExecuted) / loopSeconds /
            1e6;
    std::printf("throughput=%llu instructions in %lldms = %.2f MIPS (%s)\n",
                static_cast<unsigned long long>(
                        loopResult.instructionsExecuted),
                static_cast<long long>(loopNs / 1000000), loopMips,
                rottr::cpuBackendName(rottr::activeCpuBackend()));

    std::printf("OK (cached translation matched results with %zu block hits)\n",
                cache.stats().hits);
    return 0;
}