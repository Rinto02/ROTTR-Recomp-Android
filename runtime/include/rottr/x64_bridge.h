#pragma once

#include "rottr/guest.h"
#include "rottr/x64_runtime.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace rottr {

// A host-implemented Windows API function.
// Args follow Windows x64 convention: RCX, RDX, R8, R9, then stack.
// Returns value in RAX.
using HostProc = uint64_t (*)(uint64_t rcx, uint64_t rdx, uint64_t r8,
                              uint64_t r9, uint64_t a5, uint64_t a6,
                              uint64_t a7, uint64_t a8);

// Generated COM thunks preserve all 16 Win64 positional arguments (This plus
// 15 method arguments) and the four XMM registers used by the Win64 ABI.
using HostComProc = uint64_t (*)(
    uint64_t thisPtr, uint64_t r1, uint64_t r2, uint64_t r3,
    uint64_t r4, uint64_t r5, uint64_t r6, uint64_t r7,
    uint64_t r8, uint64_t r9, uint64_t r10, uint64_t r11,
    uint64_t r12, uint64_t r13, uint64_t r14, uint64_t r15,
    uint64_t xmm0, uint64_t xmm1, uint64_t xmm2, uint64_t xmm3);

// Return address the host pushes before entering guest code. RET to it means
// "returned to the host"; it is not a guest fault.
constexpr uint64_t kGuestReturnSentinel = 0xdeadbeefdeadbeefull;

struct HostModule {
    std::string name;
    std::unordered_map<std::string, uint64_t> exportsByName;
    std::unordered_map<uint16_t, uint64_t> exportsByOrdinal;
};

struct ApiCallRecord {
    uint64_t sequence = 0;
    uint64_t threadId = 0;
    std::string module;
    std::string function;
    std::array<uint64_t, 8> arguments{};
    uint64_t result = 0;
    uint32_t lastErrorBefore = 0;
    uint32_t lastErrorAfter = 0;
};

struct ApiImportCount {
    std::string module;
    std::string function;
    uint64_t calls = 0;
};

void registerHostModule(HostModule module);
uint64_t resolveHostExport(const std::string& module, const std::string& name,
                           uint16_t ordinal, bool byOrdinal);
bool isHostModuleRegistered(const std::string& module);

// Initialize host modules (Windows API implementations). Call once before
// resolving imports.
void registerHostModules();
void ensureHostModulesRegistered();

// Internal: access to host module registry (used by win32_host.cpp).
std::mutex& hostModulesMutex();
std::vector<HostModule>& hostModules();

// Reserve a guest call address for a host function and record the mapping.
// Returns the guest address that guest code should call.
uint64_t addHostCallProc(HostProc proc, const std::string& module = {},
                         const std::string& function = {});
uint64_t addHostComCallProc(HostComProc proc, const std::string& module = {},
                            const std::string& function = {});

// Look up a host function pointer by guest call address.
HostProc resolveHostCallProc(uint64_t guestAddr);
std::vector<ApiCallRecord> recentApiCalls(size_t maximum = 64);
std::vector<ApiImportCount> topApiImports(size_t maximum = 50);
uint64_t droppedApiCallCount();
// Clears the API call ring so a new guest launch does not report calls made by
// the previous one.
void resetApiCallRing();
void writeApiTraceSignalSafe(int fd);

// Call a host function from guest context. Reads stack args from guest memory.
// Returns the host function's return value (to be placed in guest RAX).
bool callHostProc(uint64_t guestProcAddr, rottr_cpu& cpu,
                  const X64GuestMemory& memory, uint64_t& result);
rottr_cpu* activeGuestCpu();
const X64GuestMemory* activeGuestMemory();

// A host function that continues execution somewhere other than its own return
// address (a fiber switch) sets this before returning. The executor jumps to
// that RIP and leaves RSP exactly as the host function left it, so the target
// fiber resumes on its own stack.
void setHostCallRedirect(uint64_t rip);
// Reads and clears the pending redirect. Returns 0 when there is none.
uint64_t takeHostCallRedirect();
// Copies a bounded, null-terminated string from the active guest call's memory.
bool copyGuestString(uint64_t address, std::string& value,
                     size_t maximumLength = 4096);
bool copyGuestWideString(uint64_t address, std::string& value,
                         size_t maximumLength = 4096);

// ---- Host-to-guest callbacks (step 30) ----
// A guest function that host code can call.
// Signature follows Windows x64 convention; host calls via the bridge.
using GuestProc = uint64_t (*)(uint64_t rcx, uint64_t rdx, uint64_t r8,
                               uint64_t r9);

// Register a guest function address so host code can call it through the bridge.
// Returns a host-side call handle (opaque cookie).
uint64_t registerGuestCallback(uint64_t guestAddr);

// Look up a guest function address by host call handle.
uint64_t resolveGuestCallback(uint64_t handle);

// Call a guest function from host context. On success, writes the return value
// and restores the saved CPU state. On failure, preserves the faulting guest
// CPU state so startup reports can identify the actual callback failure.
bool callGuestProc(uint64_t handle, rottr_cpu& cpu,
                   const X64GuestMemory& memory,
                   uint64_t rcx, uint64_t rdx, uint64_t r8, uint64_t r9,
                   uint64_t& outResult);

// Call the guest function at `guestAddr` with `argCount` Windows x64 integer
// arguments: args[0..3] go in RCX/RDX/R8/R9, args[4..] on the guest stack
// after the shadow space. Float arguments are not accepted (they would need
// XMM0-3 marshalling); callers that have them must reject the call instead.
// Used by the host-to-guest COM callback path (S34).
bool callGuestProcArgs(uint64_t guestAddr, rottr_cpu& cpu,
                       const X64GuestMemory& memory, const uint64_t* args,
                       size_t argCount, uint64_t& outResult);

// Process exit (step 31).
bool isExitRequested();
uint32_t getExitCode();
void resetExitRequest();
void setExitCode(uint32_t code);

constexpr int kHostCallStackSlots = 12;  // Win64 positions 5 through 16

}  // namespace rottr
