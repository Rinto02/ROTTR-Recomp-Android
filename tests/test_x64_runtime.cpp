#include "rottr/x64_runtime.h"
#include "rottr/x64_cpu_backend.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <array>

int main() {
    // Default build: builtin executor, no external FEXCore core linked.
    if (rottr::activeCpuBackend() != rottr::CpuBackendId::BuiltinExecutor) {
        std::puts("FAIL: expected the builtin executor in the default build");
        return 1;
    }
    if (rottr::hasExternalCpuBackend()) {
        std::puts("FAIL: no external core is linked in this build");
        return 1;
    }

    const char* name = rottr::cpuBackendName(rottr::activeCpuBackend());
    if (name == nullptr || std::strcmp(name, "x64_exec executor") != 0) {
        std::puts("FAIL: cpuBackendName mismatch");
        return 1;
    }

    // A complete Windows x64 game runtime is not linked yet.
    if (rottr::hasWindowsX64ExecutionBackend()) {
        std::puts("Unexpected: a complete Windows x64 game runtime is not linked");
        return 1;
    }
    const std::string report = rottr::describeWindowsX64ExecutionBackend();
    if (report.find("Game CPU: Windows x86-64") == std::string::npos ||
        report.find("Windows x86-64 execution: builtin interpreter available (partial)") ==
                std::string::npos ||
        report.find("Complete Windows x86-64 game runtime: incomplete") ==
                std::string::npos ||
        report.find("cannot execute yet") != std::string::npos ||
        report.find("AArch64 DBT:") == std::string::npos) {
        std::puts("Missing or misleading x64 backend status");
        return 1;
    }

    std::array<uint8_t, 16> code{
        0x48, 0xb8, 42, 0, 0, 0, 0, 0, 0, 0, 0xf4
    };
    rottr::X64GuestMemory memory{0x1000, code.data(), code.size(), true, true};
    rottr_cpu cpu{};
    rottr_cpu_reset(&cpu, memory.base, memory.base + memory.size);
    rottr::resetGuestInstructionCount();
    const rottr::X64RunResult result = rottr::runX64Backend(cpu, memory, 8);
    if (result.reason != rottr::X64StopReason::Halted || cpu.gpr[0] != 42) {
        std::puts("Production x64 backend dispatch failed its smoke test");
        return 1;
    }
    // A2: the process-wide total accumulates every backend call. The report
    // used to print only the last run, which is 0 when boot stops in a DLL.
    if (result.instructionsExecuted != 2 ||
        rottr::totalGuestInstructionsExecuted() != 2) {
        std::printf("FAIL: total instruction count %llu, run %llu\n",
                    static_cast<unsigned long long>(
                            rottr::totalGuestInstructionsExecuted()),
                    static_cast<unsigned long long>(
                            result.instructionsExecuted));
        return 1;
    }
    rottr_cpu_reset(&cpu, memory.base, memory.base + memory.size);
    const rottr::X64RunResult second = rottr::runX64Backend(cpu, memory, 8);
    if (second.instructionsExecuted != 2 ||
        rottr::totalGuestInstructionsExecuted() != 4) {
        std::printf("FAIL: the total must accumulate across calls (got %llu)\n",
                    static_cast<unsigned long long>(
                            rottr::totalGuestInstructionsExecuted()));
        return 1;
    }
    rottr::resetGuestInstructionCount();
    if (rottr::totalGuestInstructionsExecuted() != 0) {
        std::puts("FAIL: resetGuestInstructionCount must clear the total");
        return 1;
    }
    std::puts("OK");
    return 0;
}
