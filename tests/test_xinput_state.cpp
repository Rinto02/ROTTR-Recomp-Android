#include "rottr/guest_mem.h"
#include "rottr/xinput.h"
#include "input/input_types.h"

#include <cstdint>
#include <cstdio>

namespace {
uint16_t g_vibrationLeft = 0;
uint16_t g_vibrationRight = 0;
}

extern "C" void rottr_xinput_vibrate(uint16_t left, uint16_t right) {
    g_vibrationLeft = left;
    g_vibrationRight = right;
}

extern "C" uint64_t host_XInputGetState(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_XInputSetState(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t);

namespace {
bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

struct GuestXInputState {
    uint32_t packet;
    uint16_t buttons;
    uint8_t leftTrigger;
    uint8_t rightTrigger;
    int16_t thumbLX;
    int16_t thumbLY;
    int16_t thumbRX;
    int16_t thumbRY;
    uint32_t padding;
};
static_assert(sizeof(GuestXInputState) == 20);
}  // namespace

int main() {
    rottr::rottr_xinput_set_connected(false);
    rottr::rottr_xinput_set_physical_connected(false);

    rottr_guest_mem* memory = rottr_guest_default_mem();
    const uintptr_t base = reinterpret_cast<uintptr_t>(rottr_guest_base(memory));
    const uintptr_t stateAddress = base + 0x200000;
    const uintptr_t vibrationAddress = base + 0x200100;
    if (!expect(rottr_guest_commit_pages(memory, stateAddress, 0x1000) == 0,
                "commit guest test page"))
        return 1;
    if (!expect(rottr_guest_protect_pages(memory, stateAddress, 0x1000,
                                          ROTTR_MEM_READ | ROTTR_MEM_WRITE) == 0,
                "make guest test page writable"))
        return 1;

    const uint16_t a = static_cast<uint16_t>(XInputButton::A);
    const uint16_t b = static_cast<uint16_t>(XInputButton::B);
    rottr::rottr_xinput_set_state(a, 100, 20, 111, 222, 333, 444);
    rottr::rottr_xinput_set_connected(true);
    rottr::rottr_xinput_set_physical_button(b, true);
    rottr::rottr_xinput_set_physical_axes(40, 200, -101, -202, -303, -404);

    if (!expect(host_XInputGetState(0, stateAddress, 0, 0, 0, 0, 0, 0) == 0,
                "connected physical gamepad is readable"))
        return 1;
    GuestXInputState state{};
    if (!expect(rottr_guest_read(memory, stateAddress, &state, sizeof(state)) == 0,
                "read guest XInput state"))
        return 1;
    if (!expect(state.buttons == static_cast<uint16_t>(a | b),
                "physical and touch buttons are combined") ||
        !expect(state.leftTrigger == 100 && state.rightTrigger == 200,
                "larger trigger value from either input source is retained") ||
        !expect(state.thumbLX == -101 && state.thumbLY == -202 &&
                    state.thumbRX == -303 && state.thumbRY == -404,
                "physical axes take priority while a physical controller is connected"))
        return 1;

    rottr::rottr_xinput_set_physical_axes(0, 0, 0, 0, 0, 0);
    if (!expect(host_XInputGetState(0, stateAddress, 0, 0, 0, 0, 0, 0) == 0 &&
                    rottr_guest_read(memory, stateAddress, &state, sizeof(state)) == 0 &&
                    state.thumbLX == 111 && state.thumbRY == 444,
                "neutral physical axes allow active touch axes through"))
        return 1;
    rottr::rottr_xinput_set_physical_axes(40, 200, -101, -202, -303, -404);

    rottr::rottr_xinput_set_physical_connected(false);
    if (!expect(host_XInputGetState(0, stateAddress, 0, 0, 0, 0, 0, 0) == 0,
                "touch controller stays connected after physical disconnect") ||
        !expect(rottr_guest_read(memory, stateAddress, &state, sizeof(state)) == 0,
                "read touch state after physical disconnect") ||
        !expect(state.buttons == a && state.thumbLX == 111 && state.thumbRY == 444,
                "physical disconnect clears its buttons and restores touch axes"))
        return 1;

    const uint16_t vibration[2] = {321, 654};
    if (!expect(rottr_guest_write(memory, vibrationAddress, vibration,
                                  sizeof(vibration)) == 0,
                "write vibration request"))
        return 1;
    if (!expect(host_XInputSetState(0, vibrationAddress, 0, 0, 0, 0, 0, 0) == 0 &&
                    g_vibrationLeft == 321 && g_vibrationRight == 654,
                "XInputSetState forwards both motor speeds"))
        return 1;
    rottr::rottr_xinput_set_physical_connected(false);
    if (!expect(g_vibrationLeft == 0 && g_vibrationRight == 0,
                "physical disconnect stops ongoing vibration"))
        return 1;

    rottr::rottr_xinput_set_connected(false);
    if (!expect(host_XInputGetState(0, stateAddress, 0, 0, 0, 0, 0, 0) == 1167,
                "disconnected controllers report ERROR_DEVICE_NOT_CONNECTED") ||
        !expect(host_XInputSetState(0, vibrationAddress, 0, 0, 0, 0, 0, 0) == 1167,
                "vibration fails when no controller is connected"))
        return 1;
    return 0;
}
