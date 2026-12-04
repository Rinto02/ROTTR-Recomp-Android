#include "rottr/x64_bridge.h"
#include "rottr/x64_runtime.h"
#include "rottr/win32_host.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>

#if defined(__linux__)
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace rottr {

namespace {

struct HostCallEntry {
    uint64_t guestAddr = 0;
    HostProc proc = nullptr;
    HostComProc comProc = nullptr;
    std::string module;
    std::string function;
    uint32_t symbolId = 0;
    std::atomic<uint64_t> calls{0};
};

constexpr size_t kApiCallRingSize = 256;
constexpr size_t kMaxTraceSymbols = 4096;
constexpr size_t kTraceModuleNameSize = 64;
constexpr size_t kTraceFunctionNameSize = 96;
struct ApiCallSlot {
    std::atomic<uint64_t> sequence{0};
    std::atomic<uint32_t> symbolId{0};
    std::array<std::atomic<uint64_t>, 8> arguments{};
    std::atomic<uint64_t> result{0};
    std::atomic<uint64_t> threadId{0};
    std::atomic<uint32_t> lastErrorBefore{0};
    std::atomic<uint32_t> lastErrorAfter{0};
};

struct TraceSymbol {
    char module[kTraceModuleNameSize]{};
    char function[kTraceFunctionNameSize]{};
};

std::vector<std::unique_ptr<HostCallEntry>> g_hostCallProcs;
std::once_flag g_hostModulesOnce;
std::array<ApiCallSlot, kApiCallRingSize> g_apiCallRing{};
std::array<TraceSymbol, kMaxTraceSymbols> g_traceSymbols{};
std::array<std::atomic<uint64_t>, kMaxTraceSymbols> g_traceCallCounts{};
static_assert(std::atomic<uint64_t>::is_always_lock_free,
              "API trace atomics must be lock-free in a signal handler");
std::atomic<uint32_t> g_traceSymbolCount{0};
std::atomic<uint64_t> g_apiCallWriteIndex{0};
std::atomic<uint64_t> g_apiCallDropped{0};
uint64_t nextHostCallAddr = 0x7fff00000000ull;

// Guest callback registry: host call handle -> guest function address.
struct GuestCallbackEntry {
    uint64_t handle;
    uint64_t guestAddr;
};
std::vector<GuestCallbackEntry> g_guestCallbacks;
uint64_t nextGuestCallbackHandle = 0x8000000000000000ull;
thread_local const X64GuestMemory* g_activeGuestMemory = nullptr;
thread_local rottr_cpu* g_activeGuestCpu = nullptr;
thread_local uint64_t g_hostCallRedirect = 0;

struct GuestMemoryScope {
    GuestMemoryScope(const X64GuestMemory& memory, rottr_cpu& cpu)
        : previousMemory(g_activeGuestMemory), previousCpu(g_activeGuestCpu) {
        g_activeGuestMemory = &memory;
        g_activeGuestCpu = &cpu;
        // K3.3: this thread may now execute guest code, so it must reach safe
        // points; register it for stop-the-world.
        registerGuestThreadSafepoint();
    }
    ~GuestMemoryScope() {
        unregisterGuestThreadSafepoint();
        g_activeGuestMemory = previousMemory;
        g_activeGuestCpu = previousCpu;
    }
    const X64GuestMemory* previousMemory;
    rottr_cpu* previousCpu;
};

bool sameModuleName(const std::string& left, const std::string& right) {
    if (left.size() != right.size()) return false;
    for (std::size_t i = 0; i < left.size(); ++i) {
        const unsigned char a = static_cast<unsigned char>(left[i]);
        const unsigned char b = static_cast<unsigned char>(right[i]);
        if (std::tolower(a) != std::tolower(b)) return false;
    }
    return true;
}

HostCallEntry* findHostCallEntry(uint64_t guestAddr) {
    std::lock_guard<std::mutex> lock(hostModulesMutex());
    for (const auto& entry : g_hostCallProcs) {
        if (entry->guestAddr == guestAddr) return entry.get();
    }
    return nullptr;
}

uint64_t currentThreadId() {
#if defined(__linux__) && defined(SYS_gettid)
    return static_cast<uint64_t>(syscall(SYS_gettid));
#else
    return static_cast<uint64_t>(
            std::hash<std::thread::id>{}(std::this_thread::get_id()));
#endif
}

void recordApiCall(const HostCallEntry& entry,
                   const std::array<uint64_t, 8>& arguments,
                   uint64_t result, uint32_t lastErrorBefore,
                   uint32_t lastErrorAfter) {
    const uint64_t ticket =
            g_apiCallWriteIndex.fetch_add(1, std::memory_order_relaxed);
    ApiCallSlot& slot = g_apiCallRing[ticket % kApiCallRingSize];
    uint64_t current = slot.sequence.load(std::memory_order_acquire);
    if ((current & 1U) != 0 ||
        (current != 0 && current / 2U > ticket)) {
        g_apiCallDropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const uint64_t writing = ticket * 2U + 1U;
    if (!slot.sequence.compare_exchange_strong(
                current, writing, std::memory_order_acq_rel,
                std::memory_order_relaxed)) {
        g_apiCallDropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    slot.symbolId.store(entry.symbolId, std::memory_order_relaxed);
    for (size_t i = 0; i < arguments.size(); ++i)
        slot.arguments[i].store(arguments[i], std::memory_order_relaxed);
    slot.result.store(result, std::memory_order_relaxed);
    slot.threadId.store(currentThreadId(), std::memory_order_relaxed);
    slot.lastErrorBefore.store(lastErrorBefore, std::memory_order_relaxed);
    slot.lastErrorAfter.store(lastErrorAfter, std::memory_order_relaxed);
    slot.sequence.store(ticket * 2U + 2U, std::memory_order_release);
}

uint32_t guestLastErrorValue() {
    return currentHostLastError();
}

bool writeSignalBytes(int fd, const char* data, size_t size) {
    size_t written = 0;
    while (written < size) {
        const ssize_t count = write(fd, data + written, size - written);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        written += static_cast<size_t>(count);
    }
    return true;
}

void writeSignalText(int fd, const char* text) {
    size_t length = 0;
    while (text[length] != '\0') ++length;
    writeSignalBytes(fd, text, length);
}

void writeSignalJsonString(int fd, const char* text, size_t maximum) {
    writeSignalText(fd, "\"");
    for (size_t i = 0; i < maximum && text[i] != '\0'; ++i) {
        if (text[i] == '"' || text[i] == '\\') {
            writeSignalText(fd, "\\");
            writeSignalBytes(fd, text + i, 1);
        } else if (text[i] == '\n') {
            writeSignalText(fd, "\\n");
        } else if (text[i] == '\r') {
            writeSignalText(fd, "\\r");
        } else if (static_cast<unsigned char>(text[i]) >= 0x20U) {
            writeSignalBytes(fd, text + i, 1);
        }
    }
    writeSignalText(fd, "\"");
}

void writeSignalHex(int fd, uint64_t value) {
    static constexpr char digits[] = "0123456789abcdef";
    char buffer[18] = {'"', '0', 'x'};
    for (int i = 0; i < 16; ++i) {
        const unsigned shift = static_cast<unsigned>((15 - i) * 4);
        buffer[3 + i] = digits[(value >> shift) & 0xfU];
    }
    buffer[17] = '"';
    writeSignalBytes(fd, buffer, sizeof(buffer));
}

void writeSignalNumber(int fd, uint64_t value) {
    char digits[24];
    size_t count = 0;
    do {
        digits[count++] = static_cast<char>('0' + value % 10U);
        value /= 10U;
    } while (value != 0 && count < sizeof(digits));
    while (count != 0)
        writeSignalBytes(fd, &digits[--count], 1);
}

}  // namespace

std::mutex& hostModulesMutex() {
    static std::mutex m;
    return m;
}

std::vector<HostModule>& hostModules() {
    static std::vector<HostModule> mods;
    return mods;
}

void registerHostModule(HostModule module) {
    std::lock_guard<std::mutex> lock(hostModulesMutex());
    auto& mods = hostModules();
    // Reject duplicate (DLL, name) entries: first registration wins.
    auto it = module.exportsByName.begin();
    while (it != module.exportsByName.end()) {
        bool duplicate = false;
        for (const HostModule& existing : mods) {
            if (!sameModuleName(existing.name, module.name)) continue;
            if (existing.exportsByName.find(it->first) != existing.exportsByName.end()) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) {
            fprintf(stderr, "ROTTR: duplicate export %s!%s skipped (first registration wins)\n",
                    module.name.c_str(), it->first.c_str());
            it = module.exportsByName.erase(it);
        } else {
            ++it;
        }
    }
    auto oit = module.exportsByOrdinal.begin();
    while (oit != module.exportsByOrdinal.end()) {
        bool duplicate = false;
        for (const HostModule& existing : mods) {
            if (!sameModuleName(existing.name, module.name)) continue;
            if (existing.exportsByOrdinal.find(oit->first) != existing.exportsByOrdinal.end()) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) {
            fprintf(stderr, "ROTTR: duplicate export %s!#%u skipped (first registration wins)\n",
                    module.name.c_str(), oit->first);
            oit = module.exportsByOrdinal.erase(oit);
        } else {
            ++oit;
        }
    }
    hostModules().push_back(std::move(module));
}

uint64_t resolveHostExport(const std::string& module, const std::string& name,
                           uint16_t ordinal, bool byOrdinal) {
    std::lock_guard<std::mutex> lock(hostModulesMutex());
    const auto findExport = [&](const std::string& moduleName) -> uint64_t {
        for (const HostModule& mod : hostModules()) {
            if (!sameModuleName(mod.name, moduleName)) continue;
            if (byOrdinal) {
                auto it = mod.exportsByOrdinal.find(ordinal);
                if (it != mod.exportsByOrdinal.end()) return it->second;
            } else if (!name.empty()) {
                auto it = mod.exportsByName.find(name);
                if (it != mod.exportsByName.end()) return it->second;
            }
        }
        return 0;
    };
    if (const uint64_t direct = findExport(module)) return direct;
    if (sameModuleName(module, "kernelbase.dll"))
        return findExport("kernel32.dll");
    if (sameModuleName(module, "ole32.dll"))
        return findExport("combase.dll");
    return 0;
}

bool isHostModuleRegistered(const std::string& module) {
    std::lock_guard<std::mutex> lock(hostModulesMutex());
    const auto contains = [&](const std::string& moduleName) {
        for (const HostModule& mod : hostModules())
            if (sameModuleName(mod.name, moduleName)) return true;
        return false;
    };
    if (contains(module)) return true;
    if (sameModuleName(module, "kernelbase.dll")) return contains("kernel32.dll");
    if (sameModuleName(module, "ole32.dll")) return contains("combase.dll");
    return false;
}

void ensureHostModulesRegistered() {
    std::call_once(g_hostModulesOnce, [] { registerHostModules(); });
}

uint64_t addHostCallProc(HostProc proc, const std::string& module,
                         const std::string& function) {
    std::lock_guard<std::mutex> lock(hostModulesMutex());
    uint64_t guestAddr = nextHostCallAddr;
    nextHostCallAddr += 0x1000;
    auto entry = std::make_unique<HostCallEntry>();
    entry->guestAddr = guestAddr;
    entry->proc = proc;
    entry->module = module;
    entry->function = function;
    entry->symbolId = static_cast<uint32_t>(g_hostCallProcs.size());
    if (entry->symbolId < kMaxTraceSymbols) {
        TraceSymbol& symbol = g_traceSymbols[entry->symbolId];
        const size_t moduleLength =
                std::min(module.size(), kTraceModuleNameSize - 1U);
        const size_t functionLength =
                std::min(function.size(), kTraceFunctionNameSize - 1U);
        std::memcpy(symbol.module, module.data(), moduleLength);
        std::memcpy(symbol.function, function.data(), functionLength);
        g_traceSymbolCount.store(entry->symbolId + 1U,
                                 std::memory_order_release);
    }
    g_hostCallProcs.push_back(std::move(entry));
    return guestAddr;
}

uint64_t addHostComCallProc(HostComProc proc, const std::string& module,
                            const std::string& function) {
    if (proc == nullptr) return 0;
    std::lock_guard<std::mutex> lock(hostModulesMutex());
    const uint64_t guestAddr = nextHostCallAddr;
    nextHostCallAddr += 0x1000;
    auto entry = std::make_unique<HostCallEntry>();
    entry->guestAddr = guestAddr;
    entry->comProc = proc;
    entry->module = module;
    entry->function = function;
    entry->symbolId = static_cast<uint32_t>(g_hostCallProcs.size());
    if (entry->symbolId < kMaxTraceSymbols) {
        TraceSymbol& symbol = g_traceSymbols[entry->symbolId];
        const size_t moduleLength =
                std::min(module.size(), kTraceModuleNameSize - 1U);
        const size_t functionLength =
                std::min(function.size(), kTraceFunctionNameSize - 1U);
        std::memcpy(symbol.module, module.data(), moduleLength);
        std::memcpy(symbol.function, function.data(), functionLength);
        g_traceSymbolCount.store(entry->symbolId + 1U,
                                 std::memory_order_release);
    }
    g_hostCallProcs.push_back(std::move(entry));
    return guestAddr;
}

HostProc resolveHostCallProc(uint64_t guestAddr) {
    HostCallEntry* entry = findHostCallEntry(guestAddr);
    return entry == nullptr ? nullptr : entry->proc;
}

std::vector<ApiCallRecord> recentApiCalls(size_t maximum) {
    maximum = std::min(maximum, kApiCallRingSize);
    const uint64_t end = g_apiCallWriteIndex.load(std::memory_order_acquire);
    const uint64_t start = end > maximum ? end - maximum : 0;
    std::vector<ApiCallRecord> records;
    records.reserve(static_cast<size_t>(end - start));
    for (uint64_t ticket = start; ticket < end; ++ticket) {
        const uint64_t expected = ticket * 2U + 2U;
        const ApiCallSlot& slot = g_apiCallRing[ticket % kApiCallRingSize];
        if (slot.sequence.load(std::memory_order_acquire) != expected) continue;
        const uint32_t symbolId = slot.symbolId.load(std::memory_order_relaxed);
        ApiCallRecord record;
        record.sequence = ticket + 1U;
        record.threadId = slot.threadId.load(std::memory_order_relaxed);
        record.lastErrorBefore =
                slot.lastErrorBefore.load(std::memory_order_relaxed);
        record.lastErrorAfter =
                slot.lastErrorAfter.load(std::memory_order_relaxed);
        for (size_t i = 0; i < record.arguments.size(); ++i)
            record.arguments[i] =
                    slot.arguments[i].load(std::memory_order_relaxed);
        record.result = slot.result.load(std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> lock(hostModulesMutex());
            if (symbolId >= g_hostCallProcs.size()) continue;
            record.module = g_hostCallProcs[symbolId]->module;
            record.function = g_hostCallProcs[symbolId]->function;
        }
        if (slot.sequence.load(std::memory_order_acquire) == expected)
            records.push_back(std::move(record));
    }
    return records;
}

std::vector<ApiImportCount> topApiImports(size_t maximum) {
    std::vector<ApiImportCount> counts;
    {
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        counts.reserve(g_hostCallProcs.size());
        for (const auto& entry : g_hostCallProcs) {
            const uint64_t calls = entry->calls.load(std::memory_order_relaxed);
            if (calls != 0)
                counts.push_back({entry->module, entry->function, calls});
        }
    }
    std::sort(counts.begin(), counts.end(),
              [](const ApiImportCount& left, const ApiImportCount& right) {
                  if (left.calls != right.calls) return left.calls > right.calls;
                  if (left.module != right.module) return left.module < right.module;
                  return left.function < right.function;
              });
    if (counts.size() > maximum) counts.resize(maximum);
    return counts;
}

uint64_t droppedApiCallCount() {
    return g_apiCallDropped.load(std::memory_order_relaxed);
}

void resetApiCallRing() {
    // Clear the sequence words too: readers validate a slot by comparing its
    // sequence with the ticket they expect, so stale slots would otherwise
    // reappear as calls from the previous launch.
    for (ApiCallSlot& slot : g_apiCallRing)
        slot.sequence.store(0, std::memory_order_release);
    g_apiCallWriteIndex.store(0, std::memory_order_release);
    g_apiCallDropped.store(0, std::memory_order_relaxed);
}

void writeApiTraceSignalSafe(int fd) {
    struct SignalCall {
        uint64_t sequence = 0;
        uint64_t threadId = 0;
        uint32_t symbolId = 0;
        std::array<uint64_t, 8> arguments{};
        uint64_t result = 0;
    };
    std::array<SignalCall, 64> calls{};
    size_t callCount = 0;
    const uint64_t end = g_apiCallWriteIndex.load(std::memory_order_acquire);
    const uint64_t start = end > calls.size() ? end - calls.size() : 0;
    const uint32_t symbolCount =
            g_traceSymbolCount.load(std::memory_order_acquire);
    for (uint64_t ticket = start; ticket < end; ++ticket) {
        const uint64_t expected = ticket * 2U + 2U;
        const ApiCallSlot& slot = g_apiCallRing[ticket % kApiCallRingSize];
        if (slot.sequence.load(std::memory_order_acquire) != expected) continue;
        SignalCall call;
        call.symbolId = slot.symbolId.load(std::memory_order_relaxed);
        if (call.symbolId >= symbolCount || call.symbolId >= kMaxTraceSymbols)
            continue;
        call.sequence = ticket + 1U;
        call.threadId = slot.threadId.load(std::memory_order_relaxed);
        for (size_t i = 0; i < call.arguments.size(); ++i)
            call.arguments[i] =
                    slot.arguments[i].load(std::memory_order_relaxed);
        call.result = slot.result.load(std::memory_order_relaxed);
        if (slot.sequence.load(std::memory_order_acquire) == expected)
            calls[callCount++] = call;
    }

    writeSignalText(fd, "\"recent_api_calls\":[");
    for (size_t i = 0; i < callCount; ++i) {
        if (i != 0) writeSignalText(fd, ",");
        const SignalCall& call = calls[i];
        const TraceSymbol& symbol = g_traceSymbols[call.symbolId];
        writeSignalText(fd, "{\"sequence\":");
        writeSignalNumber(fd, call.sequence);
        writeSignalText(fd, ",\"thread_id\":");
        writeSignalNumber(fd, call.threadId);
        writeSignalText(fd, ",\"module\":");
        writeSignalJsonString(fd, symbol.module, sizeof(symbol.module));
        writeSignalText(fd, ",\"function\":");
        writeSignalJsonString(fd, symbol.function, sizeof(symbol.function));
        writeSignalText(fd, ",\"arguments\":[");
        for (size_t argument = 0; argument < call.arguments.size(); ++argument) {
            if (argument != 0) writeSignalText(fd, ",");
            writeSignalHex(fd, call.arguments[argument]);
        }
        writeSignalText(fd, "],\"return\":");
        writeSignalHex(fd, call.result);
        writeSignalText(fd, "}");
    }
    writeSignalText(fd, "],\"top_imports\":[");

    struct TopImport {
        uint32_t symbolId = 0;
        uint64_t calls = 0;
    };
    std::array<TopImport, 50> top{};
    size_t topCount = 0;
    for (uint32_t symbolId = 0; symbolId < symbolCount; ++symbolId) {
        const uint64_t callCount =
                g_traceCallCounts[symbolId].load(std::memory_order_relaxed);
        if (callCount == 0) continue;
        size_t position = 0;
        while (position < topCount &&
               (top[position].calls > callCount ||
                (top[position].calls == callCount &&
                 top[position].symbolId < symbolId)))
            ++position;
        if (position >= top.size()) continue;
        if (topCount < top.size()) ++topCount;
        for (size_t move = topCount - 1; move > position; --move)
            top[move] = top[move - 1];
        top[position] = {symbolId, callCount};
    }
    for (size_t i = 0; i < topCount; ++i) {
        if (i != 0) writeSignalText(fd, ",");
        const TraceSymbol& symbol = g_traceSymbols[top[i].symbolId];
        writeSignalText(fd, "{\"module\":");
        writeSignalJsonString(fd, symbol.module, sizeof(symbol.module));
        writeSignalText(fd, ",\"function\":");
        writeSignalJsonString(fd, symbol.function, sizeof(symbol.function));
        writeSignalText(fd, ",\"calls\":");
        writeSignalNumber(fd, top[i].calls);
        writeSignalText(fd, "}");
    }
    writeSignalText(fd, "],\"api_calls_dropped\":");
    writeSignalNumber(fd, g_apiCallDropped.load(std::memory_order_relaxed));
}

bool callHostProc(uint64_t guestProcAddr, rottr_cpu& cpu,
                  const X64GuestMemory& memory, uint64_t& result) {
    HostCallEntry* entry = findHostCallEntry(guestProcAddr);
    if (entry == nullptr || (entry->proc == nullptr && entry->comProc == nullptr))
        return false;

    // Windows x64 args: RCX, RDX, R8, R9, then stack.
    uint64_t arg1 = cpu.gpr[1];  // RCX
    uint64_t arg2 = cpu.gpr[2];  // RDX
    uint64_t arg3 = cpu.gpr[8];  // R8
    uint64_t arg4 = cpu.gpr[9];  // R9

    uint64_t stackArgs[kHostCallStackSlots] = {};
    uint64_t rsp = cpu.gpr[4];
    constexpr uint64_t kFirstStackArgumentOffset = 0x28;
    if (memory.data == nullptr || rsp < memory.base ||
        rsp - memory.base > memory.size)
        return false;
    const uint64_t stackOffset = rsp - memory.base;
    for (int i = 0; i < kHostCallStackSlots; ++i) {
        const uint64_t offset = kFirstStackArgumentOffset +
                                static_cast<uint64_t>(i) * sizeof(uint64_t);
        if (offset > memory.size - stackOffset ||
            sizeof(uint64_t) > memory.size - stackOffset - offset)
            break;
        std::memcpy(&stackArgs[i],
                    memory.data + static_cast<size_t>(stackOffset + offset),
                    sizeof(stackArgs[i]));
    }

    GuestMemoryScope memoryScope(memory, cpu);
    const uint32_t lastErrorBefore = guestLastErrorValue();
    entry->calls.fetch_add(1, std::memory_order_relaxed);
    if (entry->symbolId < kMaxTraceSymbols)
        g_traceCallCounts[entry->symbolId].fetch_add(
                1, std::memory_order_relaxed);
    if (entry->comProc != nullptr) {
        uint64_t xmmArgs[4] = {};
        for (size_t i = 0; i < 4; ++i)
            std::memcpy(&xmmArgs[i], cpu.xmm[i], sizeof(xmmArgs[i]));
        result = entry->comProc(
            arg1, arg2, arg3, arg4,
            stackArgs[0], stackArgs[1], stackArgs[2], stackArgs[3],
            stackArgs[4], stackArgs[5], stackArgs[6], stackArgs[7],
            stackArgs[8], stackArgs[9], stackArgs[10], stackArgs[11],
            xmmArgs[0], xmmArgs[1], xmmArgs[2], xmmArgs[3]);
    } else {
        result = entry->proc(arg1, arg2, arg3, arg4,
                             stackArgs[0], stackArgs[1],
                             stackArgs[2], stackArgs[3]);
    }
    recordApiCall(*entry,
                  {arg1, arg2, arg3, arg4, stackArgs[0], stackArgs[1],
                   stackArgs[2], stackArgs[3]},
                  result, lastErrorBefore, guestLastErrorValue());
    return true;
}

rottr_cpu* activeGuestCpu() {
    return g_activeGuestCpu;
}

void setHostCallRedirect(uint64_t rip) {
    g_hostCallRedirect = rip;
}

uint64_t takeHostCallRedirect() {
    const uint64_t redirect = g_hostCallRedirect;
    g_hostCallRedirect = 0;
    return redirect;
}

const X64GuestMemory* activeGuestMemory() {
    return g_activeGuestMemory;
}

bool copyGuestString(uint64_t address, std::string& value,
                     size_t maximumLength) {
    value.clear();
    const X64GuestMemory* memory = g_activeGuestMemory;
    if (memory == nullptr || memory->data == nullptr ||
        address < memory->base || maximumLength == 0)
        return false;
    const uint64_t offset = address - memory->base;
    if (offset > memory->size) return false;
    const size_t available = memory->size - static_cast<size_t>(offset);
    const size_t lengthLimit = std::min(maximumLength, available);
    for (size_t i = 0; i < lengthLimit; ++i) {
        const char ch = static_cast<char>(
                memory->data[static_cast<size_t>(offset) + i]);
        if (ch == '\0') return true;
        value.push_back(ch);
    }
    value.clear();
    return false;
}

bool copyGuestWideString(uint64_t address, std::string& value,
                         size_t maximumLength) {
    value.clear();
    const X64GuestMemory* memory = g_activeGuestMemory;
    if (memory == nullptr || memory->data == nullptr ||
        address < memory->base || maximumLength == 0)
        return false;
    const uint64_t offset = address - memory->base;
    if (offset > memory->size) return false;
    const size_t available = memory->size - static_cast<size_t>(offset);
    const size_t codeUnitLimit =
            std::min(maximumLength, available / sizeof(uint16_t));
    auto appendUtf8 = [&value](uint32_t codePoint) {
        if (codePoint <= 0x7fU) {
            value.push_back(static_cast<char>(codePoint));
        } else if (codePoint <= 0x7ffU) {
            value.push_back(static_cast<char>(0xc0U | (codePoint >> 6U)));
            value.push_back(static_cast<char>(0x80U | (codePoint & 0x3fU)));
        } else if (codePoint <= 0xffffU) {
            value.push_back(static_cast<char>(0xe0U | (codePoint >> 12U)));
            value.push_back(static_cast<char>(0x80U | ((codePoint >> 6U) & 0x3fU)));
            value.push_back(static_cast<char>(0x80U | (codePoint & 0x3fU)));
        } else {
            value.push_back(static_cast<char>(0xf0U | (codePoint >> 18U)));
            value.push_back(static_cast<char>(0x80U | ((codePoint >> 12U) & 0x3fU)));
            value.push_back(static_cast<char>(0x80U | ((codePoint >> 6U) & 0x3fU)));
            value.push_back(static_cast<char>(0x80U | (codePoint & 0x3fU)));
        }
    };

    for (size_t i = 0; i < codeUnitLimit; ++i) {
        uint16_t first = 0;
        std::memcpy(&first,
                    memory->data + static_cast<size_t>(offset) + i * sizeof(first),
                    sizeof(first));
        if (first == 0) return true;
        uint32_t codePoint = first;
        if (first >= 0xd800U && first <= 0xdbffU) {
            if (i + 1U >= codeUnitLimit) {
                value.clear();
                return false;
            }
            uint16_t second = 0;
            std::memcpy(&second,
                        memory->data + static_cast<size_t>(offset) +
                                (i + 1U) * sizeof(second),
                        sizeof(second));
            if (second < 0xdc00U || second > 0xdfffU) {
                value.clear();
                return false;
            }
            codePoint = 0x10000U +
                        ((static_cast<uint32_t>(first) - 0xd800U) << 10U) +
                        (static_cast<uint32_t>(second) - 0xdc00U);
            ++i;
        } else if (first >= 0xdc00U && first <= 0xdfffU) {
            value.clear();
            return false;
        }
        appendUtf8(codePoint);
    }
    value.clear();
    return false;
}

uint64_t registerGuestCallback(uint64_t guestAddr) {
    std::lock_guard<std::mutex> lock(hostModulesMutex());
    uint64_t handle = nextGuestCallbackHandle;
    nextGuestCallbackHandle += 0x1000;
    g_guestCallbacks.push_back({handle, guestAddr});
    return handle;
}

uint64_t resolveGuestCallback(uint64_t handle) {
    std::lock_guard<std::mutex> lock(hostModulesMutex());
    for (const GuestCallbackEntry& entry : g_guestCallbacks) {
        if (entry.handle == handle) return entry.guestAddr;
    }
    return 0;
}

bool callGuestProcArgs(uint64_t guestAddr, rottr_cpu& cpu,
                       const X64GuestMemory& memory, const uint64_t* args,
                       size_t argCount, uint64_t& outResult) {
    if (!guestAddr || args == nullptr || argCount == 0) return false;

    const rottr_cpu savedCpu = cpu;
    const uint64_t originalRsp = cpu.gpr[4];
    const size_t stackCount = argCount > 4 ? argCount - 4 : 0;
    const uint64_t reserve = 0x28U + static_cast<uint64_t>(stackCount) * 8U;
    if (!memory.writable || memory.data == nullptr ||
        originalRsp < memory.base ||
        originalRsp - memory.base > memory.size ||
        originalRsp - memory.base < reserve)
        return false;
    const uint64_t entryOffset = originalRsp - memory.base - reserve;
    if (memory.size - entryOffset < reserve) return false;

    // Set up Windows x64 calling convention args: RCX, RDX, R8, R9, then the
    // caller's shadow space and the remaining arguments on the guest stack.
    if (argCount > 0) cpu.gpr[1] = args[0];  // RCX
    if (argCount > 1) cpu.gpr[2] = args[1];  // RDX
    if (argCount > 2) cpu.gpr[8] = args[2];  // R8
    if (argCount > 3) cpu.gpr[9] = args[3];  // R9
    for (size_t i = 0; i < stackCount; ++i) {
        std::memcpy(memory.data + entryOffset + 0x28U + i * 8U,
                    &args[4 + i], sizeof(uint64_t));
    }

    // Reserve the 32-byte Windows home area and place the return sentinel.
    cpu.gpr[4] = originalRsp - reserve;
    std::memcpy(memory.data + entryOffset,
                &kGuestReturnSentinel, 8);

    // Set guest RIP to the callback entry and run until it returns to the
    // sentinel (or faults/halts).
    cpu.rip = guestAddr;
    constexpr uint64_t kBudgetPerRun = 4096;
    constexpr uint64_t kMaxCallbackInstructions = 1'000'000;
    uint64_t instructionsExecuted = 0;
    while (instructionsExecuted < kMaxCallbackInstructions) {
        const uint64_t budget = std::min(
            kBudgetPerRun, kMaxCallbackInstructions - instructionsExecuted);
        auto result = runX64Backend(cpu, memory, budget);
        instructionsExecuted += result.instructionsExecuted;
        if (result.reason == rottr::X64StopReason::Halted ||
            (result.reason == rottr::X64StopReason::Returned &&
             cpu.rip == kGuestReturnSentinel)) {
            outResult = cpu.gpr[0];
            cpu = savedCpu;
            return true;
        }
        if (result.reason == rottr::X64StopReason::InvalidMemory) {
            // RET to sentinel: RET jumped RIP to the sentinel address, then
            // the next instruction fetch faulted. RSP was already popped by
            // RET; capture RAX.
            if (cpu.rip == kGuestReturnSentinel) {
                outResult = cpu.gpr[0];
                cpu = savedCpu;
                return true;
            }
            return false;
        }
        if (result.reason == rottr::X64StopReason::UnsupportedInstruction) {
            return false;
        }
        if (result.reason != rottr::X64StopReason::InstructionBudgetExceeded ||
            result.instructionsExecuted == 0) {
            return false;
        }
    }
    return false;
}

bool callGuestProc(uint64_t handle, rottr_cpu& cpu,
                   const X64GuestMemory& memory,
                   uint64_t rcx, uint64_t rdx, uint64_t r8, uint64_t r9,
                   uint64_t& outResult) {
    const uint64_t guestAddr = resolveGuestCallback(handle);
    if (!guestAddr) return false;
    const uint64_t args[4] = {rcx, rdx, r8, r9};
    return callGuestProcArgs(guestAddr, cpu, memory, args, 4, outResult);
}

}  // namespace rottr
