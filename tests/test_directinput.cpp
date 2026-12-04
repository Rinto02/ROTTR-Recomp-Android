#include "rottr/guest_mem.h"
#include "rottr/x64_bridge.h"
#include "rottr/x64_runtime.h"
#include "rottr/xinput.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace rottr {
void registerXInputHostModule();
}

namespace {

bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

uint64_t allocate(size_t size) {
    return reinterpret_cast<uint64_t>(rottr_VirtualAlloc(
            nullptr, size, ROTTR_MEM_RESERVE | ROTTR_MEM_COMMIT,
            ROTTR_PAGE_READWRITE));
}

bool call(uint64_t proc, rottr_cpu& cpu, const rottr::X64GuestMemory& guest,
          const std::array<uint64_t, 4>& args, uint64_t stackArgument,
          uint64_t& result) {
    cpu.gpr[1] = args[0];
    cpu.gpr[2] = args[1];
    cpu.gpr[8] = args[2];
    cpu.gpr[9] = args[3];
    const uint64_t stack = allocate(0x1000);
    if (stack == 0) return false;
    cpu.gpr[4] = stack;
    std::memcpy(reinterpret_cast<void*>(stack + 0x28), &stackArgument,
                sizeof(stackArgument));
    return rottr::callHostProc(proc, cpu, guest, result);
}

constexpr std::array<uint8_t, 16> kIidDirectInput8A = {
    0x31, 0x80, 0x79, 0xbf, 0x3a, 0x48, 0xa2, 0x4d,
    0xaa, 0x99, 0x5d, 0x64, 0xed, 0x36, 0x97, 0x00};
constexpr std::array<uint8_t, 16> kGuidJoystick = {
    0x70, 0x2b, 0x1d, 0x6f, 0xa0, 0xd5, 0xcf, 0x11,
    0xbf, 0xc7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00};

struct DeviceObjectFormat {
    uint64_t guid;
    uint32_t offset;
    uint32_t type;
    uint32_t flags;
    uint32_t padding;
};

}  // namespace

