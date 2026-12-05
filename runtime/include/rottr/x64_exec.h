// Zydis-driven x86-64 executor (plan step B2). Dispatches on the decoded
// mnemonic with generic operand access and lazy arithmetic flags. The old
// reference interpreter (x64_interpreter.cpp) stays in the tree and is used by
// runX64Backend only when the ROTTR_X64_EXEC build option is OFF.

#pragma once

#include <vector>
#include "rottr/x64_runtime.h"

#include <cstdint>

namespace rottr {

X64RunResult runX64Exec(rottr_cpu& cpu, const X64GuestMemory& memory,
                        uint64_t instructionBudget);

// True when runX64Backend dispatches to runX64Exec.
bool x64ExecIsDefaultBackend();

// Shared by the executor's coverage metadata and census.
bool x64ExecutorSupportsMnemonic(const char* mnemonic);

// Number of Jcc instructions so far executed by the fused compare-and-branch
// path instead of a full executor loop iteration. Diagnostic counter for the
// S31 performance test.
uint64_t x64ExecFusedBranchCount();

// Last guest RIPs executed on the calling thread (oldest first, at most 32).
std::vector<uint64_t> recentGuestRips();
}  // namespace rottr
