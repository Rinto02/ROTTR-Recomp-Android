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
