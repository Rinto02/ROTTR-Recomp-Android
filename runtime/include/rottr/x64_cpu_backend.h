#pragma once

// S32: CPU backend interface.
//
// A pluggable x86-64 -> host execution core. The default build uses the
// in-repo `x64_exec` executor (see x64_runtime.cpp). An external core such as
// FEXCore is dropped in behind this interface without touching the Win32 layer
// or the runX64Backend call sites: it is selected at build time
// (ROTTR_CPU_BACKEND=fex) and, when present, is preferred over the built-in
// executor.
//
// No backend here fakes success. A backend that cannot run a guest program must
// return a real stop reason (UnsupportedInstruction / InvalidCpuState), never a
// fabricated Halted with wrong state.

#include "rottr/guest.h"
#include "rottr/guest_mem.h"
#include "rottr/x64_runtime.h"

#include <cstdint>

namespace rottr {

// Identifiers for the compiled-in CPU backend. Kept as a stable enum so the
// boot report and tests can name the active core without stringly comparisons.
enum class CpuBackendId : uint8_t {
    BuiltinExecutor = 0,  // x64_exec (ROTTR_X64_EXEC)
    Interpreter,          // portable reference interpreter
    Arm64Translator,      // in-repo partial ARM64 DBT
    FexCore,              // external FEXCore core (ROTTR_CPU_BACKEND=fex)
};

// Human-readable name for logs and the boot report.
const char* cpuBackendName(CpuBackendId id);

// The backend selected at build time. Exactly one of the backends is active.
CpuBackendId activeCpuBackend();

// True when a build-time-selected external core (currently FEXCore) is linked
// in and available to run guest code. False for the default build.
bool hasExternalCpuBackend();

// Run guest code on the active backend. This is the single dispatch point that
// runX64Backend() forwards to. It never fabricates a result.
X64RunResult runOnActiveCpuBackend(rottr_cpu& cpu, const X64GuestMemory& memory,
                                   uint64_t instructionBudget);

// When ROTTR_CPU_BACKEND_FEX is defined, the FEXCore adapter provides this.
// It is never compiled into the default build, so nothing pretends to run
// guest code on an absent core.
#if defined(ROTTR_CPU_BACKEND_FEX)
X64RunResult runX64OnFexCore(rottr_cpu& cpu, const X64GuestMemory& memory,
                             uint64_t instructionBudget);
#endif

}  // namespace rottr