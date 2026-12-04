// C13/G3: XInput host module (xinput1_4.dll / xinput1_3.dll / xinput9_1_0.dll).
//
// XInputGetState combines physical Android input with the on-screen virtual
// gamepad. XInputSetState routes vibration through a platform hook.
#include "rottr/x64_bridge.h"
#include "rottr/guest_mem.h"
#include "rottr/win32_host.h"

#include <algorithm>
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
    bool virtualConnected = false;
    bool physicalConnected = false;
    uint16_t virtualButtons = 0;
    uint8_t virtualLeftTrigger = 0;
    uint8_t virtualRightTrigger = 0;
    int16_t virtualThumbLX = 0;
    int16_t virtualThumbLY = 0;
    int16_t virtualThumbRX = 0;
    int16_t virtualThumbRY = 0;
    uint16_t physicalButtons = 0;
    uint8_t physicalLeftTrigger = 0;
    uint8_t physicalRightTrigger = 0;
    int16_t physicalThumbLX = 0;
    int16_t physicalThumbLY = 0;
    int16_t physicalThumbRX = 0;
    int16_t physicalThumbRY = 0;
    uint16_t vibrationLeft = 0;
    uint16_t vibrationRight = 0;
    uint32_t packet = 0;
};
ControllerState g_state;

constexpr uint32_t kErrorDeviceNotConnected = 1167;
}  // namespace

extern "C" void rottr_xinput_vibrate(uint16_t left, uint16_t right);

