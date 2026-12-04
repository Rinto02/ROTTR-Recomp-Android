// S32: FEXCore CPU backend adapter.
//
// Compiled only when ROTTR_CPU_BACKEND=fex. FEXCore JITs guest code into the
// host address space and resolves every guest load/store through its own
// memory manager. Bridging that to rottr's guest mapping is the open work of
// the spike: the core must be told where the guest image lives, and a stop
// reason has to come back from FEXCore's exit path.
//
// Until that bridge exists this adapter refuses to run. The previous version
// built a CPUState, called ExecuteThread and then reported `Halted` with
// instructionsExecuted=0, which would have told the Win32 layer that guest
// code had finished normally while nothing had been executed. That is exactly
// the fake success the project forbids, so it is gone.
#include "rottr/x64_cpu_backend.h"

#include "rottr/x64_runtime.h"

namespace rottr {

X64RunResult runX64OnFexCore(rottr_cpu& cpu, const X64GuestMemory& memory,
                             uint64_t instructionBudget) {
    (void)cpu;
    (void)memory;
    (void)instructionBudget;
    X64RunResult result;
    result.reason = X64StopReason::UnsupportedInstruction;
    result.instructionsExecuted = 0;
    result.detail = "UNIMPL FEXCore: guest memory registration is not "
                    "implemented; refusing to run with unmapped memory";
    return result;
}

}  // namespace rottr