int main() {
    constexpr size_t kGuestSize = 4U << 20U;
    rottr_guest_mem* memory = rottr_guest_reserve(kGuestSize);
    if (!expect(memory != nullptr, "reserve guest memory")) return 1;
    const uintptr_t base = reinterpret_cast<uintptr_t>(rottr_guest_base(memory));
    if (!expect(rottr_guest_commit_pages(memory, base, kGuestSize) == 0,
                "commit guest memory"))
        return 1;
    rottr_guest_bind_process_mem(memory);
    rottr::X64GuestMemory guest{
        base, static_cast<uint8_t*>(rottr_guest_base(memory)), kGuestSize,
        true, true, memory
    };

    rottr::ensureHostModulesRegistered();
    rottr::registerXInputHostModule();
    rottr::rottr_xinput_set_state(
            0x9001, 128, 64, -16384, 8192, 16384, -8192);
    rottr::rottr_xinput_set_connected(true);

    const uint64_t directInput = rottr::resolveHostExport(
            "dinput8.dll", "DirectInput8Create", 0, false);
    const uint64_t createProc = directInput;
    const uint64_t iid = allocate(kIidDirectInput8A.size());
    const uint64_t directInputOut = allocate(sizeof(uint64_t));
    if (!expect(directInput != 0 && createProc != 0 && iid != 0 &&
                        directInputOut != 0,
                "DirectInput8Create must be registered with output storage"))
        return 1;
    std::memcpy(reinterpret_cast<void*>(iid), kIidDirectInput8A.data(),
                kIidDirectInput8A.size());

    rottr_cpu cpu{};
    rottr_cpu_reset(&cpu, 0x1000, base + 0x800);
    uint64_t result = 0;
    if (!expect(call(createProc, cpu, guest,
                     {0, 0x0800, iid, directInputOut}, 0, result) &&
                        result == 0,
                "DirectInput8Create must return an initialized interface"))
        return 1;
    uint64_t directInputObject = 0;
    std::memcpy(&directInputObject, reinterpret_cast<void*>(directInputOut),
                sizeof(directInputObject));
    if (!expect(directInputObject != 0,
                "DirectInput8Create must write the interface pointer"))
        return 1;

    uint64_t rootVtable = 0;
    std::memcpy(&rootVtable, reinterpret_cast<void*>(directInputObject),
                sizeof(rootVtable));
    uint64_t createDeviceProc = 0;
    std::memcpy(&createDeviceProc,
                reinterpret_cast<void*>(rootVtable + 3 * sizeof(uint64_t)),
                sizeof(createDeviceProc));
    const uint64_t joystickGuid = allocate(kGuidJoystick.size());
    const uint64_t deviceOut = allocate(sizeof(uint64_t));
    std::memcpy(reinterpret_cast<void*>(joystickGuid), kGuidJoystick.data(),
                kGuidJoystick.size());
    uint64_t deviceStatusProc = 0;
    std::memcpy(&deviceStatusProc,
                reinterpret_cast<void*>(rootVtable + 5 * sizeof(uint64_t)),
                sizeof(deviceStatusProc));
    if (!expect(call(deviceStatusProc, cpu, guest,
                     {directInputObject, joystickGuid, 0, 0}, 0, result) &&
                        result == 0,
                "GetDeviceStatus must recognize the supported joystick"))
        return 1;
    if (!expect(call(createDeviceProc, cpu, guest,
                     {directInputObject, joystickGuid, deviceOut, 0}, 0,
                     result) &&
                        result == 0,
                "CreateDevice must create the attached joystick"))
        return 1;
    uint64_t device = 0;
    std::memcpy(&device, reinterpret_cast<void*>(deviceOut), sizeof(device));
    if (!expect(device != 0, "CreateDevice must write the device pointer"))
        return 1;

    uint64_t deviceVtable = 0;
    std::memcpy(&deviceVtable, reinterpret_cast<void*>(device),
                sizeof(deviceVtable));
    const auto deviceMethod = [deviceVtable](size_t slot) {
        uint64_t proc = 0;
        std::memcpy(&proc,
                    reinterpret_cast<void*>(deviceVtable +
                                            slot * sizeof(uint64_t)),
                    sizeof(proc));
        return proc;
    };
    const uint64_t acquireProc = deviceMethod(7);
    const uint64_t stateProc = deviceMethod(9);
    const uint64_t formatProc = deviceMethod(11);
    const uint64_t cooperativeProc = deviceMethod(13);
    const uint64_t dataFormat = allocate(32);
    const uint64_t objectFormats = allocate(164 * sizeof(DeviceObjectFormat));
    const uint64_t stateBuffer = allocate(272);
    std::array<uint32_t, 5> format = {32, 24, 0, 272, 164};
    std::memcpy(reinterpret_cast<void*>(dataFormat), format.data(),
                sizeof(format));
    std::memcpy(reinterpret_cast<void*>(dataFormat + 24), &objectFormats,
                sizeof(objectFormats));
    std::vector<uint32_t> offsets;
    for (uint32_t offset = 0; offset < 32; offset += 4)
        offsets.push_back(offset);
    for (uint32_t offset = 32; offset < 48; offset += 4)
        offsets.push_back(offset);
    for (uint32_t offset = 48; offset < 176; ++offset)
        offsets.push_back(offset);
    for (uint32_t offset = 176; offset < 272; offset += 4)
        offsets.push_back(offset);
    auto* objects = reinterpret_cast<DeviceObjectFormat*>(objectFormats);
    for (size_t i = 0; i < offsets.size(); ++i)
        objects[i] = DeviceObjectFormat{0, offsets[i], 0, 0, 0};
    if (!expect(offsets.size() == 164 && objectFormats != 0,
                "build a standard DirectInput joystick2 data format"))
        return 1;
    if (!expect(call(cooperativeProc, cpu, guest,
                     {device, 0x1234, 0x6, 0}, 0, result) && result == 0,
                "SetCooperativeLevel must accept nonexclusive foreground input") ||
        !expect(call(formatProc, cpu, guest,
                     {device, dataFormat, 0, 0}, 0, result) && result == 0,
                "SetDataFormat must accept the standard joystick2 layout") ||
        !expect(call(acquireProc, cpu, guest, {device, 0, 0, 0}, 0, result) &&
                        result == 0,
                "Acquire must enable state reads") ||
        !expect(call(stateProc, cpu, guest,
                     {device, 272, stateBuffer, 0}, 0, result) &&
                        result == 0,
                "GetDeviceState must return the current XInput-backed state"))
        return 1;

    std::array<int32_t, 6> axes{};
    std::array<uint32_t, 4> pov{};
    std::array<uint8_t, 10> buttons{};
    std::memcpy(axes.data(), reinterpret_cast<void*>(stateBuffer),
                sizeof(axes));
    std::memcpy(pov.data(),
                reinterpret_cast<void*>(stateBuffer + 32), sizeof(pov));
    std::memcpy(buttons.data(),
                reinterpret_cast<void*>(stateBuffer + 48), buttons.size());
    if (!expect(axes[0] == 16384 && axes[1] == 24576 &&
                        axes[2] == 32896 && axes[3] == 49152 &&
                        axes[4] == 40960 && axes[5] == 16448,
                "DirectInput axes must reflect the merged controller state") ||
        !expect(pov[0] == 0 && buttons[0] == 0x80 &&
                        buttons[3] == 0x80,
                "DirectInput POV and buttons must reflect D-pad and face buttons"))
        return 1;

    const uint64_t unacquireProc = deviceMethod(8);
    if (!expect(call(unacquireProc, cpu, guest, {device, 0, 0, 0}, 0, result) &&
                        result == 0,
                "Unacquire must disable state reads") ||
        !expect(call(stateProc, cpu, guest,
                     {device, 272, stateBuffer, 0}, 0, result) &&
                        result == 0x8007000cU,
                "GetDeviceState must fail with DIERR_NOTACQUIRED after unacquire"))
        return 1;
    uint64_t releaseDeviceProc = deviceMethod(2);
    uint64_t releaseRootProc = 0;
    std::memcpy(&releaseRootProc,
                reinterpret_cast<void*>(rootVtable + 2 * sizeof(uint64_t)),
                sizeof(releaseRootProc));
    if (!expect(call(releaseDeviceProc, cpu, guest, {device, 0, 0, 0}, 0,
                     result) && result == 0 &&
                        call(releaseRootProc, cpu, guest,
                             {directInputObject, 0, 0, 0}, 0, result) &&
                        result == 0,
                "Release must destroy DirectInput objects at zero references"))
        return 1;

    rottr_guest_bind_process_mem(nullptr);
    rottr_guest_release(memory);
    std::puts("OK");
    return 0;
}
