// G3: XInput controller state shared with the Android shell and the on-screen
// virtual gamepad overlay. The host module (xinput_host.cpp) reads this state
// for XInputGetState; the shell writes it from physical gamepads and touch.
#pragma once

#include <cstdint>

namespace rottr {

// Updates the connected controller's current state (button bitmask, triggers,
// thumb axes). Bumps the packet number so the guest sees a change.
void rottr_xinput_set_state(uint16_t buttons, uint8_t leftTrigger,
                            uint8_t rightTrigger, int16_t thumbLX, int16_t thumbLY,
                            int16_t thumbRX, int16_t thumbRY);

// Marks a controller connected or disconnected.
void rottr_xinput_set_connected(bool connected);

}  // namespace rottr