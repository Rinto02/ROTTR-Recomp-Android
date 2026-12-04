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

// Publishes physical Android controller input independently of virtual touch
// controls. Buttons from both sources are combined; physical axes take priority.
void rottr_xinput_set_physical_button(uint16_t button, bool pressed);
void rottr_xinput_set_physical_trigger(bool left, uint8_t value);
void rottr_xinput_set_physical_axes(uint8_t leftTrigger, uint8_t rightTrigger,
                                    int16_t thumbLX, int16_t thumbLY,
                                    int16_t thumbRX, int16_t thumbRY);
void rottr_xinput_set_physical_connected(bool connected);

// Marks the virtual touch controller connected or disconnected.
void rottr_xinput_set_connected(bool connected);

}  // namespace rottr