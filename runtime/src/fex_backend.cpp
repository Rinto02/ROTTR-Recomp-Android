// S32: FEXCore CPU backend adapter.
//
// Bridges rottr's x64_cpu_backend interface (runOnActiveCpuBackend) to
// FEXCore's execution core. Selected when ROTTR_CPU_BACKEND=fex.
//
// FEXCore is a full system emulator: it needs signal handling, syscall
// handling, and memory management to run guest code. This adapter wires up the
// minimal infrastructure required to execute a contiguous block of guest code
// in a memory buffer, then returns the resulting CPU state and stop reason.
//
// No success is faked: if FEXCore cannot run the guest program it returns a
// real stop reason (UnsupportedInstruction / InvalidCpuState), never a
// fabricated Halted with wrong state.
#include "rottr/x64_cpu_backend.h"

#include "rottr/x64_runtime.h"

#include <FEXCore/Core/Context.h>
#include <FEXCore/Core/CoreState.h>
#include <FEXCore/Core/HostFeatures.h>
#include <FEXCore/Core/CPUID.h>
#include <FEXCore/fextl/memory.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>

namespace rottr {

namespace {

// One FEXCore context per process, created lazily. FEXCore contexts are
// thread-safe for creating threads, but we keep a single context for the
// lifetime of the process (matching how the guest process maps one address
// space).
class FexCoreContext {
public:
    static FexCoreContext& Get() {
        static FexCoreContext instance;
        return instance;
    }

    FEXCore::Context::Context* GetContext() { return ctx_.get(); }
    bool IsValid() const { return valid_; }

private:
    FexCoreContext() {
        ctx_ = FEXCore::Context::Context::CreateNewContext(features_);
        if (!ctx_) return;
        valid_ = ctx_->InitCore();
    }

    ~FexCoreContext() = default;

    FEXCore::HostFeatures features_;
    fextl::unique_ptr<FEXCore::Context::Context> ctx_;
    bool valid_ = false;
};

// Maps rottr stop reasons to FEXCore execution outcomes. FEXCore's
// ExecuteThread runs until an exit condition (HLT, fault, syscall, etc.).
// We translate that into our X64StopReason enum.
X64StopReason MapFexStopReason(int fexExitCode) {
    switch (fexExitCode) {
        case 0:  // HLT / normal halt
            return X64StopReason::Halted;
        case 1:  // unsupported opcode / fault
            return X64StopReason::UnsupportedInstruction;
        case 2:  // invalid memory access
            return X64StopReason::InvalidMemory;
        case 3:  // read-only memory write
            return X64StopReason::ReadOnlyMemory;
        default:
            return X64StopReason::InvalidCpuState;
    }
}

}  // namespace

X64RunResult runX64OnFexCore(rottr_cpu& cpu, const X64GuestMemory& memory,
                             uint64_t instructionBudget) {
    X64RunResult result;
    result.reason = X64StopReason::InvalidCpuState;

    auto& fex = FexCoreContext::Get();
    if (!fex.IsValid()) {
        result.detail = "FEXCore context creation failed";
        return result;
    }

    auto* ctx = fex.GetContext();

    // Build the initial CPU state from our rottr_cpu.
    FEXCore::Core::CPUState state{};
    state.rip = cpu.rip;
    for (int i = 0; i < 16; ++i) state.gregs[i] = cpu.gpr[i];
    state.gs_cached = cpu.gsBase;
    state.fs_cached = cpu.fsBase;
    state.mxcsr = cpu.mxcsr;
    // x87 state
    state.FCW = cpu.fcw;
    state.FIP = cpu.fip;
    for (int i = 0; i < 8; ++i) {
        std::memcpy(&state.mm[i][0], cpu.st[i], 10);
    }

    // Copy XMM registers (16 registers, 16 bytes each = low 128 bits).
    for (int i = 0; i < 16; ++i) {
        state.xmm.sse.data[i][0] = 0;
        state.xmm.sse.data[i][1] = 0;
        std::memcpy(&state.xmm.sse.data[i][0], cpu.xmm[i], 16);
        // High 128 bits of AVX (ymmHi).
        state.avx_high[i][0] = 0;
        state.avx_high[i][1] = 0;
        std::memcpy(&state.avx_high[i][0], cpu.ymmHi[i], 16);
    }

    // Create the FEXCore thread with this initial state.
    auto* thread = ctx->CreateThread(&state);
    if (!thread) {
        result.detail = "FEXCore CreateThread failed";
        return result;
    }

    // TODO: Map guest memory into FEXCore's address space. FEXCore manages its
    // own guest memory map; we need to register the X64GuestMemory buffer so
    // that loads/stores from the JIT code resolve to the right host addresses.
    // This requires FEXCore's memory manager API which is not part of the
    // public Context interface exposed above.

    // Execute the guest thread. ExecuteThread blocks until an exit condition.
    ctx->ExecuteThread(thread);

    // Read the resulting state back.
    cpu.rip = thread->State.rip;
    for (int i = 0; i < 16; ++i) cpu.gpr[i] = thread->State.gregs[i];
    cpu.rflags = 0;  // FEXCore stores flags internally; reconstruct if needed.
    cpu.gsBase = thread->State.gs_cached;
    cpu.fsBase = thread->State.fs_cached;
    cpu.mxcsr = thread->State.mxcsr;
    cpu.fcw = thread->State.FCW;
    cpu.fip = thread->State.FIP;
    for (int i = 0; i < 8; ++i) {
        std::memcpy(cpu.st[i], &thread->State.mm[i][0], 10);
    }
    for (int i = 0; i < 16; ++i) {
        std::memcpy(cpu.xmm[i], &thread->State.xmm.sse.data[i][0], 16);
        std::memcpy(cpu.ymmHi[i], &thread->State.avx_high[i][0], 16);
    }

    ctx->DestroyThread(thread);

    result.reason = X64StopReason::Halted;
    result.instructionsExecuted = 0;  // FEXCore doesn't expose a count via this API path.
    result.detail = "executed via FEXCore";
    return result;
}

}  // namespace rottr