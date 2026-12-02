#pragma once

#include "rottr/arm64_translator_runtime.h"
#include "rottr/x64_bridge.h"
#include "rottr/x64_runtime.h"

#include <cstdlib>

// CPU tests use this indirection so the same programs run through the backend
// the game uses (x64_exec when ROTTR_X64_EXEC is ON) and, in CI, through the
// AArch64 translation dispatcher. Each program starts with no stale stop/exit
// request from the previous independent test.
inline rottr::X64RunResult runX64ForTest(rottr_cpu& cpu,
                                         const rottr::X64GuestMemory& memory,
                                         uint64_t instructionBudget) {
    const char* translated = std::getenv("ROTTR_TRANSLATED_TESTS");
    if (translated != nullptr && translated[0] != '\0' &&
        rottr::arm64::hasArm64TranslationBackend()) {
        return rottr::arm64::runX64Translated(cpu, memory, instructionBudget);
    }
    rottr::resetExitRequest();
    rottr::resetX64ExecutionStop();
    return rottr::runX64Backend(cpu, memory, instructionBudget);
}
