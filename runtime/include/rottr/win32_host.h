#pragma once

namespace rottr {

class PeModuleRegistry;

// Makes the current guest process's module registry available to LoadLibrary
// and GetProcAddress host callbacks while guest code is executing.
void setGuestModuleRegistry(PeModuleRegistry* registry);

}  // namespace rottr
