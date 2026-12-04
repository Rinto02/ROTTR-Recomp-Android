#include "rottr/guest_mem.h"
#include "rottr/boot_report.h"
#include "rottr/x64_bridge.h"
#include "rottr/x64_runtime.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <set>
#include <unordered_map>
#include <vector>

namespace rottr {
namespace {

constexpr uint64_t kSOk = 0;
constexpr uint64_t kENoInterface = 0x80004002U;
constexpr uint64_t kEPointer = 0x80004003U;
constexpr uint64_t kEInvalidArg = 0x80070057U;
constexpr uint64_t kEOutOfMemory = 0x8007000eU;
constexpr uint64_t kENotImpl = 0x80004001U;
constexpr uint64_t kDiErrDeviceNotReg = 0x80040154U;
constexpr uint64_t kDiErrInputLost = 0x8007001eU;
constexpr uint64_t kDiErrNotAcquired = 0x8007000cU;
constexpr uint16_t kXInputDpadUp = 0x0001;
constexpr uint16_t kXInputDpadDown = 0x0002;
constexpr uint16_t kXInputDpadLeft = 0x0004;
constexpr uint16_t kXInputDpadRight = 0x0008;
constexpr uint16_t kXInputStart = 0x0010;
constexpr uint16_t kXInputBack = 0x0020;
constexpr uint16_t kXInputLeftThumb = 0x0040;
constexpr uint16_t kXInputRightThumb = 0x0080;
constexpr uint16_t kXInputLeftShoulder = 0x0100;
constexpr uint16_t kXInputRightShoulder = 0x0200;
constexpr uint16_t kXInputA = 0x1000;
constexpr uint16_t kXInputB = 0x2000;
constexpr uint16_t kXInputX = 0x4000;
constexpr uint16_t kXInputY = 0x8000;

enum class ObjectKind { DirectInput, Device };

struct DirectInputObject {
    ObjectKind kind = ObjectKind::DirectInput;
    uint32_t references = 1;
    bool wide = false;
    bool acquired = false;
    uint32_t cooperativeFlags = 0;
    uint32_t dataSize = 272;
};

struct XInputState {
    uint32_t packet;
    uint16_t buttons;
    uint8_t leftTrigger;
    uint8_t rightTrigger;
    int16_t thumbLX;
    int16_t thumbLY;
    int16_t thumbRX;
    int16_t thumbRY;
};

struct JoystickState2 {
    int32_t axes[6]{};
    int32_t sliders[2]{};
    uint32_t pov[4]{0xffffffffU, 0xffffffffU, 0xffffffffU, 0xffffffffU};
    uint8_t buttons[128]{};
    int32_t velocity[8]{};
    int32_t acceleration[8]{};
    int32_t force[8]{};
};

std::mutex g_objectsMutex;
std::unordered_map<uint64_t, DirectInputObject> g_objects;
std::once_flag g_vtableOnce;
uint64_t g_directInputVtable = 0;
uint64_t g_directInputDeviceVtable = 0;

bool readGuest(uint64_t address, void* output, size_t size) {
    const X64GuestMemory* memory = activeGuestMemory();
    if (memory == nullptr || memory->data == nullptr || address < memory->base ||
        address - memory->base > memory->size ||
        size > memory->size - static_cast<size_t>(address - memory->base))
        return false;
    std::memcpy(output, memory->data + (address - memory->base), size);
    return true;
}

bool writeGuest(uint64_t address, const void* input, size_t size) {
    const X64GuestMemory* memory = activeGuestMemory();
    if (memory == nullptr || memory->data == nullptr || address < memory->base ||
        address - memory->base > memory->size ||
        size > memory->size - static_cast<size_t>(address - memory->base))
        return false;
    std::memcpy(memory->data + (address - memory->base), input, size);
    return true;
}

void* allocateGuest(size_t size) {
    if (activeGuestMemory() == nullptr) return nullptr;
    return rottr_VirtualAlloc(nullptr, size, ROTTR_MEM_RESERVE | ROTTR_MEM_COMMIT,
                              ROTTR_PAGE_READWRITE);
}

bool guidEquals(uint64_t address, const std::array<uint8_t, 16>& expected) {
    std::array<uint8_t, 16> actual{};
    return readGuest(address, actual.data(), actual.size()) &&
           actual == expected;
}

constexpr std::array<uint8_t, 16> kIidUnknown = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46};
constexpr std::array<uint8_t, 16> kIidDirectInput8A = {
    0x31, 0x80, 0x79, 0xbf, 0x3a, 0x48, 0xa2, 0x4d,
    0xaa, 0x99, 0x5d, 0x64, 0xed, 0x36, 0x97, 0x00};
constexpr std::array<uint8_t, 16> kIidDirectInput8W = {
    0x32, 0x80, 0x79, 0xbf, 0x3a, 0x48, 0xa2, 0x4d,
    0xaa, 0x99, 0x5d, 0x64, 0xed, 0x36, 0x97, 0x00};
constexpr std::array<uint8_t, 16> kIidDevice8A = {
    0x80, 0x10, 0xd4, 0x54, 0x15, 0xdc, 0x33, 0x48,
    0xa4, 0x1b, 0x74, 0x8f, 0x73, 0xa3, 0x81, 0x79};
constexpr std::array<uint8_t, 16> kIidDevice8W = {
    0x81, 0x10, 0xd4, 0x54, 0x15, 0xdc, 0x33, 0x48,
    0xa4, 0x1b, 0x74, 0x8f, 0x73, 0xa3, 0x81, 0x79};
constexpr std::array<uint8_t, 16> kGuidJoystick = {
    0x70, 0x2b, 0x1d, 0x6f, 0xa0, 0xd5, 0xcf, 0x11,
    0xbf, 0xc7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00};

#define DI_COM_ARGS \
    uint64_t self, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, \
    uint64_t a5, uint64_t a6, uint64_t a7, uint64_t a8, uint64_t a9, \
    uint64_t a10, uint64_t a11, uint64_t a12, uint64_t a13, uint64_t a14, \
    uint64_t a15, uint64_t xmm0, uint64_t xmm1, uint64_t xmm2, uint64_t xmm3

uint64_t createVtable(const std::vector<HostComProc>& methods,
                      const char* interfaceName) {
    std::vector<uint64_t> slots;
    slots.reserve(methods.size());
    for (size_t i = 0; i < methods.size(); ++i) {
        char name[96];
        std::snprintf(name, sizeof(name), "%s::slot%zu", interfaceName, i);
        const uint64_t slot = addHostComCallProc(methods[i], "dinput8.dll", name);
        if (slot == 0) return 0;
        slots.push_back(slot);
    }
    auto* memory = static_cast<uint64_t*>(
            allocateGuest(slots.size() * sizeof(uint64_t)));
    if (memory == nullptr) return 0;
    std::copy(slots.begin(), slots.end(), memory);
    return reinterpret_cast<uint64_t>(memory);
}

uint64_t diNotImplemented(DI_COM_ARGS) {
    (void)self; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    (void)a6; (void)a7; (void)a8; (void)a9; (void)a10; (void)a11;
    (void)a12; (void)a13; (void)a14; (void)a15;
    (void)xmm0; (void)xmm1; (void)xmm2; (void)xmm3;
    rottrUnimplemented("dinput8.dll", "DirectInput method");
    return kENotImpl;
}

DirectInputObject* findObject(uint64_t self) {
    const auto it = g_objects.find(self);
    return it == g_objects.end() ? nullptr : &it->second;
}

uint64_t diQueryInterface(DI_COM_ARGS) {
    (void)a3; (void)a4; (void)a5; (void)a6; (void)a7; (void)a8;
    (void)a9; (void)a10; (void)a11; (void)a12; (void)a13; (void)a14;
    (void)a15; (void)xmm0; (void)xmm1; (void)xmm2; (void)xmm3;
    if (a1 == 0 || a2 == 0) return kEPointer;
    std::lock_guard<std::mutex> lock(g_objectsMutex);
    DirectInputObject* object = findObject(self);
    if (object == nullptr) return kENoInterface;
    const bool unknown = guidEquals(a1, kIidUnknown);
    const bool matchingInterface =
            object->kind == ObjectKind::DirectInput
                    ? (guidEquals(a1, object->wide ? kIidDirectInput8W
                                                  : kIidDirectInput8A))
                    : (guidEquals(a1, object->wide ? kIidDevice8W
                                                  : kIidDevice8A));
    if (!unknown && !matchingInterface) {
        const uint64_t nullObject = 0;
        writeGuest(a2, &nullObject, sizeof(nullObject));
        return kENoInterface;
    }
    if (!writeGuest(a2, &self, sizeof(self))) return kEPointer;
    ++object->references;
    return kSOk;
}

uint64_t diAddRef(DI_COM_ARGS) {
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6; (void)a7;
    (void)a8; (void)a9; (void)a10; (void)a11; (void)a12; (void)a13;
    (void)a14; (void)a15; (void)xmm0; (void)xmm1; (void)xmm2; (void)xmm3;
    std::lock_guard<std::mutex> lock(g_objectsMutex);
    DirectInputObject* object = findObject(self);
    return object == nullptr ? 0 : ++object->references;
}

uint64_t diRelease(DI_COM_ARGS) {
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6; (void)a7;
    (void)a8; (void)a9; (void)a10; (void)a11; (void)a12; (void)a13;
    (void)a14; (void)a15; (void)xmm0; (void)xmm1; (void)xmm2; (void)xmm3;
    {
        std::lock_guard<std::mutex> lock(g_objectsMutex);
        const auto it = g_objects.find(self);
        if (it == g_objects.end()) return 0;
        if (it->second.references > 1) return --it->second.references;
        g_objects.erase(it);
    }
    rottr_VirtualFree(reinterpret_cast<void*>(self), 0, ROTTR_MEM_RELEASE);
    return 0;
}

uint64_t createObject(ObjectKind kind, bool wide, uint64_t vtable) {
    auto* memory = static_cast<uint64_t*>(allocateGuest(sizeof(uint64_t)));
    if (memory == nullptr) return 0;
    *memory = vtable;
    const uint64_t address = reinterpret_cast<uint64_t>(memory);
    try {
        std::lock_guard<std::mutex> lock(g_objectsMutex);
        g_objects.emplace(address,
                          DirectInputObject{kind, 1, wide, false, 0, 272});
    } catch (const std::bad_alloc&) {
        rottr_VirtualFree(memory, 0, ROTTR_MEM_RELEASE);
        return 0;
    }
    return address;
}

uint64_t diCreateDevice(DI_COM_ARGS) {
    (void)a4; (void)a5; (void)a6; (void)a7; (void)a8; (void)a9;
    (void)a10; (void)a11; (void)a12; (void)a13; (void)a14; (void)a15;
    (void)xmm0; (void)xmm1; (void)xmm2; (void)xmm3;
    if (a2 == 0) return kEPointer;
    const uint64_t nullObject = 0;
    if (!writeGuest(a2, &nullObject, sizeof(nullObject))) return kEPointer;
    if (a3 != 0) return kEInvalidArg;
    bool wide = false;
    {
        std::lock_guard<std::mutex> lock(g_objectsMutex);
        const DirectInputObject* parent = findObject(self);
        if (parent == nullptr || parent->kind != ObjectKind::DirectInput)
            return kEInvalidArg;
        wide = parent->wide;
    }
    if (!guidEquals(a1, kGuidJoystick)) return kDiErrDeviceNotReg;
    if (g_directInputDeviceVtable == 0) return kEOutOfMemory;
    const uint64_t device = createObject(ObjectKind::Device, wide,
                                         g_directInputDeviceVtable);
    if (device == 0) return kEOutOfMemory;
    if (!writeGuest(a2, &device, sizeof(device))) {
        {
            std::lock_guard<std::mutex> lock(g_objectsMutex);
            g_objects.erase(device);
        }
        rottr_VirtualFree(reinterpret_cast<void*>(device), 0, ROTTR_MEM_RELEASE);
        return kEPointer;
    }
    return kSOk;
}

uint64_t diEnumDevices(DI_COM_ARGS) {
    (void)a4;
    (void)a5; (void)a6; (void)a7; (void)a8; (void)a9; (void)a10;
    (void)a11; (void)a12; (void)a13; (void)a14; (void)a15;
    (void)xmm0; (void)xmm1; (void)xmm2; (void)xmm3;
    if (a2 == 0) return kEPointer;
    if (a1 != 0 && a1 != 4 && a1 != 0x14 && a1 != 0x15 && a1 != 0x16)
        return kSOk;
    const X64GuestMemory* memory = activeGuestMemory();
    rottr_cpu* cpu = activeGuestCpu();
    if (memory == nullptr || cpu == nullptr) return kEInvalidArg;
    DirectInputObject object;
    {
        std::lock_guard<std::mutex> lock(g_objectsMutex);
        const DirectInputObject* found = findObject(self);
        if (found == nullptr || found->kind != ObjectKind::DirectInput)
            return kEInvalidArg;
        object = *found;
    }
    const size_t structureSize = object.wide ? 1100 : 580;
    auto* instance = static_cast<uint8_t*>(allocateGuest(structureSize));
    if (instance == nullptr) return kEOutOfMemory;
    std::memset(instance, 0, structureSize);
    const uint32_t size = static_cast<uint32_t>(structureSize);
    std::memcpy(instance, &size, sizeof(size));
    std::memcpy(instance + 4, kGuidJoystick.data(), kGuidJoystick.size());
    std::memcpy(instance + 20, kGuidJoystick.data(), kGuidJoystick.size());
    const uint32_t type = 0x15;
    std::memcpy(instance + 36, &type, sizeof(type));
    const char* names[] = {"ROTTR Game Controller", "ROTTR Game Controller"};
    for (size_t i = 0; i < 2; ++i) {
        const size_t offset = 40 + i * (object.wide ? 520 : 260);
        if (object.wide) {
            auto* target = reinterpret_cast<uint16_t*>(instance + offset);
            for (size_t j = 0; names[i][j] != '\0'; ++j)
                target[j] = static_cast<uint8_t>(names[i][j]);
        } else {
            std::memcpy(instance + offset, names[i],
                        std::strlen(names[i]) + 1);
        }
    }
    const uint64_t callbackArgs[2] = {
        reinterpret_cast<uint64_t>(instance), a3
    };
    uint64_t callbackResult = 0;
    const bool called = callGuestProcArgs(a2, *cpu, *memory, callbackArgs, 2,
                                          callbackResult);
    rottr_VirtualFree(instance, 0, ROTTR_MEM_RELEASE);
    return called ? kSOk : kEInvalidArg;
}

uint64_t diGetDeviceStatus(DI_COM_ARGS) {
    (void)a2; (void)a3; (void)a4; (void)a5; (void)a6; (void)a7; (void)a8;
    (void)a9; (void)a10; (void)a11; (void)a12; (void)a13; (void)a14;
    (void)a15; (void)xmm0; (void)xmm1; (void)xmm2; (void)xmm3;
    {
        std::lock_guard<std::mutex> lock(g_objectsMutex);
        const DirectInputObject* object = findObject(self);
        if (object == nullptr || object->kind != ObjectKind::DirectInput)
            return kEInvalidArg;
    }
    return guidEquals(a1, kGuidJoystick) ? kSOk : kDiErrDeviceNotReg;
}

uint64_t diInitialize(DI_COM_ARGS) {
    (void)a1; (void)a4; (void)a5; (void)a6; (void)a7;
    (void)a8; (void)a9; (void)a10; (void)a11; (void)a12; (void)a13;
    (void)a14; (void)a15; (void)xmm0; (void)xmm1; (void)xmm2; (void)xmm3;
    std::lock_guard<std::mutex> lock(g_objectsMutex);
    const DirectInputObject* object = findObject(self);
    if (object == nullptr || a2 < 0x0800) return kEInvalidArg;
    if (object->kind == ObjectKind::Device &&
        !guidEquals(a3, kGuidJoystick))
        return kDiErrDeviceNotReg;
    return kSOk;
}

uint64_t diGetCapabilities(DI_COM_ARGS) {
    (void)a2; (void)a3; (void)a4; (void)a5; (void)a6; (void)a7; (void)a8;
    (void)a9; (void)a10; (void)a11; (void)a12; (void)a13; (void)a14;
    (void)a15; (void)xmm0; (void)xmm1; (void)xmm2; (void)xmm3;
    if (a1 == 0) return kEPointer;
    {
        std::lock_guard<std::mutex> lock(g_objectsMutex);
        const DirectInputObject* object = findObject(self);
        if (object == nullptr || object->kind != ObjectKind::Device)
            return kEInvalidArg;
    }
    uint32_t size = 0;
    if (!readGuest(a1, &size, sizeof(size)) || size < 44) return kEInvalidArg;
    std::array<uint32_t, 11> capabilities{
        44, 0, 0x15, 6, 10, 1, 0, 0, 0, 0, 0
    };
    if (!writeGuest(a1, capabilities.data(), sizeof(capabilities)))
        return kEPointer;
    return kSOk;
}

uint64_t diAcquire(DI_COM_ARGS) {
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6; (void)a7;
    (void)a8; (void)a9; (void)a10; (void)a11; (void)a12; (void)a13;
    (void)a14; (void)a15; (void)xmm0; (void)xmm1; (void)xmm2; (void)xmm3;
    std::lock_guard<std::mutex> lock(g_objectsMutex);
    DirectInputObject* object = findObject(self);
    if (object == nullptr || object->kind != ObjectKind::Device)
        return kEInvalidArg;
    object->acquired = true;
    return kSOk;
}

uint64_t diUnacquire(DI_COM_ARGS) {
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6; (void)a7;
    (void)a8; (void)a9; (void)a10; (void)a11; (void)a12; (void)a13;
    (void)a14; (void)a15; (void)xmm0; (void)xmm1; (void)xmm2; (void)xmm3;
    std::lock_guard<std::mutex> lock(g_objectsMutex);
    DirectInputObject* object = findObject(self);
    if (object == nullptr || object->kind != ObjectKind::Device)
        return kEInvalidArg;
    object->acquired = false;
    return kSOk;
}

bool getXInputState(XInputState& state) {
    uint64_t address = resolveHostExport("xinput1_4.dll", "XInputGetState",
                                         0, false);
    if (address == 0)
        address = resolveHostExport("xinput9_1_0.dll", "XInputGetState",
                                    0, false);
    const X64GuestMemory* memory = activeGuestMemory();
    if (address == 0 || memory == nullptr) return false;
    void* buffer = allocateGuest(sizeof(XInputState));
    if (buffer == nullptr) return false;
    using XInputGetStateProc = uint64_t (*)(uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t);
    auto proc = reinterpret_cast<XInputGetStateProc>(address);
    const uint64_t result = proc(0, reinterpret_cast<uint64_t>(buffer),
                                 0, 0, 0, 0, 0, 0);
    const bool copied = result == 0 &&
            readGuest(reinterpret_cast<uint64_t>(buffer), &state, sizeof(state));
    rottr_VirtualFree(buffer, 0, ROTTR_MEM_RELEASE);
    return copied;
}

int32_t axisValue(int16_t value) {
    return std::clamp(static_cast<int32_t>(value) + 32768, 0, 65535);
}

int32_t axisValue(int32_t value) {
    return std::clamp(value + 32768, 0, 65535);
}

uint32_t povValue(uint16_t buttons) {
    const bool up = (buttons & kXInputDpadUp) != 0;
    const bool down = (buttons & kXInputDpadDown) != 0;
    const bool left = (buttons & kXInputDpadLeft) != 0;
    const bool right = (buttons & kXInputDpadRight) != 0;
    if ((up && down) || (left && right) || (!up && !down && !left && !right))
        return 0xffffffffU;
    if (up) return left ? 31500U : (right ? 4500U : 0U);
    if (down) return left ? 22500U : (right ? 13500U : 18000U);
    return left ? 27000U : 9000U;
}

uint64_t diGetDeviceState(DI_COM_ARGS) {
    (void)a3; (void)a4; (void)a5; (void)a6; (void)a7; (void)a8; (void)a9;
    (void)a10; (void)a11; (void)a12; (void)a13; (void)a14; (void)a15;
    (void)xmm0; (void)xmm1; (void)xmm2; (void)xmm3;
    if (a2 == 0) return kEPointer;
    DirectInputObject object;
    {
        std::lock_guard<std::mutex> lock(g_objectsMutex);
        const DirectInputObject* found = findObject(self);
        if (found == nullptr || found->kind != ObjectKind::Device)
            return kEInvalidArg;
        object = *found;
    }
    if (!object.acquired) return kDiErrNotAcquired;
    if (a1 != object.dataSize || a1 < 80 || a1 > 4096)
        return kEInvalidArg;
    XInputState input{};
    if (!getXInputState(input)) return kDiErrInputLost;
    JoystickState2 state;
    state.axes[0] = axisValue(input.thumbLX);
    state.axes[1] = axisValue(-static_cast<int32_t>(input.thumbLY));
    state.axes[2] = static_cast<int32_t>(input.leftTrigger) * 257;
    state.axes[3] = axisValue(input.thumbRX);
    state.axes[4] = axisValue(-static_cast<int32_t>(input.thumbRY));
    state.axes[5] = static_cast<int32_t>(input.rightTrigger) * 257;
    state.pov[0] = povValue(input.buttons);
    const uint16_t buttonMap[10] = {
        kXInputA, kXInputB, kXInputX, kXInputY, kXInputLeftShoulder,
        kXInputRightShoulder, kXInputBack, kXInputStart,
        kXInputLeftThumb, kXInputRightThumb
    };
    for (size_t i = 0; i < std::size(buttonMap); ++i)
        state.buttons[i] = (input.buttons & buttonMap[i]) != 0 ? 0x80 : 0;
    if (a1 > sizeof(state)) return kEInvalidArg;
    return writeGuest(a2, &state, static_cast<size_t>(a1)) ? kSOk : kEPointer;
}

uint64_t diSetDataFormat(DI_COM_ARGS) {
    (void)a2; (void)a3; (void)a4; (void)a5; (void)a6; (void)a7; (void)a8;
    (void)a9; (void)a10; (void)a11; (void)a12; (void)a13; (void)a14;
    (void)a15; (void)xmm0; (void)xmm1; (void)xmm2; (void)xmm3;
    if (a1 == 0) return kEPointer;
    std::array<uint32_t, 5> format{};
    uint64_t objectsAddress = 0;
    if (!readGuest(a1, format.data(), sizeof(format)) ||
        !readGuest(a1 + 24, &objectsAddress, sizeof(objectsAddress)) ||
        format[0] != 32 || format[1] != 24 || objectsAddress == 0)
        return kEInvalidArg;
    const uint32_t expectedCount =
            format[3] == 80 ? 44U :
            format[3] == sizeof(JoystickState2) ? 164U : 0U;
    if (expectedCount == 0 || format[4] != expectedCount)
        return kEInvalidArg;
    std::set<uint32_t> expectedOffsets;
    for (uint32_t offset = 0; offset < 32; offset += 4)
        expectedOffsets.insert(offset);
    for (uint32_t offset = 32; offset < 48; offset += 4)
        expectedOffsets.insert(offset);
    const uint32_t buttonCount = format[3] == 80 ? 32U : 128U;
    for (uint32_t offset = 48; offset < 48 + buttonCount; ++offset)
        expectedOffsets.insert(offset);
    if (format[3] == sizeof(JoystickState2)) {
        for (uint32_t offset = 176; offset < 272; offset += 4)
            expectedOffsets.insert(offset);
    }
    if (expectedOffsets.size() != expectedCount) return kEInvalidArg;
    std::set<uint32_t> suppliedOffsets;
    for (uint32_t i = 0; i < expectedCount; ++i) {
        uint32_t objectOffset = 0;
        if (!readGuest(objectsAddress + static_cast<uint64_t>(i) * 24 + 8,
                       &objectOffset, sizeof(objectOffset)))
            return kEInvalidArg;
        if (expectedOffsets.find(objectOffset) == expectedOffsets.end() ||
            !suppliedOffsets.insert(objectOffset).second)
            return kEInvalidArg;
    }
    if (suppliedOffsets != expectedOffsets) return kEInvalidArg;
    std::lock_guard<std::mutex> lock(g_objectsMutex);
    DirectInputObject* object = findObject(self);
    if (object == nullptr || object->kind != ObjectKind::Device)
        return kEInvalidArg;
    object->dataSize = format[3];
    return kSOk;
}

uint64_t diSetCooperativeLevel(DI_COM_ARGS) {
    (void)a2; (void)a3; (void)a4; (void)a5; (void)a6; (void)a7; (void)a8;
    (void)a9; (void)a10; (void)a11; (void)a12; (void)a13; (void)a14;
    (void)a15; (void)xmm0; (void)xmm1; (void)xmm2; (void)xmm3;
    constexpr uint64_t kExclusive = 0x1;
    constexpr uint64_t kNonExclusive = 0x2;
    constexpr uint64_t kForeground = 0x4;
    constexpr uint64_t kBackground = 0x8;
    constexpr uint64_t kNoWinKey = 0x10;
    if (a1 == 0 || (a2 & ~(kExclusive | kNonExclusive | kForeground |
                           kBackground | kNoWinKey)) != 0 ||
        ((a2 & kExclusive) != 0) == ((a2 & kNonExclusive) != 0) ||
        ((a2 & kForeground) != 0) == ((a2 & kBackground) != 0))
        return kEInvalidArg;
    std::lock_guard<std::mutex> lock(g_objectsMutex);
    DirectInputObject* object = findObject(self);
    if (object == nullptr || object->kind != ObjectKind::Device)
        return kEInvalidArg;
    object->cooperativeFlags = static_cast<uint32_t>(a2);
    return kSOk;
}

uint64_t diPoll(DI_COM_ARGS) {
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6; (void)a7;
    (void)a8; (void)a9; (void)a10; (void)a11; (void)a12; (void)a13;
    (void)a14; (void)a15; (void)xmm0; (void)xmm1; (void)xmm2; (void)xmm3;
    std::lock_guard<std::mutex> lock(g_objectsMutex);
    const DirectInputObject* object = findObject(self);
    if (object == nullptr || object->kind != ObjectKind::Device)
        return kEInvalidArg;
    return object->acquired ? kSOk : kDiErrNotAcquired;
}

void ensureVtables() {
    std::call_once(g_vtableOnce, [] {
        g_directInputVtable = createVtable({
            &diQueryInterface, &diAddRef, &diRelease, &diCreateDevice,
            &diEnumDevices, &diGetDeviceStatus, &diNotImplemented,
            &diInitialize, &diNotImplemented, &diNotImplemented,
            &diNotImplemented
        }, "IDirectInput8A");
        std::vector<HostComProc> deviceMethods(32, &diNotImplemented);
        deviceMethods[0] = &diQueryInterface;
        deviceMethods[1] = &diAddRef;
        deviceMethods[2] = &diRelease;
        deviceMethods[3] = &diGetCapabilities;
        deviceMethods[7] = &diAcquire;
        deviceMethods[8] = &diUnacquire;
        deviceMethods[9] = &diGetDeviceState;
        deviceMethods[11] = &diSetDataFormat;
        deviceMethods[13] = &diSetCooperativeLevel;
        deviceMethods[17] = &diInitialize;
        deviceMethods[25] = &diPoll;
        g_directInputDeviceVtable =
                createVtable(deviceMethods, "IDirectInputDevice8A");
    });
}

}  // namespace

