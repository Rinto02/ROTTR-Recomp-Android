#include "rottr/x64_runtime.h"

#include <cstdio>
#include <string>
#include <array>

int main() {
    if (rottr::hasWindowsX64ExecutionBackend()) {
        std::puts("Unexpected: a complete Windows x64 game runtime is not linked");
        return 1;
    }
    const std::string report = rottr::describeWindowsX64ExecutionBackend();
    if (report.find("Game CPU: Windows x86-64") == std::string::npos ||
        report.find("Windows x86-64 game runtime: NOT AVAILABLE") == std::string::npos ||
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
    const rottr::X64RunResult result = rottr::runX64Backend(cpu, memory, 8);
    if (result.reason != rottr::X64StopReason::Halted || cpu.gpr[0] != 42) {
        std::puts("Production x64 backend dispatch failed its smoke test");
        return 1;
    }
    std::puts("OK");
    return 0;
}
