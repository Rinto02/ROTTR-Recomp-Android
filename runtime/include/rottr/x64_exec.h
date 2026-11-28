// Zydis-driven x86-64 executor (plan step B2). Dispatches on the decoded
// mnemonic with generic operand access and lazy arithmetic flags. The old
// reference interpreter (x64_interpreter.cpp) stays in the tree and is used by
// runX64Backend only when the ROTTR_X64_EXEC build option is OFF.

#pragma once

#include "rottr/x64_runtime.h"

#include <cstdint>

namespace rottr {

X64RunResult runX64Exec(rottr_cpu& cpu, const X64GuestMemory& memory,
                        uint64_t instructionBudget);

// True when runX64Backend dispatches to runX64Exec.
bool x64ExecIsDefaultBackend();

}  // namespace rottr