extern "C" uint64_t host_DirectInput8Create(
        uint64_t, uint64_t version, uint64_t iid, uint64_t output,
        uint64_t outer, uint64_t, uint64_t, uint64_t) {
    if (output == 0) return kEPointer;
    const uint64_t nullObject = 0;
    if (!writeGuest(output, &nullObject, sizeof(nullObject))) return kEPointer;
    if (version < 0x0800 || iid == 0 || outer != 0)
        return kEInvalidArg;
    const bool wide = guidEquals(iid, kIidDirectInput8W);
    if (!wide && !guidEquals(iid, kIidDirectInput8A) &&
        !guidEquals(iid, kIidUnknown))
        return kENoInterface;
    ensureVtables();
    if (g_directInputVtable == 0 || g_directInputDeviceVtable == 0)
        return kEOutOfMemory;
    const uint64_t object = createObject(ObjectKind::DirectInput, wide,
                                         g_directInputVtable);
    if (object == 0) return kEOutOfMemory;
    if (!writeGuest(output, &object, sizeof(object))) {
        {
            std::lock_guard<std::mutex> lock(g_objectsMutex);
            g_objects.erase(object);
        }
        rottr_VirtualFree(reinterpret_cast<void*>(object), 0, ROTTR_MEM_RELEASE);
        return kEPointer;
    }
    return kSOk;
}

}  // namespace rottr
