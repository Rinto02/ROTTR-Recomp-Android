#include "rottr/x64_bridge.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace rottr {

namespace {

struct HostCallEntry {
    uint64_t guestAddr;
    HostProc proc;
};
std::vector<HostCallEntry> g_hostCallProcs;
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

struct GuestMemoryScope {
    GuestMemoryScope(const X64GuestMemory& memory, rottr_cpu& cpu)
        : previousMemory(g_activeGuestMemory), previousCpu(g_activeGuestCpu) {
        g_activeGuestMemory = &memory;
        g_activeGuestCpu = &cpu;
    }
    ~GuestMemoryScope() {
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
    hostModules().push_back(std::move(module));
}

uint64_t resolveHostExport(const std::string& module, const std::string& name,
                           uint16_t ordinal, bool byOrdinal) {
    std::lock_guard<std::mutex> lock(hostModulesMutex());
    for (const HostModule& mod : hostModules()) {
        if (!sameModuleName(mod.name, module)) continue;
        if (byOrdinal) {
            auto it = mod.exportsByOrdinal.find(ordinal);
            if (it != mod.exportsByOrdinal.end()) return it->second;
        } else if (!name.empty()) {
            auto it = mod.exportsByName.find(name);
            if (it != mod.exportsByName.end()) return it->second;
        }
    }
    return 0;
}

uint64_t addHostCallProc(HostProc proc) {
    std::lock_guard<std::mutex> lock(hostModulesMutex());
    uint64_t guestAddr = nextHostCallAddr;
    nextHostCallAddr += 0x1000;
    g_hostCallProcs.push_back({guestAddr, proc});
    return guestAddr;
}

HostProc resolveHostCallProc(uint64_t guestAddr) {
    std::lock_guard<std::mutex> lock(hostModulesMutex());
    for (const HostCallEntry& entry : g_hostCallProcs) {
        if (entry.guestAddr == guestAddr) return entry.proc;
    }
    return nullptr;
}

bool callHostProc(uint64_t guestProcAddr, rottr_cpu& cpu,
                  const X64GuestMemory& memory, uint64_t& result) {
    HostProc proc = resolveHostCallProc(guestProcAddr);
    if (!proc) return false;

    // Windows x64 args: RCX, RDX, R8, R9, then stack.
    uint64_t arg1 = cpu.gpr[1];  // RCX
    uint64_t arg2 = cpu.gpr[2];  // RDX
    uint64_t arg3 = cpu.gpr[9];  // R8
    uint64_t arg4 = cpu.gpr[10]; // R9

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
    result = proc(arg1, arg2, arg3, arg4,
                  stackArgs[0], stackArgs[1],
                  stackArgs[2], stackArgs[3]);
    return true;
}

rottr_cpu* activeGuestCpu() {
    return g_activeGuestCpu;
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

bool callGuestProc(uint64_t handle, rottr_cpu& cpu,
                   const X64GuestMemory& memory,
                   uint64_t rcx, uint64_t rdx, uint64_t r8, uint64_t r9,
                   uint64_t& outResult) {
    uint64_t guestAddr = resolveGuestCallback(handle);
    if (!guestAddr) return false;

    const rottr_cpu savedCpu = cpu;
    const uint64_t originalRsp = cpu.gpr[4];
    if (!memory.writable || memory.data == nullptr ||
        originalRsp < memory.base ||
        originalRsp - memory.base > memory.size ||
        originalRsp - memory.base < 0x28U)
        return false;
    const uint64_t entryOffset = originalRsp - memory.base - 0x28U;
    if (memory.size - entryOffset < sizeof(uint64_t)) return false;

    // Set up Windows x64 calling convention args.
    cpu.gpr[1] = rcx;   // RCX
    cpu.gpr[2] = rdx;   // RDX
    cpu.gpr[9] = r8;    // R8
    cpu.gpr[10] = r9;   // R9

    // Reserve the 32-byte Windows home area and place the return sentinel.
    const uint64_t kReturnSentinel = 0xdeadbeefdeadbeefull;
    cpu.gpr[4] = originalRsp - 0x28U;
    std::memcpy(memory.data + entryOffset,
                &kReturnSentinel, 8);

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
        if (result.reason == rottr::X64StopReason::Halted) {
            outResult = cpu.gpr[0];
            cpu = savedCpu;
            return true;
        }
        if (result.reason == rottr::X64StopReason::InvalidMemory) {
            // RET to sentinel: RET jumped RIP to the sentinel address, then
            // the next instruction fetch faulted. RSP was already popped by
            // RET; capture RAX.
            if (cpu.rip == kReturnSentinel) {
                outResult = cpu.gpr[0];
                cpu = savedCpu;
                return true;
            }
            cpu = savedCpu;
            return false;
        }
        if (result.reason == rottr::X64StopReason::UnsupportedInstruction) {
            cpu = savedCpu;
            return false;
        }
        if (result.reason != rottr::X64StopReason::InstructionBudgetExceeded ||
            result.instructionsExecuted == 0) {
            cpu = savedCpu;
            return false;
        }
    }
    cpu = savedCpu;
    return false;
}

}  // namespace rottr