// Shared with the Android shell / virtual gamepad overlay.
void rottr_xinput_set_state(uint16_t buttons, uint8_t leftTrigger,
                            uint8_t rightTrigger, int16_t lx, int16_t ly,
                            int16_t rx, int16_t ry) {
    std::lock_guard<std::mutex> lk(g_state.mutex);
    g_state.virtualButtons = buttons;
    g_state.virtualLeftTrigger = leftTrigger;
    g_state.virtualRightTrigger = rightTrigger;
    g_state.virtualThumbLX = lx;
    g_state.virtualThumbLY = ly;
    g_state.virtualThumbRX = rx;
    g_state.virtualThumbRY = ry;
    ++g_state.packet;
}
void rottr_xinput_set_physical_button(uint16_t button, bool pressed) {
    std::lock_guard<std::mutex> lk(g_state.mutex);
    if (pressed) g_state.physicalButtons |= button;
    else g_state.physicalButtons &= static_cast<uint16_t>(~button);
    g_state.physicalConnected = true;
    ++g_state.packet;
}
void rottr_xinput_set_physical_trigger(bool left, uint8_t value) {
    std::lock_guard<std::mutex> lk(g_state.mutex);
    if (left) g_state.physicalLeftTrigger = value;
    else g_state.physicalRightTrigger = value;
    g_state.physicalConnected = true;
    ++g_state.packet;
}
void rottr_xinput_set_physical_axes(uint8_t leftTrigger, uint8_t rightTrigger,
                                    int16_t lx, int16_t ly, int16_t rx,
                                    int16_t ry) {
    std::lock_guard<std::mutex> lk(g_state.mutex);
    g_state.physicalLeftTrigger = leftTrigger;
    g_state.physicalRightTrigger = rightTrigger;
    g_state.physicalThumbLX = lx;
    g_state.physicalThumbLY = ly;
    g_state.physicalThumbRX = rx;
    g_state.physicalThumbRY = ry;
    g_state.physicalConnected = true;
    ++g_state.packet;
}
void rottr_xinput_set_physical_connected(bool connected) {
    bool stopVibration = false;
    {
        std::lock_guard<std::mutex> lk(g_state.mutex);
        g_state.physicalConnected = connected;
        if (!connected) {
            g_state.physicalButtons = 0;
            g_state.physicalLeftTrigger = 0;
            g_state.physicalRightTrigger = 0;
            g_state.physicalThumbLX = 0;
            g_state.physicalThumbLY = 0;
            g_state.physicalThumbRX = 0;
            g_state.physicalThumbRY = 0;
            stopVibration = g_state.vibrationLeft != 0 ||
                            g_state.vibrationRight != 0;
            g_state.vibrationLeft = 0;
            g_state.vibrationRight = 0;
        }
        ++g_state.packet;
    }
    if (stopVibration) rottr_xinput_vibrate(0, 0);
}
void rottr_xinput_set_connected(bool connected) {
    bool stopVibration = false;
    {
        std::lock_guard<std::mutex> lk(g_state.mutex);
        g_state.virtualConnected = connected;
        if (!connected) {
            g_state.virtualButtons = 0;
            g_state.virtualLeftTrigger = 0;
            g_state.virtualRightTrigger = 0;
            g_state.virtualThumbLX = 0;
            g_state.virtualThumbLY = 0;
            g_state.virtualThumbRX = 0;
            g_state.virtualThumbRY = 0;
            if (!g_state.physicalConnected) {
                stopVibration = g_state.vibrationLeft != 0 ||
                                g_state.vibrationRight != 0;
                g_state.vibrationLeft = 0;
                g_state.vibrationRight = 0;
            }
        }
        ++g_state.packet;
    }
    if (stopVibration) rottr_xinput_vibrate(0, 0);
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
    if (userIndex > 3) return kErrorDeviceNotConnected;
    if (statePtr == 0) return kErrorDeviceNotConnected;
    std::lock_guard<std::mutex> lk(g_state.mutex);
    if (!g_state.virtualConnected && !g_state.physicalConnected) {
        host_SetLastError(kErrorDeviceNotConnected, 0, 0, 0, 0, 0, 0, 0);
        return kErrorDeviceNotConnected;
    }
    const uint16_t buttons = static_cast<uint16_t>(
            g_state.virtualButtons | g_state.physicalButtons);
    const auto selectAxis = [](int16_t physical, int16_t virtualValue) {
        return physical != 0 ? physical : virtualValue;
    };
    const uint8_t leftTrigger = std::max(g_state.virtualLeftTrigger,
                                         g_state.physicalLeftTrigger);
    const uint8_t rightTrigger = std::max(g_state.virtualRightTrigger,
                                          g_state.physicalRightTrigger);
    const int16_t thumbLX = selectAxis(g_state.physicalThumbLX,
                                       g_state.virtualThumbLX);
    const int16_t thumbLY = selectAxis(g_state.physicalThumbLY,
                                       g_state.virtualThumbLY);
    const int16_t thumbRX = selectAxis(g_state.physicalThumbRX,
                                       g_state.virtualThumbRX);
    const int16_t thumbRY = selectAxis(g_state.physicalThumbRY,
                                       g_state.virtualThumbRY);
    uint8_t state[20] = {0};
    std::memcpy(state + 0, &g_state.packet, sizeof(g_state.packet));
    std::memcpy(state + 4, &buttons, sizeof(buttons));
    state[6] = leftTrigger;
    state[7] = rightTrigger;
    std::memcpy(state + 8, &thumbLX, sizeof(thumbLX));
    std::memcpy(state + 10, &thumbLY, sizeof(thumbLY));
    std::memcpy(state + 12, &thumbRX, sizeof(thumbRX));
    std::memcpy(state + 14, &thumbRY, sizeof(thumbRY));
    gWrite(statePtr, state, sizeof(state));
    return 0;  // ERROR_SUCCESS
}
extern "C" uint64_t host_XInputSetState(uint64_t userIndex, uint64_t statePtr, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t) {
    if (userIndex > 3 || statePtr == 0) return kErrorDeviceNotConnected;
    uint16_t vibration[2] = {0};
    if (rottr_guest_read(rottr_guest_default_mem(),
                         static_cast<uintptr_t>(statePtr), vibration,
                         sizeof(vibration)) != 0)
        return kErrorDeviceNotConnected;
    bool vibrationChanged = false;
    {
        std::lock_guard<std::mutex> lk(g_state.mutex);
        if (!g_state.virtualConnected && !g_state.physicalConnected)
            return kErrorDeviceNotConnected;
        vibrationChanged = g_state.vibrationLeft != vibration[0] ||
                            g_state.vibrationRight != vibration[1];
        g_state.vibrationLeft = vibration[0];
        g_state.vibrationRight = vibration[1];
    }
    if (vibrationChanged) rottr_xinput_vibrate(vibration[0], vibration[1]);
    return 0;
}
extern "C" uint64_t host_XInputGetCapabilities(uint64_t, uint64_t, uint64_t out,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lk(g_state.mutex);
    if (!g_state.virtualConnected && !g_state.physicalConnected)
        return kErrorDeviceNotConnected;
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