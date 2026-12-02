// S20: GetThreadContext / SetThreadContext against a parked guest thread.
// A running thread may only be inspected after SuspendThread parks it at a
// safe point; the test reads the loop's registers, writes a value back, redirects
// Rip and checks the thread really resumes from the changed state.
#include "rottr/guest_mem.h"
#include "rottr/win32_host.h"
#include "rottr/x64_runtime.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>

namespace {
bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

// winnt.h CONTEXT (x64) offsets used by the test.
constexpr uint64_t kContextFlags = 0x30;
constexpr uint64_t kContextRax = 0x78;
constexpr uint64_t kContextRsp = 0x98;
constexpr uint64_t kContextRip = 0xf8;
constexpr uint32_t kContextFull = 0x0010000bU;

uint64_t allocPage(uint64_t size) {
    return reinterpret_cast<uint64_t>(rottr_VirtualAlloc(
            nullptr, size, ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
            ROTTR_PAGE_READWRITE));
}

template <typename T>
T readAt(uint64_t address) {
    T value{};
    std::memcpy(&value, reinterpret_cast<void*>(address), sizeof(T));
    return value;
}

template <typename T>
void writeAt(uint64_t address, T value) {
    std::memcpy(reinterpret_cast<void*>(address), &value, sizeof(T));
}
}

extern "C" {
namespace rottr {
uint64_t host_CreateThread(uint64_t sa, uint64_t stackSize, uint64_t start,
                           uint64_t param, uint64_t flags, uint64_t, uint64_t,
                           uint64_t);
uint64_t host_SuspendThread(uint64_t handle, uint64_t, uint64_t, uint64_t,
                            uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_ResumeThread(uint64_t handle, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_WaitForSingleObject(uint64_t handle, uint64_t timeout,
                                  uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t);
uint64_t host_GetExitCodeThread(uint64_t handle, uint64_t exitCodePtr,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t);
uint64_t host_CloseHandle(uint64_t handle, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_GetThreadContext(uint64_t handle, uint64_t contextPtr, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t);
uint64_t host_SetThreadContext(uint64_t handle, uint64_t contextPtr, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t);
uint64_t host_GetLastError(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t);
}  // namespace rottr
}

int main() {
    const uint64_t code = allocPage(0x1000);
    const uint64_t context = allocPage(0x1000);
    if (!expect(code != 0 && context != 0, "guest pages must allocate"))
        return 1;

    // loop: inc rax; jmp loop
    const uint8_t loopCode[] = {0x48, 0xff, 0xc0, 0xeb, 0xfb};
    std::memcpy(reinterpret_cast<void*>(code), loopCode, sizeof(loopCode));
    // mov eax, 7; ret  -> runs when Rip is redirected here.
    const uint8_t returnCode[] = {0xb8, 0x07, 0x00, 0x00, 0x00, 0xc3};
    std::memcpy(reinterpret_cast<void*>(code + 0x100), returnCode,
                sizeof(returnCode));

    const uint64_t handle =
            rottr::host_CreateThread(0, 0, code, 0, 0, 0, 0, 0);
    if (!expect(handle != 0 && handle != static_cast<uint64_t>(-1),
                "CreateThread must start the loop thread"))
        return 1;

    // Let the loop run, then park it at a safe point.
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (!expect(rottr::host_SuspendThread(handle, 0, 0, 0, 0, 0, 0, 0) !=
                        static_cast<uint64_t>(-1),
                "SuspendThread must park the guest thread"))
        return 1;

    writeAt<uint32_t>(context + kContextFlags, kContextFull);
    if (!expect(rottr::host_GetThreadContext(handle, context, 0, 0, 0, 0, 0, 0) ==
                        1,
                "GetThreadContext must read a parked thread"))
        return 1;
    const uint64_t firstRip = readAt<uint64_t>(context + kContextRip);
    const uint64_t firstRax = readAt<uint64_t>(context + kContextRax);
    if (!expect(firstRip >= code && firstRip <= code + sizeof(loopCode),
                "the context Rip must be inside the loop"))
        return 1;
    if (!expect(firstRax > 0, "the loop must have incremented Rax"))
        return 1;
    if (!expect(readAt<uint64_t>(context + kContextRsp) != 0,
                "the context must carry the guest stack pointer"))
        return 1;

    // Move the thread to the return stub with a known result.
    writeAt<uint64_t>(context + kContextRip, code + 0x100);
    writeAt<uint64_t>(context + kContextRax, 0);
    if (!expect(rottr::host_SetThreadContext(handle, context, 0, 0, 0, 0, 0, 0) ==
                        1,
                "SetThreadContext must write a parked thread"))
        return 1;
    writeAt<uint32_t>(context + kContextFlags, kContextFull);
    if (!expect(rottr::host_GetThreadContext(handle, context, 0, 0, 0, 0, 0, 0) ==
                        1 &&
                        readAt<uint64_t>(context + kContextRip) == code + 0x100,
                "GetThreadContext must see the Rip written by SetThreadContext"))
        return 1;

    if (!expect(rottr::host_ResumeThread(handle, 0, 0, 0, 0, 0, 0, 0) !=
                        static_cast<uint64_t>(-1),
                "ResumeThread must release the thread"))
        return 1;
    if (!expect(rottr::host_WaitForSingleObject(handle, 0xffffffff, 0, 0, 0, 0,
                                                0, 0) == 0,
                "the redirected thread must finish"))
        return 1;
    uint32_t exitCode = 0;
    if (!expect(rottr::host_GetExitCodeThread(
                        handle, reinterpret_cast<uint64_t>(&exitCode), 0, 0, 0,
                        0, 0, 0) != 0 &&
                        exitCode == 7,
                "the thread must run from the Rip SetThreadContext installed")) {
        std::fprintf(stderr, "  exit=%u\n", exitCode);
        return 1;
    }
    rottr::host_CloseHandle(handle, 0, 0, 0, 0, 0, 0, 0);

    // A handle that is not a guest thread must fail with a parameter error.
    writeAt<uint32_t>(context + kContextFlags, kContextFull);
    if (!expect(rottr::host_GetThreadContext(0x1234, context, 0, 0, 0, 0, 0, 0) ==
                        0 &&
                        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 87,
                "GetThreadContext must reject an unknown thread handle"))
        return 1;

    std::puts("OK");
    return 0;
}
