// C13/G3: XInput host module (xinput1_4.dll / xinput1_3.dll / xinput9_1_0.dll).
//
// XInputGetState is answered from a shared controller state that the Android
// input engine and the on-screen virtual gamepad both write through
// rottr_xinput_set_state(). A controller is reported connected by default;
// XInputSetState maps to Android vibration through a weak hook. Capabilities
// and battery information are reported for the connected controller.
#include "rottr/x64_bridge.h"
#include "rottr/guest_mem.h"
#include "rottr/win32_host.h"

#include <cstdint>
#include <cstring>
#include <mutex>

namespace rottr {

extern "C" uint64_t host_SetLastError(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);

namespace {
bool gWrite(uint64_t address, const void* src, size_t size) {
    return rottr_guest_write(rottr_guest_default_mem(),
                             static_cast<uintptr_t>(address), src, size) == 0;
}

struct ControllerState {
    std::mutex mutex;
    bool connected = false;
    uint16_t buttons = 0;
    uint8_t leftTrigger = 0;
    uint8_t rightTrigger = 0;
    int16_t thumbLX = 0;
    int16_t thumbLY = 0;
    int16_t thumbRX = 0;
    int16_t thumbRY = 0;
    uint32_t packet = 0;
    uint16_t vibrationLeft = 0;
    uint16_t vibrationRight = 0;
};
ControllerState g_state;

constexpr uint32_t kErrorDeviceNotConnected = 1167;
}  // namespace

// Shared with the Android shell / virtual gamepad overlay.
void rottr_xinput_set_state(uint16_t buttons, uint8_t leftTrigger,
                            uint8_t rightTrigger, int16_t lx, int16_t ly,
                            int16_t rx, int16_t ry) {
    std::lock_guard<std::mutex> lk(g_state.mutex);
    g_state.buttons = buttons;
    g_state.leftTrigger = leftTrigger;
    g_state.rightTrigger = rightTrigger;
    g_state.thumbLX = lx;
    g_state.thumbLY = ly;
    g_state.thumbRX = rx;
    g_state.thumbRY = ry;
    ++g_state.packet;
}
void rottr_xinput_set_connected(bool connected) {
    std::lock_guard<std::mutex> lk(g_state.mutex);
    g_state.connected = connected;
}

// Weak vibration hook the Android shell overrides (XInputSetState).
extern "C" __attribute__((weak)) void
rottr_xinput_vibrate(uint16_t left, uint16_t right) {
    (void)left;
    (void)right;
}

extern "C" uint64_t host_XInputGetState(uint64_t userIndex, uint64_t statePtr,
                                        uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t) {
    (void)userIndex;
    if (statePtr == 0) return kErrorDeviceNotConnected;
    std::lock_guard<std::mutex> lk(g_state.mutex);
    if (!g_state.connected) {
        host_SetLastError(kErrorDeviceNotConnected, 0, 0, 0, 0, 0, 0, 0);
        return kErrorDeviceNotConnected;
    }
    uint8_t state[20] = {0};
    std::memcpy(state + 0, &g_state.packet, sizeof(g_state.packet));
    std::memcpy(state + 4, &g_state.buttons, sizeof(g_state.buttons));
    state[6] = g_state.leftTrigger;
    state[7] = g_state.rightTrigger;
    std::memcpy(state + 8, &g_state.thumbLX, sizeof(g_state.thumbLX));
    std::memcpy(state + 10, &g_state.thumbLY, sizeof(g_state.thumbLY));
    std::memcpy(state + 12, &g_state.thumbRX, sizeof(g_state.thumbRX));
    std::memcpy(state + 14, &g_state.thumbRY, sizeof(g_state.thumbRY));
    gWrite(statePtr, state, sizeof(state));
    return 0;  // ERROR_SUCCESS
}
extern "C" uint64_t host_XInputSetState(uint64_t, uint64_t statePtr, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t) {
    if (statePtr == 0) return kErrorDeviceNotConnected;
    uint16_t vibration[2] = {0};
    if (rottr_guest_read(rottr_guest_default_mem(),
                         static_cast<uintptr_t>(statePtr), vibration,
                         sizeof(vibration)) != 0)
        return kErrorDeviceNotConnected;
    rottr_xinput_vibrate(vibration[0], vibration[1]);
    return 0;
}
extern "C" uint64_t host_XInputGetCapabilities(uint64_t, uint64_t, uint64_t out,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lk(g_state.mutex);
    if (!g_state.connected) return kErrorDeviceNotConnected;
    // XINPUT_CAPABILITIES: Type(1)=GAMEPAD, SubType(1)=0, Flags(2)=0,
    // Gamepad.buttons(2)=0xFFFF, triggers(1)=255, thumbs(2)=0,0,0,0.
    uint8_t caps[20] = {0};
    caps[0] = 1;  // XINPUT_DEVTYPE_GAMEPAD
    caps[2] = 0;
    caps[4] = 0xFF;
    caps[5] = 0xFF;
    caps[6] = 255;
    caps[7] = 255;
    if (out != 0) gWrite(out, caps, sizeof(caps));
    return 0;
}
extern "C" uint64_t host_XInputEnable(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_XInputGetBatteryInformation(uint64_t, uint64_t, uint64_t,
                                                     uint64_t out, uint64_t,
                                                     uint64_t, uint64_t,
                                                     uint64_t) {
    uint8_t bat[12] = {0};
    bat[0] = 0;  // BATTERY_TYPE_DISCONNECTED
    if (out != 0) gWrite(out, bat, sizeof(bat));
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
        {"XInputGetBatteryInformation", reinterpret_cast<uint64_t>(&host_XInputGetBatteryInformation)},
    };
    {
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        hostModules().push_back(std::move(module));
    }
    HostModule legacy;
    legacy.name = "xinput9_1_0.dll";
    legacy.exportsByName = {
        {"XInputGetState", reinterpret_cast<uint64_t>(&host_XInputGetState)},
        {"XInputSetState", reinterpret_cast<uint64_t>(&host_XInputSetState)},
        {"XInputGetCapabilities", reinterpret_cast<uint64_t>(&host_XInputGetCapabilities)},
        {"XInputEnable", reinterpret_cast<uint64_t>(&host_XInputEnable)},
        {"XInputGetBatteryInformation", reinterpret_cast<uint64_t>(&host_XInputGetBatteryInformation)},
    };
    {
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        hostModules().push_back(std::move(legacy));
    }
}

}  // namespace rottr