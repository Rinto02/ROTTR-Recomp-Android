#pragma once

#include "rottr/x64_runtime.h"

#include <cstdint>
#include <string>

namespace rottr {

class PeModuleRegistry;

// Makes the current guest process's module registry available to LoadLibrary
// and GetProcAddress host callbacks while guest code is executing.
void setGuestModuleRegistry(PeModuleRegistry* registry);
std::string describeUnimplementedImportTrap(
        uint64_t address, const rottr_cpu& cpu,
        const X64GuestMemory& memory);

}  // namespace rottr
