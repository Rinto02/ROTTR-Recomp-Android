// S15: PEB and TEB fields the guest runtime and unwinder read.
// Covers the main thread, a second thread created by the guest, and the
// GS-relative reads guest code performs on its own TEB.
#include "rottr/guest_mem.h"
#include "rottr/win32_host.h"
#include "rottr/x64_exec.h"
#include "rottr/x64_runtime.h"

#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace {
bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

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

rottr::X64GuestMemory guestMemoryView() {
    rottr_guest_mem* mem = rottr_guest_default_mem();
    rottr::X64GuestMemory view;
    if (mem == nullptr) return view;
    view.base = reinterpret_cast<uint64_t>(rottr_guest_base(mem));
    view.data = static_cast<uint8_t*>(rottr_guest_base(mem));
    view.size = rottr_guest_size(mem);
    view.writable = true;
    view.executable = true;
    view.allocator = mem;
    return view;
}
}

extern "C" {
namespace rottr {
uint64_t host_CreateThread(uint64_t sa, uint64_t stackSize, uint64_t start,
                           uint64_t param, uint64_t flags, uint64_t, uint64_t,
                           uint64_t);
uint64_t host_WaitForSingleObject(uint64_t handle, uint64_t timeout,
                                  uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t);
uint64_t host_GetExitCodeThread(uint64_t handle, uint64_t exitCodePtr,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t);
uint64_t host_GetThreadId(uint64_t handle, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_CloseHandle(uint64_t handle, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t);
}  // namespace rottr
}

int main() {
    const uint64_t teb = allocPage(0x1000);
    const uint64_t peb = allocPage(0x1000);
    const uint64_t tls = allocPage(0x1000);
    const uint64_t code = allocPage(0x1000);
    if (!expect(teb != 0 && peb != 0 && tls != 0 && code != 0,
                "TEB, PEB, TLS and code pages must allocate"))
        return 1;

    // ---- TEB layout ----
    const uint64_t stackBase = 0x7000000;
    const uint64_t stackLimit = 0x6f00000;
    const uint32_t processId = 0x1234;
    const uint32_t threadId = 0x5678;
    if (!expect(rottr::initializeGuestTeb(teb, stackBase, stackLimit, tls, peb,
                                         processId, threadId),
                "initializeGuestTeb must write every field"))
        return 1;
    if (!expect(readAt<uint64_t>(teb + 0x00) == ~uint64_t{0},
                "TEB ExceptionList must be EXCEPTION_CHAIN_END"))
        return 1;
    if (!expect(readAt<uint64_t>(teb + 0x08) == stackBase &&
                        readAt<uint64_t>(teb + 0x10) == stackLimit,
                "TEB stack bounds must match the thread stack"))
        return 1;
    if (!expect(readAt<uint64_t>(teb + 0x30) == teb,
                "TEB Self must point at the TEB"))
        return 1;
    const uint64_t clientId = readAt<uint64_t>(teb + 0x40);
    if (!expect((clientId & 0xffffffffULL) == processId &&
                        (clientId >> 32) == threadId,
                "TEB ClientId must hold the process and thread ids"))
        return 1;
    if (!expect(readAt<uint64_t>(teb + 0x58) == tls &&
                        readAt<uint64_t>(teb + 0x60) == peb,
                "TEB TLS vector and PEB pointers must be published"))
        return 1;
    if (!expect(readAt<uint32_t>(teb + 0x68) == 0,
                "TEB LastErrorValue must start at zero"))
        return 1;

    // ---- PEB layout ----
    if (!expect(rottr::initializeGuestPebOsVersion(peb),
                "initializeGuestPebOsVersion must write every field"))
        return 1;
    const long online = sysconf(_SC_NPROCESSORS_ONLN);
    if (!expect(readAt<uint32_t>(peb + 0xB8) ==
                        static_cast<uint32_t>(online > 0 ? online : 1),
                "PEB NumberOfProcessors must report the online CPU count"))
        return 1;
    if (!expect(readAt<uint32_t>(peb + 0xBC) == 0,
                "PEB NtGlobalFlag must be clear"))
        return 1;
    if (!expect(readAt<uint32_t>(peb + 0x118) == 10 &&
                        readAt<uint32_t>(peb + 0x11C) == 0 &&
                        readAt<uint16_t>(peb + 0x120) == 19045 &&
                        readAt<uint32_t>(peb + 0x124) == 2,
                "PEB must report Windows 10.0.19045 with the NT platform"))
        return 1;
    // The earlier writer put these fields at 0xA4/0xA8/0xAC, inside
    // UnicodeCaseTableData, and at 0x68, which is ApiSetMap.
    if (!expect(readAt<uint32_t>(peb + 0xA4) == 0 &&
                        readAt<uint32_t>(peb + 0xA8) == 0 &&
                        readAt<uint32_t>(peb + 0x68) == 0,
                "PEB must not write OS fields over unrelated members"))
        return 1;

    // ---- Guest code reads its TEB through GS ----
    // mov rax, gs:[0x40]; mov rcx, gs:[0x68]; hlt
    const uint8_t gsProgram[] = {
        0x65,0x48,0x8b,0x04,0x25,0x40,0x00,0x00,0x00,
        0x65,0x48,0x8b,0x0c,0x25,0x68,0x00,0x00,0x00,
        0xf4
    };
    std::memcpy(reinterpret_cast<void*>(code), gsProgram, sizeof(gsProgram));
    rottr::X64GuestMemory guest = guestMemoryView();
    if (!expect(guest.data != nullptr, "guest memory must be available"))
        return 1;
    rottr_cpu cpu{};
    rottr_cpu_reset(&cpu, code, 0x6fff000);
    cpu.gsBase = teb;
    const auto gsResult = rottr::runX64Exec(cpu, guest, 4);
    if (!expect(gsResult.reason == rottr::X64StopReason::Halted,
                "guest GS-relative TEB reads must execute") ||
        !expect(cpu.gpr[0] == clientId,
                "guest code must read ClientId from gs:[0x40]") ||
        !expect(cpu.gpr[1] == 0,
                "guest code must read LastErrorValue from gs:[0x68]"))
        return 1;

    // ---- A created thread gets its own TEB ----
    // mov rax, gs:[0x40]; shr rax, 32; ret  -> returns the guest thread id.
    const uint8_t threadProgram[] = {
        0x65,0x48,0x8b,0x04,0x25,0x40,0x00,0x00,0x00,
        0x48,0xc1,0xe8,0x20,
        0xc3
    };
    std::memcpy(reinterpret_cast<void*>(code), threadProgram,
                sizeof(threadProgram));
    const uint64_t handle =
            rottr::host_CreateThread(0, 0, code, 0, 0, 0, 0, 0);
    if (!expect(handle != 0 && handle != static_cast<uint64_t>(-1),
                "CreateThread must start a guest thread"))
        return 1;
    if (!expect(rottr::host_WaitForSingleObject(handle, 0xffffffff, 0, 0, 0, 0,
                                                0, 0) == 0,
                "the guest thread must finish"))
        return 1;
    uint32_t exitCode = 0;
    if (!expect(rottr::host_GetExitCodeThread(
                        handle, reinterpret_cast<uint64_t>(&exitCode), 0, 0, 0,
                        0, 0, 0) != 0,
                "GetExitCodeThread must succeed"))
        return 1;
    const uint32_t reportedId =
            static_cast<uint32_t>(rottr::host_GetThreadId(handle, 0, 0, 0, 0, 0,
                                                          0, 0));
    if (!expect(exitCode == reportedId && exitCode != 0,
                "a created thread's TEB ClientId must match its thread id")) {
        std::fprintf(stderr, "  exit=%u tid=%u\n", exitCode, reportedId);
        return 1;
    }
    rottr::host_CloseHandle(handle, 0, 0, 0, 0, 0, 0, 0);

    std::puts("OK");
    return 0;
}
