// Zydis-backed x86-64 decode wrapper with a per-RIP decode cache (plan step B1).
// Shared by the census tool, the x64_exec executor and the ARM64 translator.

#pragma once

#include "rottr/x64_runtime.h"

#include <Zydis/Zydis.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace rottr {

// A decoded instruction. Only the visible operands are stored; hidden operands
// (flags, RSP updates) are derived by the executor from the mnemonic.
struct X64Instruction {
    ZydisDecodedInstruction info;
    ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT_VISIBLE];
    uint8_t bytes[kX64MaxInstructionBytes];
};

enum class X64DecodeStatus : uint8_t {
    Ok,
    FetchFault,  // RIP (or the bytes after it) is outside the supplied memory
    Invalid      // bytes do not form a valid x86-64 instruction
};

struct X64DecodeStats {
    uint64_t hits = 0;
    uint64_t misses = 0;
    uint64_t invalidatedEntries = 0;
    uint64_t flushes = 0;
};

// Stateless decode of the instruction at the start of [data, data + size).
X64DecodeStatus x64DecodeBytes(const uint8_t* data, size_t size, X64Instruction& out);

constexpr size_t kX64DecodeCacheEntries = 4096;  // power of two

// Direct-mapped decode cache keyed by RIP. An instance is owned by one thread
// (see x64ThreadDecodeCache); invalidation requests from other threads are
// picked up at the next decode through a global epoch log.
class X64DecodeCache {
public:
    X64DecodeCache();

    // Decodes the instruction at `rip`. On Ok, `out` points at a cache entry
    // that stays valid until the next decode() call on this cache. Cache hits
    // re-compare the instruction bytes with memory, so writes to code pages
    // are never served stale even before an explicit invalidation arrives.
    X64DecodeStatus decode(const X64GuestMemory& memory, uint64_t rip,
                           const X64Instruction*& out);

    void flush();
    // Drops all entries and releases the table memory (used on onTrimMemory).
    void releaseMemory();
    const X64DecodeStats& stats() const { return stats_; }

private:
    struct Entry {
        uint64_t rip = 0;
        bool valid = false;
        X64Instruction insn{};
    };

    void ensureTable();
    void sync();
    void invalidateRange(uint64_t begin, uint64_t end);

    std::vector<Entry> entries_;
    uint64_t epoch_ = 0;
    X64DecodeStats stats_;
};

X64DecodeCache& x64ThreadDecodeCache();

// Invalidate cached decodes overlapping [address, address + size). Called on
// VirtualProtect, VirtualFree and writes that touch executable pages. A size
// of 0 invalidates everything.
void x64DecodeInvalidateRange(uint64_t address, uint64_t size);
void x64DecodeInvalidateAll();

}  // namespace rottr
