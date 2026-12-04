// S32: CPU backend selection and the FEXCore runtime probe.
//
// The point of this test is honesty: the default build must name the executor
// it really uses, must not claim an external core, and must report a missing
// FEXCore library as missing rather than as an available backend.
#include "rottr/fex_probe.h"
#include "rottr/x64_cpu_backend.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace {

int g_failures = 0;

bool expect(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
    return condition;
}

}  // namespace

int main() {
    // ---- 1. Every backend id has a distinct, non-empty name. ----
    const rottr::CpuBackendId ids[] = {
        rottr::CpuBackendId::BuiltinExecutor, rottr::CpuBackendId::Interpreter,
        rottr::CpuBackendId::Arm64Translator, rottr::CpuBackendId::FexCore};
    for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); ++i) {
        const char* name = rottr::cpuBackendName(ids[i]);
        if (!expect(name != nullptr && std::strlen(name) > 0,
                    "every CPU backend id must have a name"))
            return 1;
        for (size_t j = i + 1; j < sizeof(ids) / sizeof(ids[0]); ++j)
            if (!expect(std::strcmp(name, rottr::cpuBackendName(ids[j])) != 0,
                        "CPU backend names must be distinct"))
                return 1;
    }

    // ---- 2. The active backend matches the build definition. ----
    const rottr::CpuBackendId active = rottr::activeCpuBackend();
#if defined(ROTTR_CPU_BACKEND_FEX)
    expect(active == rottr::CpuBackendId::FexCore,
           "ROTTR_CPU_BACKEND_FEX must select the FEXCore backend");
    expect(rottr::hasExternalCpuBackend(),
           "a FEXCore build must report an external core");
#else
    expect(active != rottr::CpuBackendId::FexCore,
           "a build without FEXCore must not select it");
    expect(!rottr::hasExternalCpuBackend(),
           "a build without FEXCore must not claim an external core");
#endif

    // ---- 3. The probe reports what it found, not what it hopes. ----
    const rottr::FexCoreProbe probe = rottr::probeFexCore();
    if (probe.libraryFound) {
        expect(!probe.libraryPath.empty(),
               "a found FEXCore library must report its path");
    } else {
        expect(probe.libraryPath.empty(),
               "a missing FEXCore library must not report a path");
        expect(!probe.detail.empty(),
               "a missing FEXCore library must explain why");
    }
#if !defined(ROTTR_CPU_BACKEND_FEX)
    if (probe.libraryFound)
        expect(probe.detail.find("no FEXCore adapter") != std::string::npos,
               "without the adapter, a found library must name the missing "
               "adapter");
#endif

    // ---- 4. The dispatcher runs guest code on the built-in backend. ----
    // mov rax, 5 ; add rax, 7
    uint8_t code[] = {0x48, 0xB8, 5, 0, 0, 0, 0, 0, 0, 0,
                      0x48, 0x83, 0xC0, 7};
    rottr::X64GuestMemory memory{0x4000, code, sizeof(code), true, true};
    rottr_cpu cpu{};
    cpu.rip = memory.base;
    const rottr::X64RunResult result =
            rottr::runOnActiveCpuBackend(cpu, memory, 2);
    expect(result.reason == rottr::X64StopReason::InstructionBudgetExceeded,
           "the active backend must stop when the instruction budget runs out");
    expect(result.instructionsExecuted == 2,
           "the active backend must report the two instructions it executed");
    expect(cpu.gpr[0] == 12, "the active backend must compute mov+add = 12");

    if (g_failures != 0) {
        std::fprintf(stderr, "FAIL: %d checks failed\n", g_failures);
        return 1;
    }
    std::printf("PASS: CPU backend %s, external=%s, FEXCore library=%s\n",
                rottr::cpuBackendName(active),
                rottr::hasExternalCpuBackend() ? "yes" : "no",
                probe.libraryFound ? probe.libraryPath.c_str() : "not found");
    return 0;
}
