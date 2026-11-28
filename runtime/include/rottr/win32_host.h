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

// Records the guest PEB and main-thread TEB addresses so that threads created
// later can inherit the process environment block (C7: TLS end to end).
void setGuestProcessEnvironment(uint64_t pebAddress, uint64_t mainTebAddress);
uint64_t guestProcessPebAddress();
std::string describeUnimplementedImportTrap(
        uint64_t address, const rottr_cpu& cpu,
        const X64GuestMemory& memory);

}  // namespace rottr
