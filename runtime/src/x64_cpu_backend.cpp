// S32: CPU backend interface implementation.
//
// Provides a single dispatch point (runOnActiveCpuBackend) that selects the
// build-time CPU core. The FEXCore path is guarded by ROTTR_CPU_BACKEND_FEX;
// when FEXCore is not linked in, hasExternalCpuBackend() is false and the
// FEXCore branch is never compiled, so nothing pretends to run guest code.
#include "rottr/x64_cpu_backend.h"

#include "rottr/arm64_translator_runtime.h"
#include "rottr/x64_exec.h"

namespace rottr {

const char* cpuBackendName(CpuBackendId id) {
    switch (id) {
        case CpuBackendId::BuiltinExecutor: return "x64_exec executor";
        case CpuBackendId::Interpreter: return "portable interpreter";
        case CpuBackendId::Arm64Translator: return "in-repo ARM64 DBT";
        case CpuBackendId::FexCore: return "FEXCore";
    }
    return "unknown CPU backend";
}

CpuBackendId activeCpuBackend() {
#if defined(ROTTR_CPU_BACKEND_FEX)
    return CpuBackendId::FexCore;
#elif defined(ROTTR_X64_EXEC)
    return CpuBackendId::BuiltinExecutor;
#elif defined(__aarch64__)
    return CpuBackendId::Arm64Translator;
#else
    return CpuBackendId::Interpreter;
#endif
}

bool hasExternalCpuBackend() {
#if defined(ROTTR_CPU_BACKEND_FEX)
    return true;
#else
    return false;
#endif
}

X64RunResult runOnActiveCpuBackend(rottr_cpu& cpu, const X64GuestMemory& memory,
                                   uint64_t instructionBudget) {
#if defined(ROTTR_CPU_BACKEND_FEX)
    // Provided by the FEXCore adapter (runtime/src/fex_backend.cpp) when the
    // core is linked. It returns a real stop reason; it never fabricates one.
    return runX64OnFexCore(cpu, memory, instructionBudget);
#elif defined(ROTTR_X64_EXEC)
    return runX64Exec(cpu, memory, instructionBudget);
#elif defined(__aarch64__)
    return arm64::runX64Translated(cpu, memory, instructionBudget);
#else
    return runX64Interpreter(cpu, memory, instructionBudget);
#endif
}

}  // namespace rottr