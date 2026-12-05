#include "rottr/x64_runtime.h"
#include "rottr/x64_bridge.h"
#include "rottr/arm64_translator_runtime.h"
#include "rottr/x64_cpu_backend.h"
#include "rottr/x64_exec.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <pthread.h>
#include <unordered_set>
#include <utility>

namespace rottr {
namespace {

std::atomic<bool> g_executionStopRequested{false};
std::mutex g_heartbeatMutex;
X64HeartbeatCallback g_heartbeatCallback;

// Last stop seen by runX64Backend. A failed DLL entry point only reports
// "could not complete" today; this keeps the reason, RIP and fault address so
// the boot report can name the instruction that stopped the guest.
std::atomic<int> g_lastStopReason{-1};
std::atomic<uint64_t> g_lastStopRip{0};
std::atomic<uint64_t> g_lastStopFaultAddress{0};

// A2: guest instructions executed across every backend call, so a report that
// stops inside a DLL entry point still shows the real total.
std::atomic<uint64_t> g_totalGuestInstructions{0};

// ---- K3.3: safe points and stop-the-world ----
struct SafepointThread {
    std::atomic<bool> parked{false};
    std::atomic<bool> suspended{false};
    uint64_t token = 0;  // host thread id (pthread_t)
};
std::mutex g_safepointMutex;
std::condition_variable g_safepointCv;
std::unordered_set<SafepointThread*> g_safepointThreads;
bool g_stopTheWorld = false;
std::atomic<bool> g_stopTheWorldRequested{false};
thread_local SafepointThread* g_thisSafepoint = nullptr;
uint64_t currentThreadToken() {
    return static_cast<uint64_t>(pthread_self());
}

}  // namespace

namespace {
// Registration is reference counted: a host call made by a guest thread opens
// its own scope, and that nested scope must not unregister the thread while the
// guest is still executing.
thread_local int g_safepointDepth = 0;
}  // namespace

void registerGuestThreadSafepoint() {
    if (g_thisSafepoint != nullptr) {
        ++g_safepointDepth;
        return;
    }
    static thread_local SafepointThread self;
    g_thisSafepoint = &self;
    self.token = currentThreadToken();
    g_safepointDepth = 1;
    std::lock_guard<std::mutex> lock(g_safepointMutex);
    g_safepointThreads.insert(&self);
}

void unregisterGuestThreadSafepoint() {
    SafepointThread* self = g_thisSafepoint;
    if (self == nullptr) return;
    if (--g_safepointDepth > 0) return;
    g_thisSafepoint = nullptr;
    std::lock_guard<std::mutex> lock(g_safepointMutex);
    g_safepointThreads.erase(self);
    self->parked.store(false);
    g_safepointCv.notify_all();
}

void guestThreadSafepoint() {
    if (!g_stopTheWorldRequested.load(std::memory_order_acquire) &&
        (g_thisSafepoint == nullptr || !g_thisSafepoint->suspended.load()))
        return;
    if (g_thisSafepoint == nullptr) registerGuestThreadSafepoint();
    SafepointThread* self = g_thisSafepoint;
    std::unique_lock<std::mutex> lock(g_safepointMutex);
    const bool mustPark = g_stopTheWorld || self->suspended.load();
    if (!mustPark) return;
    self->parked.store(true);
    g_safepointCv.notify_all();
    g_safepointCv.wait(lock, [] {
        return !g_stopTheWorld && !g_thisSafepoint->suspended.load();
    });
    self->parked.store(false);
}

bool stopTheWorld(uint64_t timeoutMs) {
    std::unique_lock<std::mutex> lock(g_safepointMutex);
    if (g_stopTheWorld) return true;  // already stopped by another thread
    g_stopTheWorld = true;
    g_stopTheWorldRequested.store(true, std::memory_order_release);
    const auto deadline = std::chrono::steady_clock::now() +
            std::chrono::milliseconds(timeoutMs == 0 ? 5000 : timeoutMs);
    const auto allOthersParked = [] {
        for (SafepointThread* thread : g_safepointThreads) {
            if (thread == g_thisSafepoint) continue;
            if (!thread->parked.load()) return false;
        }
        return true;
    };
    if (!g_safepointCv.wait_until(lock, deadline, allOthersParked)) {
        g_stopTheWorld = false;
        g_stopTheWorldRequested.store(false, std::memory_order_release);
        g_safepointCv.notify_all();
        return false;
    }
    return true;
}

void startTheWorld() {
    {
        std::lock_guard<std::mutex> lock(g_safepointMutex);
        g_stopTheWorld = false;
        g_stopTheWorldRequested.store(false, std::memory_order_release);
    }
    g_safepointCv.notify_all();
}

namespace {
SafepointThread* findSafepointByToken(uint64_t token) {
    for (SafepointThread* thread : g_safepointThreads) {
        if (thread->token == token) return thread;
    }
    return nullptr;
}
}  // namespace

bool suspendGuestThread(uint64_t token, uint64_t timeoutMs) {
    std::unique_lock<std::mutex> lock(g_safepointMutex);
    SafepointThread* target = findSafepointByToken(token);
    if (target == nullptr) {
        // Not registered: the thread is not executing guest code, so there is
        // no guest context to park. Treat that as already suspended instead of
        // pretending a park happened.
        return true;
    }
    target->suspended.store(true);
    const auto deadline = std::chrono::steady_clock::now() +
            std::chrono::milliseconds(timeoutMs == 0 ? 5000 : timeoutMs);
    const auto parkedOrGone = [&] {
        return target->parked.load() ||
               g_safepointThreads.count(target) == 0;
    };
    if (!g_safepointCv.wait_until(lock, deadline, parkedOrGone)) {
        target->suspended.store(false);
        g_safepointCv.notify_all();
        return false;
    }
    return true;
}

bool resumeGuestThread(uint64_t token) {
    {
        std::lock_guard<std::mutex> lock(g_safepointMutex);
        SafepointThread* target = findSafepointByToken(token);
        if (target == nullptr) return false;
        target->suspended.store(false);
    }
    g_safepointCv.notify_all();
    return true;
}

bool guestThreadIsParked(uint64_t token) {
    std::lock_guard<std::mutex> lock(g_safepointMutex);
    SafepointThread* target = findSafepointByToken(token);
    return target != nullptr && target->parked.load();
}

void setX64HeartbeatCallback(X64HeartbeatCallback callback) {
    std::lock_guard<std::mutex> lock(g_heartbeatMutex);
    g_heartbeatCallback = std::move(callback);
}

namespace {
std::atomic<uint32_t> g_lastFastFailCode{0xffffffffU};
}  // namespace
uint32_t lastGuestFastFailCode() { return g_lastFastFailCode.load(); }
void recordGuestFastFailCode(uint32_t code) { g_lastFastFailCode.store(code); }

void resetX64ExecutionStop() {
    g_executionStopRequested.store(false);
}

void requestX64ExecutionStop() {
    g_executionStopRequested.store(true);
}

bool x64ExecutionStopRequested() {
    return g_executionStopRequested.load();
}

bool pollX64ExecutionControl(const rottr_cpu& cpu, uint64_t instructionsExecuted) {
    // K3.3: park at a safe point while a stop-the-world request is outstanding.
    guestThreadSafepoint();
    if (x64ExecutionStopRequested() || isExitRequested()) return true;

    static thread_local uint64_t lastCheckedInstruction = 0;
    static thread_local auto lastHeartbeat = std::chrono::steady_clock::now();
    if (instructionsExecuted < lastCheckedInstruction ||
        instructionsExecuted - lastCheckedInstruction < 1024)
        return false;
    lastCheckedInstruction = instructionsExecuted;

    const auto now = std::chrono::steady_clock::now();
    if (now - lastHeartbeat < std::chrono::seconds(1)) return false;
    lastHeartbeat = now;
    X64HeartbeatCallback callback;
    {
        std::lock_guard<std::mutex> lock(g_heartbeatMutex);
        callback = g_heartbeatCallback;
    }
    if (callback) callback(cpu, instructionsExecuted);
    return x64ExecutionStopRequested();
}

X64RunResult runX64Backend(rottr_cpu& cpu, const X64GuestMemory& memory,
                           uint64_t instructionBudget) {
    X64RunResult result = runOnActiveCpuBackend(cpu, memory, instructionBudget);
    g_totalGuestInstructions.fetch_add(result.instructionsExecuted,
                                      std::memory_order_relaxed);
    g_lastStopReason.store(static_cast<int>(result.reason));
    g_lastStopRip.store(cpu.rip);
    g_lastStopFaultAddress.store(result.faultAddress);
    return result;
}

uint64_t totalGuestInstructionsExecuted() {
    return g_totalGuestInstructions.load(std::memory_order_relaxed);
}

void resetGuestInstructionCount() {
    g_totalGuestInstructions.store(0, std::memory_order_relaxed);
}

const char* describeX64StopReason(X64StopReason reason) {
    switch (reason) {
        case X64StopReason::Halted: return "halted";
        case X64StopReason::Returned: return "returned";
        case X64StopReason::StopRequested: return "stop requested";
        case X64StopReason::InstructionBudgetExceeded:
            return "instruction budget exceeded";
        case X64StopReason::InvalidMemory: return "invalid memory";
        case X64StopReason::ReadOnlyMemory: return "read-only memory";
        case X64StopReason::UnsupportedInstruction:
            return "unsupported instruction";
        case X64StopReason::InvalidCpuState: return "invalid CPU state";
    }
    return "unknown";
}

bool lastX64StopReason(X64StopReason& reason, uint64_t& rip,
                       uint64_t& faultAddress) {
    const int stored = g_lastStopReason.load();
    if (stored < 0) return false;
    reason = static_cast<X64StopReason>(stored);
    rip = g_lastStopRip.load();
    faultAddress = g_lastStopFaultAddress.load();
    return true;
}

bool hasWindowsX64ExecutionBackend() {
    // Neither the interpreter nor the partial DBT implements a complete game runtime.
    return false;
}

std::string describeWindowsX64ExecutionBackend() {
#if defined(__aarch64__)
    const char* host = "Android ARM64";
#elif defined(__x86_64__)
    const char* host = "x86-64 host";
#else
    const char* host = "unsupported host architecture";
#endif

    std::string report = std::string("CPU host: ") + host +
            "\nGame CPU: Windows x86-64 (PE32+)\n";
    report += hasX64InstructionInterpreter()
            ? "Windows x86-64 execution: builtin interpreter available (partial)\n"
            : "Windows x86-64 execution: unavailable (interpreter not linked)\n";
    report += arm64::hasArm64TranslationBackend()
            ? "AArch64 DBT: available (partial; interpreter fallback)\n"
            : "AArch64 DBT: not active on this host\n";
    report += "Complete Windows x86-64 game runtime: incomplete\n"
              "Remaining requirements include full ISA and Windows API coverage, "
              "game DLLs and DirectX COM integration.\n";
    return report;
}

}  // namespace rottr
