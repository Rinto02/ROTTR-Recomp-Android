// Roadmap step 36: Implement threads, thread IDs and per-thread TLS.
// Pass: 32 threads keep separate values and exit cleanly.
#include "rottr/guest_mem.h"
#include "rottr/win32_host.h"
#include <cstring>
#include <cstdio>
#include <cstdint>
#include <pthread.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <vector>
#include <atomic>

extern "C" {
namespace rottr {
uint64_t host_CreateThread(uint64_t sa, uint64_t stackSize,
                           uint64_t startAddr, uint64_t param,
                           uint64_t flags, uint64_t threadIdPtr,
                           uint64_t, uint64_t);
uint64_t host_ExitThread(uint64_t exitCode, uint64_t, uint64_t, uint64_t,
                         uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_GetCurrentThreadId(uint64_t, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_GetCurrentProcessId(uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_WaitForSingleObject(uint64_t handle, uint64_t timeout,
                                  uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t);
uint64_t host_CloseHandle(uint64_t handle, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t);
uint64_t host_TlsAlloc(uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_TlsGetValue(uint64_t index, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_TlsSetValue(uint64_t index, uint64_t value, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_TlsFree(uint64_t index, uint64_t, uint64_t, uint64_t,
                      uint64_t, uint64_t, uint64_t, uint64_t);
}  // namespace rottr
}

namespace {
[[maybe_unused]] bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}
}  // namespace

// CreateThread runs guest x86-64 code, so the start routine is machine code.
// Shared guest data: uint32 counter at +0, one "seen" byte per thread at +4.
static uint8_t* buildThreadProc(uint64_t& entry) {
    auto* page = static_cast<uint8_t*>(rottr_VirtualAlloc(
            nullptr, 0x2000, ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
            ROTTR_PAGE_EXECUTE_READWRITE));
    if (page == nullptr) return nullptr;
    uint8_t* data = page + 0x1000;
    const uint64_t dataAddress = reinterpret_cast<uint64_t>(data);
    uint8_t code[] = {
        0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0,  // mov rax, data
        0xf0, 0xff, 0x00,                    // lock inc dword [rax]
        0xc6, 0x44, 0x08, 0x04, 0x01,        // mov byte [rax+rcx+4], 1
        0x31, 0xc0,                          // xor eax, eax
        0xc3,                                // ret
    };
    std::memcpy(code + 2, &dataAddress, sizeof(dataAddress));
    std::memcpy(page, code, sizeof(code));
    entry = reinterpret_cast<uint64_t>(page);
    return data;
}

int main() {
    const uint64_t tlsIndex =
            rottr::host_TlsAlloc(0, 0, 0, 0, 0, 0, 0, 0);
    if (!expect(tlsIndex != static_cast<uint64_t>(-1),
                "TlsAlloc must return a valid index"))
        return 1;
    if (!expect(rottr::host_TlsGetValue(tlsIndex, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                        rottr::host_TlsSetValue(tlsIndex, 0x12345678, 0, 0,
                                                0, 0, 0, 0) != 0 &&
                        rottr::host_TlsGetValue(tlsIndex, 0, 0, 0, 0, 0, 0,
                                                0) == 0x12345678,
                "TLS value must be set and read in the calling thread"))
        return 1;

    // ---- GetCurrentProcessId returns nonzero ----
    uint64_t pid = rottr::host_GetCurrentProcessId(0, 0, 0, 0, 0, 0, 0, 0);
    if (!expect(pid != 0, "GetCurrentProcessId must return nonzero"))
        return 1;

    // ---- GetCurrentThreadId returns nonzero for main thread ----
    uint64_t mainTid = rottr::host_GetCurrentThreadId(0, 0, 0, 0, 0, 0, 0, 0);
    if (!expect(mainTid != 0, "GetCurrentThreadId must return nonzero"))
        return 1;

    // ---- Create 32 threads, each tracks its own index ----
    uint64_t threadEntry = 0;
    uint8_t* shared = buildThreadProc(threadEntry);
    if (!expect(shared != nullptr, "guest thread code must allocate"))
        return 1;
    const int kThreads = 32;
    std::vector<uint64_t> handles(kThreads);
    for (int i = 0; i < kThreads; ++i) {
        uint64_t h = rottr::host_CreateThread(0, 0,
                                              threadEntry,
                                              static_cast<uint64_t>(i),
                                              0, 0, 0, 0);
        if (!expect(h != 0 && h != static_cast<uint64_t>(-1),
                    "CreateThread must succeed"))
            return 1;
        handles[i] = h;
    }

    // ---- Wait for all threads to finish ----
    for (int i = 0; i < kThreads; ++i) {
        uint64_t result = rottr::host_WaitForSingleObject(handles[i],
                                                          0xFFFFFFFF,
                                                          0, 0, 0, 0, 0, 0);
        if (!expect(result == 0, "WaitForSingleObject on thread must succeed"))
            return 1;
        rottr::host_CloseHandle(handles[i], 0, 0, 0, 0, 0, 0, 0);
    }

    // ---- Verify all threads ran ----
    uint32_t counter = 0;
    std::memcpy(&counter, shared, sizeof(counter));
    if (!expect(counter == static_cast<uint32_t>(kThreads),
                "all threads must have run")) {
        std::fprintf(stderr, "  counter=%d expected %d\n",
                     static_cast<int>(counter), kThreads);
        return 1;
    }

    for (int i = 0; i < kThreads; ++i) {
        if (!expect(shared[4 + i] == 1,
                    "each thread index must have been seen")) {
            std::fprintf(stderr, "  thread %d not seen\n", i);
            return 1;
        }
    }

    if (!expect(rottr::host_TlsFree(tlsIndex, 0, 0, 0, 0, 0, 0, 0) != 0,
                "TlsFree must release the TLS slot"))
        return 1;

    // ---- GetCurrentThreadId must report the kernel thread id ----
    const uint64_t reportedTid =
            rottr::host_GetCurrentThreadId(0, 0, 0, 0, 0, 0, 0, 0);
#if defined(__linux__) && defined(SYS_gettid)
    const uint64_t kernelTid = static_cast<uint64_t>(syscall(SYS_gettid));
    if (!expect(reportedTid == kernelTid,
                "GetCurrentThreadId must return the kernel thread id")) {
        std::fprintf(stderr, "  reported=%llu tid=%llu\n",
                     static_cast<unsigned long long>(reportedTid),
                     static_cast<unsigned long long>(kernelTid));
        return 1;
    }
    if (!expect(rottr::host_GetCurrentThreadId(0, 0, 0, 0, 0, 0, 0, 0) ==
                        reportedTid,
                "GetCurrentThreadId must be stable within one thread"))
        return 1;
    rottr::setGuestProcessEnvironment(0, 0);
    if (!expect(rottr::guestMainThreadId() == static_cast<uint32_t>(kernelTid),
                "the guest window thread must be the main guest thread"))
        return 1;
#endif

    std::printf("OK (%d threads, counter=%u)\n", kThreads, counter);
    return 0;
}
