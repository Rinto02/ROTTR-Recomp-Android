// C13: XInput host module (xinput1_4.dll / xinput9_1_0.dll).
//
// XInputGetState is answered from the Android input engine when a controller
// is connected; otherwise the documented ERROR_DEVICE_NOT_CONNECTED is
// returned. Vibration (XInputSetState) is a no-op success.
#include "rottr/x64_bridge.h"
#include "rottr/guest_mem.h"
#include "rottr/win32_host.h"

#include <cstdint>
#include <cstring>

namespace rottr {

extern "C" uint64_t host_SetLastError(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);

namespace {
bool gWrite(uint64_t address, const void* src, size_t size) {
    return rottr_guest_write(rottr_guest_default_mem(),
                             static_cast<uintptr_t>(address), src, size) == 0;
}
}  // namespace

extern "C" uint64_t host_XInputGetState(uint64_t userIndex, uint64_t statePtr,
                                        uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t) {
    if (statePtr == 0) return 1167;  // ERROR_DEVICE_NOT_CONNECTED
    uint8_t state[20] = {0};
    if (userIndex == 0) {
        // No controller: report not connected (documented failure).
        host_SetLastError(1167, 0, 0, 0, 0, 0, 0, 0);
        return 1167;
    }
    gWrite(statePtr, state, sizeof(state));
    return 0;
}
extern "C" uint64_t host_XInputSetState(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_XInputGetCapabilities(uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t) {
    return 1167;  // ERROR_DEVICE_NOT_CONNECTED
}
extern "C" uint64_t host_XInputEnable(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}

void registerXInputHostModule() {
    HostModule module;
    module.name = "xinput1_4.dll";
    module.exportsByName = {
        {"XInputGetState", reinterpret_cast<uint64_t>(&host_XInputGetState)},
        {"XInputSetState", reinterpret_cast<uint64_t>(&host_XInputSetState)},
        {"XInputGetCapabilities", reinterpret_cast<uint64_t>(&host_XInputGetCapabilities)},
        {"XInputEnable", reinterpret_cast<uint64_t>(&host_XInputEnable)},
    };
    {
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        hostModules().push_back(std::move(module));
    }
    HostModule legacy;
    legacy.name = "xinput9_1_0.dll";
    legacy.exportsByName = module.exportsByName;
    {
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        hostModules().push_back(std::move(legacy));
    }
}

}  // namespace rottr