#pragma once

#include "rottr/guest.h"
#include "rottr/guest_mem.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace rottr {

enum class X64StopReason : uint8_t {
    Halted, Returned, StopRequested, InstructionBudgetExceeded, InvalidMemory,
    ReadOnlyMemory, UnsupportedInstruction, InvalidCpuState
};

// Longest legal x86-64 instruction.
constexpr size_t kX64MaxInstructionBytes = 15;

struct X64GuestMemory {
    uint64_t base = 0;
    uint8_t* data = nullptr;
    size_t size = 0;
    bool writable = false;
    bool executable = false;
    rottr_guest_mem* allocator = nullptr;
};

struct X64RunResult {
    X64StopReason reason = X64StopReason::InvalidCpuState;
    uint64_t instructionsExecuted = 0;
    uint64_t faultAddress = 0;
    std::string detail;
};

// Limited, bounds-checked x86-64 interpreter for controlled guest-code tests.
// Unsupported encodings stop execution; they are never silently treated as NOPs.
X64RunResult runX64Interpreter(rottr_cpu& cpu, const X64GuestMemory& memory,
                               uint64_t instructionBudget);
// Production execution entry used by guest callbacks. Selects ARM64 DBT on
// AArch64 and the reference interpreter elsewhere.
X64RunResult runX64Backend(rottr_cpu& cpu, const X64GuestMemory& memory,
                           uint64_t instructionBudget);
// Human-readable name of a stop reason for logs and boot reports.
const char* describeX64StopReason(X64StopReason reason);
// Reason, RIP and fault address of the most recent runX64Backend call. Returns
// false before the backend has run. Used to explain a failed DLL entry point.
bool lastX64StopReason(X64StopReason& reason, uint64_t& rip,
                       uint64_t& faultAddress);
using X64HeartbeatCallback =
        std::function<void(const rottr_cpu& cpu, uint64_t instructionsExecuted)>;
void setX64HeartbeatCallback(X64HeartbeatCallback callback);
// Code (ECX) of the most recent unhandled `int 29h` fast-fail, 0xffffffff when
// none has happened. Lets a failed DLL entry say why the CRT gave up.
uint32_t lastGuestFastFailCode();
void recordGuestFastFailCode(uint32_t code);
void resetX64ExecutionStop();
void requestX64ExecutionStop();
bool x64ExecutionStopRequested();
bool pollX64ExecutionControl(const rottr_cpu& cpu, uint64_t instructionsExecuted);

// K3.3: safe points and stop-the-world. Guest threads register while they are
// allowed to execute guest code; a stop request parks them at the next safe
// point and returns only when every other registered thread is parked.
void registerGuestThreadSafepoint();
void unregisterGuestThreadSafepoint();
// Parks the calling thread while a stop-the-world request is outstanding.
// Called from the executor safe point; returns after the world restarts.
void guestThreadSafepoint();
// Requests a stop-the-world and waits for all other registered guest threads
// to park. Returns false when some thread does not reach a safe point in time.
bool stopTheWorld(uint64_t timeoutMs);
// Releases all parked guest threads.
void startTheWorld();
// True when the guest thread identified by `token` is parked at a safe point,
// which is the only state in which its register file may be read from another
// thread (S20).
bool guestThreadIsParked(uint64_t token);

// K3.4: per-thread suspend/resume. token is the host thread id (pthread_t
// cast to uint64_t). A suspended thread parks at its next safe point and
// stays parked until resumed. suspend returns false when the thread is
// registered but does not reach a safe point before the timeout.
bool suspendGuestThread(uint64_t token, uint64_t timeoutMs);
// Returns false when the token names no registered or already-resumed thread.
bool resumeGuestThread(uint64_t token);
bool hasX64InstructionInterpreter();

// A CPU interpreter alone is not a complete Windows x86-64 execution runtime.
// Total guest instructions executed through runX64Backend since the last
// resetGuestInstructionCount(). The boot report used to print only the final
// run's count (0 when the stop happened in a DLL entry point), so the real
// work was invisible.
uint64_t totalGuestInstructionsExecuted();
void resetGuestInstructionCount();

bool hasWindowsX64ExecutionBackend();
std::string describeWindowsX64ExecutionBackend();

}  // namespace rottr
