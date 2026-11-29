#include "rottr/x64_decode.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <mutex>

namespace rottr {
namespace {

struct InvalidationRecord {
    uint64_t epoch = 0;
    uint64_t begin = 0;
    uint64_t end = 0;
    bool all = false;
};

constexpr size_t kMaxInvalidationLog = 256;

std::mutex g_logMutex;
std::deque<InvalidationRecord> g_log;
std::atomic<uint64_t> g_epoch{0};

const ZydisDecoder& decoder() {
    static const ZydisDecoder instance = [] {
        ZydisDecoder value;
        ZydisDecoderInit(&value, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
        return value;
    }();
    return instance;
}

size_t slotFor(uint64_t rip) {
    // Fibonacci hashing keeps neighbouring instructions in different slots.
    return static_cast<size_t>((rip * 0x9E3779B97F4A7C15ull) >> 40) &
           (kX64DecodeCacheEntries - 1);
}

void pushRecord(uint64_t begin, uint64_t end, bool all) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    InvalidationRecord record;
    record.epoch = g_epoch.load(std::memory_order_relaxed) + 1;
    record.begin = begin;
    record.end = end;
    record.all = all;
    g_log.push_back(record);
    while (g_log.size() > kMaxInvalidationLog) g_log.pop_front();
    g_epoch.store(record.epoch, std::memory_order_release);
}

}  // namespace

X64DecodeStatus x64DecodeBytes(const uint8_t* data, size_t size, X64Instruction& out) {
    if (data == nullptr || size == 0) return X64DecodeStatus::FetchFault;
    ZydisDecodedInstruction info;
    ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
    const ZyanStatus status =
        ZydisDecoderDecodeFull(&decoder(), data, size, &info, operands);
    if (!ZYAN_SUCCESS(status) || info.length == 0) {
        // Fewer than 15 bytes were available and the decoder ran out of input.
        if (status == ZYDIS_STATUS_NO_MORE_DATA && size < kX64MaxInstructionBytes)
            return X64DecodeStatus::FetchFault;
        return X64DecodeStatus::Invalid;
    }
    out.info = info;
    std::memset(out.operands, 0, sizeof(out.operands));
    const size_t visible =
        std::min<size_t>(info.operand_count_visible, ZYDIS_MAX_OPERAND_COUNT_VISIBLE);
    for (size_t i = 0; i < visible; ++i) out.operands[i] = operands[i];
    std::memset(out.bytes, 0, sizeof(out.bytes));
    std::memcpy(out.bytes, data, std::min<size_t>(info.length, sizeof(out.bytes)));
    return X64DecodeStatus::Ok;
}

X64DecodeCache::X64DecodeCache() { epoch_ = g_epoch.load(std::memory_order_acquire); }

void X64DecodeCache::ensureTable() {
    if (entries_.empty()) entries_.resize(kX64DecodeCacheEntries);
}

void X64DecodeCache::flush() {
    for (Entry& entry : entries_) entry.valid = false;
    ++stats_.flushes;
}

void X64DecodeCache::releaseMemory() {
    entries_.clear();
    entries_.shrink_to_fit();
    ++stats_.flushes;
}

void X64DecodeCache::invalidateRange(uint64_t begin, uint64_t end) {
    for (Entry& entry : entries_) {
        if (!entry.valid) continue;
        const uint64_t entryEnd = entry.rip + entry.insn.info.length;
        if (entry.rip < end && entryEnd > begin) {
            entry.valid = false;
            ++stats_.invalidatedEntries;
        }
    }
}

void X64DecodeCache::sync() {
    if (g_epoch.load(std::memory_order_acquire) == epoch_) return;
    std::lock_guard<std::mutex> lock(g_logMutex);
    const uint64_t current = g_epoch.load(std::memory_order_relaxed);
    // If the log no longer reaches back to our epoch we missed records: flush.
    if (g_log.empty() || g_log.front().epoch > epoch_ + 1) {
        flush();
    } else {
        for (const InvalidationRecord& record : g_log) {
            if (record.epoch <= epoch_) continue;
            if (record.all) {
                flush();
            } else {
                invalidateRange(record.begin, record.end);
            }
        }
    }
    epoch_ = current;
}

X64DecodeStatus X64DecodeCache::decode(const X64GuestMemory& memory, uint64_t rip,
                                       const X64Instruction*& out) {
    out = nullptr;
    ensureTable();
    sync();
    if (memory.data == nullptr || rip < memory.base || rip - memory.base >= memory.size)
        return X64DecodeStatus::FetchFault;
    const size_t offset = static_cast<size_t>(rip - memory.base);
    const size_t available = std::min<size_t>(memory.size - offset, kX64MaxInstructionBytes);
    const uint8_t* code = memory.data + offset;

    Entry& entry = entries_[slotFor(rip)];
    if (entry.valid && entry.rip == rip && entry.insn.info.length <= available &&
        std::memcmp(entry.insn.bytes, code, entry.insn.info.length) == 0) {
        ++stats_.hits;
        out = &entry.insn;
        return X64DecodeStatus::Ok;
    }

    ++stats_.misses;
    X64Instruction fresh{};
    const X64DecodeStatus status = x64DecodeBytes(code, available, fresh);
    if (status != X64DecodeStatus::Ok) {
        entry.valid = false;
        return status;
    }
    entry.rip = rip;
    entry.insn = fresh;
    entry.valid = true;
    out = &entry.insn;
    return X64DecodeStatus::Ok;
}

X64DecodeCache& x64ThreadDecodeCache() {
    thread_local X64DecodeCache cache;
    return cache;
}

void x64DecodeInvalidateRange(uint64_t address, uint64_t size) {
    if (size == 0) {
        pushRecord(0, 0, true);
        return;
    }
    const uint64_t end = address + size < address ? UINT64_MAX : address + size;
    pushRecord(address, end, false);
}

void x64DecodeInvalidateAll() { pushRecord(0, 0, true); }

}  // namespace rottr
