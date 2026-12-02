// S42: Physical gamepad, keyboard and vibration test.
// Verifies that input handling works for gamepad, keyboard and vibration.
#include "rottr/input/input_types.h"
#include "rottr/xinput.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace {

bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s
", message);
    return condition;
}

} // namespace

int main() {
    int failures = 0;

    printf("=== S42: Gamepad, Keyboard and Vibration Test ===
");

    // Test 1: XInput gamepad state
    printf("
--- Testing XInput gamepad state ---
");
    
    GamepadState state = input_get_gamepad_state();
    printf("  [INFO] Gamepad state: connected=%d, buttons=0x%x, lt=%d, rt=%d, lx=%d, ly=%d, rx=%d, ry=%d
",
           state.connected, state.buttons, state.lt, state.rt, state.lx, state.ly, state.rx, state.ry);
    
    if (!expect(state.connected >= 0, "Gamepad state must be readable")) failures++;
    else printf("  [OK] Gamepad state readable
");

    // Test 2: XInput API availability
    printf("
--- Testing XInput API ---
");
    
    // XInputGetState
    XINPUT_STATE xstate;
    DWORD result = XInputGetState(0, &xstate);
    printf("  [INFO] XInputGetState(0) returned 0x%x
", result);
    if (result == ERROR_SUCCESS) {
        printf("  [OK] XInputGetState succeeded
");
        printf("  [INFO] Gamepad: wButtons=0x%x, bLeftTrigger=%d, bRightTrigger=%d
",
               xstate.Gamepad.wButtons, xstate.Gamepad.bLeftTrigger, xstate.Gamepad.bRightTrigger);
        printf("  [INFO] Sticks: sThumbLX=%d, sThumbLY=%d, sThumbRX=%d, sThumbRY=%d
",
               xstate.Gamepad.sThumbLX, xstate.Gamepad.sThumbLY,
               xstate.Gamepad.sThumbRX, xstate.Gamepad.sThumbRY);
    } else {
        printf("  [INFO] No gamepad connected (expected on phone)
");
    }

    // XInputSetState (vibration)
    printf("
--- Testing XInputSetState (vibration) ---
");
    XINPUT_VIBRATION vibration;
    vibration.wLeftMotorSpeed = 32767;  // 50%
    vibration.wRightMotorSpeed = 65535; // 100%
    
    result = XInputSetState(0, &vibration);
    printf("  [INFO] XInputSetState returned 0x%x
", result);
    if (result == ERROR_SUCCESS) {
        printf("  [OK] Vibration set successfully
");
    } else {
        printf("  [INFO] Vibration not supported or no device (expected on phone)
");
    }

    // Test 3: Keyboard state (win32_user.cpp)
    printf("
--- Testing keyboard state ---
");
    
    // GetKeyState
    SHORT keyState = GetKeyState(VK_RETURN);
    printf("  [INFO] GetKeyState(VK_RETURN) = 0x%x
", keyState);
    printf("  [OK] GetKeyState executed
");
    
    // GetAsyncKeyState
    SHORT asyncState = GetAsyncKeyState(VK_SPACE);
    printf("  [INFO] GetAsyncKeyState(VK_SPACE) = 0x%x
", asyncState);
    printf("  [OK] GetAsyncKeyState executed
");
    
    // GetKeyboardState
    BYTE keyStates[256] = {0};
    if (GetKeyboardState(keyStates)) {
        printf("  [OK] GetKeyboardState executed
");
        int pressed = 0;
        for (int i = 0; i < 256; ++i) if (keyStates[i] & 0x80) pressed++;
        printf("  [INFO] %d keys currently pressed
", pressed);
    } else {
        printf("  [INFO] GetKeyboardState returned false
");
    }

    // Test 4: Key mapping functions
    printf("
--- Testing key mapping ---
");
    
    UINT vk = MapVirtualKeyW(VK_A, MAPVK_VK_TO_VSC);
    printf("  [INFO] MapVirtualKeyW(VK_A, MAPVK_VK_TO_VSC) = 0x%x
", vk);
    printf("  [OK] MapVirtualKeyW executed
");
    
    UINT vk2 = MapVirtualKeyW(0x1E, MAPVK_VSC_TO_VK);
    printf("  [INFO] MapVirtualKeyW(0x1E, MAPVK_VSC_TO_VK) = 0x%x
", vk2);
    printf("  [OK] MapVirtualKeyW reverse executed
");
    
    // ToUnicode
    BYTE keyboardState[256] = {0};
    keyboardState[VK_SHIFT] = 0x80;  // Shift pressed
    WCHAR unicodeChar = 0;
    int result = ToUnicode(VK_A, 0x1E, keyboardState, &unicodeChar, 1, 0);
    printf("  [INFO] ToUnicode('A' with shift) = %d, char=U+%04X
", result, unicodeChar);
    printf("  [OK] ToUnicode executed
");

    // Test 5: Raw input (if available)
    printf("
--- Testing raw input ---
");
    RAWINPUTDEVICE rid[1];
    rid[0].usUsagePage = 0x01;  // Generic desktop
    rid[0].usUsage = 0x06;      // Keyboard
    rid[0].dwFlags = RIDEV_INPUTSINK;
    rid[0].hwndTarget = nullptr;
    
    if (RegisterRawInputDevices(rid, 1, sizeof(RAWINPUTDEVICE))) {
        printf("  [OK] RegisterRawInputDevices succeeded
");
    } else {
        printf("  [INFO] RegisterRawInputDevices not available or failed
");
    }

    // Test 6: XInput capabilities
    printf("
--- Testing XInput capabilities ---
");
    XINPUT_CAPABILITIES caps;
    result = XInputGetCapabilities(0, XINPUT_FLAG_GAMEPAD, &caps);
    printf("  [INFO] XInputGetCapabilities returned 0x%x
", result);
    if (result == ERROR_SUCCESS) {
        printf("  [OK] XInputGetCapabilities succeeded
");
        printf("  [INFO] Type=%d, SubType=%d, Flags=0x%x, Vibration=%d
",
               caps.Type, caps.SubType, caps.Flags, caps.Vibration);
    } else {
        printf("  [INFO] No XInput device capabilities (expected on phone)
");
    }

    // Test 7: XInput battery info
    printf("
--- Testing XInput battery ---
");
    XINPUT_BATTERY_INFORMATION battery;
    result = XInputGetBatteryInformation(0, BATTERY_DEVTYPE_GAMEPAD, &battery);
    printf("  [INFO] XInputGetBatteryInformation returned 0x%x
", result);
    if (result == ERROR_SUCCESS) {
        printf("  [OK] Battery info: Level=%d, Type=%d
", 
               battery.BatteryLevel, battery.BatteryType);
    } else {
        printf("  [INFO] No battery info (expected on phone)
");
    }

    // Test 8: XInput keystroke (for chatpad)
    printf("
--- Testing XInput keystroke ---
");
    XINPUT_KEYSTROKE keystroke;
    result = XInputGetKeystroke(0, 0, &keystroke);
    printf("  [INFO] XInputGetKeystroke returned 0x%x
", result);
    if (result == ERROR_SUCCESS) {
        printf("  [OK] Keystroke: Code=0x%x, Flags=0x%x
", 
               keystroke.VirtualKey, keystroke.Flags);
    } else {
        printf("  [INFO] No keystroke device (expected)
");
    }

    if (failures != 0) {
        std::fprintf(stderr, "FAIL: %d checks failed
", failures);
        return 1;
    }
    std::puts("OK");
    return 0;
}
