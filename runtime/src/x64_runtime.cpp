#include "rottr/x64_runtime.h"
#include "rottr/x64_bridge.h"
#include "rottr/arm64_translator_runtime.h"
#include "rottr/x64_exec.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <utility>

namespace rottr {
namespace {

std::atomic<bool> g_executionStopRequested{false};
std::mutex g_heartbeatMutex;
X64HeartbeatCallback g_heartbeatCallback;

}  // namespace

void setX64HeartbeatCallback(X64HeartbeatCallback callback) {
    std::lock_guard<std::mutex> lock(g_heartbeatMutex);
    g_heartbeatCallback = std::move(callback);
}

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
#if defined(ROTTR_X64_EXEC)
    // Default Play path: Zydis-driven executor (step B2). Build with
    // -DROTTR_X64_EXEC=OFF to use the old interpreter/translator dispatch.
    return runX64Exec(cpu, memory, instructionBudget);
#elif defined(__aarch64__)
    return arm64::runX64Translated(cpu, memory, instructionBudget);
#else
    return runX64Interpreter(cpu, memory, instructionBudget);
#endif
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
            ? "x86-64 interpreter: available (limited instruction subset)\n"
            : "x86-64 interpreter: NOT LINKED\n";
    report += arm64::hasArm64TranslationBackend()
            ? "AArch64 DBT: available (partial; interpreter fallback)\n"
            : "AArch64 DBT: not active on this host\n";
    report += "Windows x86-64 game runtime: NOT AVAILABLE\n"
              "Missing: complete ISA coverage, process startup, Windows API coverage, "
              "game DLLs and DirectX COM integration.\n"
              "ROTTR.exe cannot execute yet.\n";
    return report;
}

}  // namespace rottr
