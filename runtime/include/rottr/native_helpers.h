// E2: recognition of Rift's link-time constant-pool helpers.
//
// The .rdata constant pools are already mapped by the loader (A2). This module
// provides host implementations of the native_* helpers the lifted code calls
// (native_memcpy/memset/memmove/memcmp/strlen/vsprintf) that operate on guest
// memory and delegate to the real CRT semantics, plus a name->function lookup
// the translator uses to wire a recognized helper to its host implementation.
#pragma once

#include <cstdint>
#include <string>

namespace rottr {

using NativeHelper = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t);

// Returns the host implementation for a recognized Rift native_* helper, or
// nullptr when the name is not a known helper.
NativeHelper recognizeNativeHelper(const std::string& name);

}  // namespace rottr