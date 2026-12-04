#pragma once

#include "rottr/x64_runtime.h"

#include <cstdint>
#include <string>

namespace rottr {

class PeModuleRegistry;

// Makes the current guest process's module registry available to LoadLibrary
// and GetProcAddress host callbacks while guest code is executing.
void setGuestModuleRegistry(PeModuleRegistry* registry);
PeModuleRegistry* activeGuestModuleRegistry();
// Joins all outstanding guest-created threads after process shutdown is requested.
bool joinGuestThreads();
// Stops the thread pool, timer scheduler and wait monitors (S19). Idempotent.
bool shutdownGuestThreadPools();

// Records the guest PEB and main-thread TEB addresses so that threads created
// later can inherit the process environment block (C7: TLS end to end).
void setGuestProcessEnvironment(uint64_t pebAddress, uint64_t mainTebAddress);
uint64_t guestProcessPebAddress();
// Windows thread id of the guest main thread, i.e. the thread that owns the
// guest window. GetWindowThreadProcessId reports it.
uint32_t guestMainThreadId();
uint64_t guestProcessHeapHandle();
void resetGuestHeaps();
void setGuestProcessCommandLine(uint64_t ansiAddress, uint64_t wideAddress);
extern "C" uint64_t host_GetCommandLineA(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetCommandLineW(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t);

// S15: writes the Windows x64 TEB fields the guest runtime, TLS allocator and
// unwinder read: stack bounds, Self, ClientId, the static TLS vector, the PEB
// pointer and LastErrorValue. Used for the main thread and every new thread.
bool initializeGuestTeb(uint64_t tebAddress, uint64_t stackBase,
                        uint64_t stackLimit, uint64_t tlsVector,
                        uint64_t pebAddress, uint32_t processId,
                        uint32_t threadId);
// S15: writes the PEB OS version, platform, processor count and debug fields.
bool initializeGuestPebOsVersion(uint64_t pebAddress);
// LastErrorValue lives in the TEB at 0x68. These read and write the active
// thread's value and fall back to a process-wide one outside guest execution.
void setGuestLastError(uint32_t code);
uint32_t guestLastError();
uint32_t currentHostLastError();
void setWsaLastError(uint32_t code);
uint32_t wsaErrorFromErrno(int error);

// C11: registers the USER32/GDI32/COMDLG32/SHELL32/SHLWAPI/UXTHEME host
// modules. Defined in win32_user.cpp.
void registerUserHostModules();

// C14: registers the remaining imported DLL host modules. Defined in
// win32_extra.cpp.
void registerExtraHostModules();

// D2: registers the remaining locale/text host APIs. Defined in
// win32_locale.cpp.
void registerLocaleHostModule();
std::string describeUnimplementedImportTrap(
        uint64_t address, const rottr_cpu& cpu,
        const X64GuestMemory& memory);

}  // namespace rottr
