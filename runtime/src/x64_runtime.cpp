#include "rottr/x64_runtime.h"
#include "rottr/arm64_translator_runtime.h"

namespace rottr {

X64RunResult runX64Backend(rottr_cpu& cpu, const X64GuestMemory& memory,
                           uint64_t instructionBudget) {
#if defined(__aarch64__)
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
