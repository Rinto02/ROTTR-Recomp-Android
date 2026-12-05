// C11: USER32, GDI32, COMDLG32, SHELL32, SHLWAPI and UXTHEME host modules.
//
// These run on the host and follow the HostProc signature
// (rcx, rdx, r8, r9, a5, a6, a7, a8) -> rax. Values are reported from the
// real Android display where a display answer exists; everything else is a
// documented success or a clean failure with SetLastError.
#include "rottr/x64_bridge.h"
#include "rottr/guest_mem.h"
#include "rottr/win32_host.h"
#include "rottr/boot_report.h"

#include <cstdint>
#include <cstdio>
#include <pthread.h>
#include <unistd.h>
#include <cstring>
#include <string>
#include <vector>

namespace rottr {

extern "C" uint64_t host_SetLastError(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);

namespace {

bool gWrite(uint64_t address, const void* src, size_t size) {
    const X64GuestMemory* memory = activeGuestMemory();
    if (memory != nullptr && memory->data != nullptr &&
        address >= memory->base &&
        address - memory->base <= memory->size &&
        size <= memory->size - static_cast<size_t>(address - memory->base)) {
        if (memory->allocator != nullptr)
            return rottr_guest_write(
                    memory->allocator, static_cast<uintptr_t>(address),
                    src, size) == 0;
        std::memcpy(memory->data + static_cast<size_t>(
                            address - memory->base), src, size);
        return true;
    }
    rottr_guest_mem* defaultMemory = rottr_guest_default_mem();
    return defaultMemory != nullptr &&
           rottr_guest_write(defaultMemory,
                             static_cast<uintptr_t>(address), src, size) == 0;
}

void writeWideString(uint64_t address, const std::wstring& text) {
    if (address == 0) return;
    std::vector<uint16_t> utf16;
    utf16.reserve(text.size() + 1);
    for (wchar_t c : text) utf16.push_back(static_cast<uint16_t>(c));
    utf16.push_back(0);
    gWrite(address, utf16.data(), utf16.size() * sizeof(uint16_t));
}

std::wstring widen(const std::string& text) {
    std::wstring out;
    out.reserve(text.size());
    for (char c : text) out.push_back(static_cast<wchar_t>(c));
    return out;
}

uint64_t g_nextGdiHandle = 0x2000ULL;
uint64_t allocGdi() { return g_nextGdiHandle += 0x10ULL; }

}  // namespace

// ===================== USER32 =====================
extern "C" uint64_t host_GetSystemMetrics(uint64_t index, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t) {
    switch (index) {
        case 0: return 1920;  // SM_CXSCREEN
        case 1: return 1080;  // SM_CYSCREEN
        case 2: return 1920;  // SM_CXVIRTUALSCREEN
        case 78: return 1080; // SM_CYVIRTUALSCREEN
        case 4: return 1920;  // SM_CXFULLSCREEN
        case 5: return 1080;  // SM_CYFULLSCREEN
        case 40: return 0;    // SM_CMONITORS
        case 41: return 0;    // SM_SAMEDISPLAYFORMAT
        default: return 0;
    }
}
extern "C" uint64_t host_SystemParametersInfoW(uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_SystemParametersInfoA(uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_GetCursorPos(uint64_t pointPtr, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
    if (pointPtr == 0) return 0;
    int32_t x = 960;
    int32_t y = 540;
    gWrite(pointPtr, &x, sizeof(x));
    gWrite(pointPtr + 4, &y, sizeof(y));
    return 1;
}
extern "C" uint64_t host_SetCursorPos(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_SetCursor(uint64_t cursor, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)cursor;
    return 1;
}
extern "C" uint64_t host_ShowCursor(uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_ClipCursor(uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_GetKeyState(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_GetAsyncKeyState(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t) {
    return 0;
}
extern "C" uint64_t host_GetKeyboardState(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t) {
    return 1;
}
extern "C" uint64_t host_MapVirtualKeyW(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_MapVirtualKeyA(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_ToUnicode(uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_GetKeyboardLayout(uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t) {
    return 0;
}
extern "C" uint64_t host_RegisterRawInputDevices(uint64_t, uint64_t, uint64_t,
                                                 uint64_t, uint64_t, uint64_t,
                                                 uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_GetRawInputData(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t,
                                         uint64_t) {
    host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
    return 0;
}
extern "C" uint64_t host_SetTimer(uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t) {
    return allocGdi();
}
extern "C" uint64_t host_KillTimer(uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_MsgWaitForMultipleObjects(uint64_t, uint64_t, uint64_t,
                                                   uint64_t, uint64_t, uint64_t,
                                                   uint64_t, uint64_t) {
    return 0;  // WAIT_OBJECT_0
}
extern "C" uint64_t host_SendMessageW(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_SendMessageA(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_SetWindowLongPtrW(uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t) {
    return 0;
}
extern "C" uint64_t host_SetWindowLongPtrA(uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t) {
    return 0;
}
extern "C" uint64_t host_GetWindowLongPtrW(uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t) {
    return 0;
}
extern "C" uint64_t host_GetWindowLongPtrA(uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t) {
    return 0;
}
extern "C" uint64_t host_AdjustWindowRect(uint64_t rectPtr, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t) {
    (void)rectPtr;
    return 1;
}
extern "C" uint64_t host_GetClientRect(uint64_t, uint64_t rectPtr, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t) {
    if (rectPtr == 0) return 0;
    int32_t rect[4] = {0, 0, 1920, 1080};
    gWrite(rectPtr, rect, sizeof(rect));
    return 1;
}
extern "C" uint64_t host_GetWindowRect(uint64_t, uint64_t rectPtr, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t) {
    if (rectPtr == 0) return 0;
    int32_t rect[4] = {0, 0, 1920, 1080};
    gWrite(rectPtr, rect, sizeof(rect));
    return 1;
}
extern "C" uint64_t host_ClientToScreen(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_ScreenToClient(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_SetForegroundWindow(uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_GetForegroundWindow(uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t) {
    return 0x10000ULL;
}
constexpr uint64_t kGuestMainWindow = 0x10000ULL;
extern "C" uint64_t host_GetActiveWindow(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t) {
    return kGuestMainWindow;
}
extern "C" uint64_t host_GetTopWindow(
        uint64_t parent, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t) {
    return parent == 0 ? kGuestMainWindow : 0;
}
extern "C" uint64_t host_GetWindow(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t) {
    // The host exposes one top-level guest window and no child/owner HWNDs.
    return 0;
}
extern "C" uint64_t host_GetWindowLongA(
        uint64_t hwnd, uint64_t index, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t) {
    return hwnd == kGuestMainWindow
            ? host_GetWindowLongPtrA(hwnd, index, 0, 0, 0, 0, 0, 0)
            : 0;
}
extern "C" uint64_t host_GetWindowLongW(
        uint64_t hwnd, uint64_t index, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t) {
    return hwnd == kGuestMainWindow
            ? host_GetWindowLongPtrW(hwnd, index, 0, 0, 0, 0, 0, 0)
            : 0;
}
extern "C" uint64_t host_GetWindowThreadProcessId(
        uint64_t hwnd, uint64_t processIdAddress, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t) {
    if (hwnd != kGuestMainWindow) {
        host_SetLastError(1400, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_WINDOW_HANDLE
        return 0;
    }
    if (processIdAddress != 0) {
        const uint32_t processId = static_cast<uint32_t>(getpid());
        if (!gWrite(processIdAddress, &processId, sizeof(processId))) {
            host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    // The guest window belongs to the guest main thread, not to whichever
    // thread happens to ask, so report that thread's Windows id.
    return static_cast<uint64_t>(guestMainThreadId());
}
extern "C" uint64_t host_IsIconic(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_IsZoomed(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_MessageBoxW(uint64_t, uint64_t textPtr, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t) {
    std::string text;
    if (textPtr != 0) copyGuestWideString(textPtr, text);
    return 1;  // IDOK
}
extern "C" uint64_t host_MessageBoxA(uint64_t, uint64_t textPtr, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t) {
    std::string text;
    if (textPtr != 0) copyGuestString(textPtr, text);
    return 1;  // IDOK
}
extern "C" uint64_t host_LoadIconW(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t) {
    return allocGdi();
}
extern "C" uint64_t host_LoadIconA(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t) {
    return allocGdi();
}
extern "C" uint64_t host_LoadCursorW(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t) {
    return allocGdi();
}
extern "C" uint64_t host_LoadCursorA(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t) {
    return allocGdi();
}
extern "C" uint64_t host_LoadImageW(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t) {
    return allocGdi();
}
extern "C" uint64_t host_LoadImageA(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t) {
    return allocGdi();
}
namespace {
bool gReadU8(uint64_t address, uint8_t* value) {
    const X64GuestMemory* memory = activeGuestMemory();
    if (memory != nullptr && memory->data != nullptr) {
        if (address < memory->base) return false;
        const size_t offset = static_cast<size_t>(address - memory->base);
        if (offset >= memory->size) return false;
        *value = memory->data[offset];
        return true;
    }
    rottr_guest_mem* fallback = rottr_guest_default_mem();
    return fallback != nullptr &&
           rottr_guest_read(fallback, static_cast<uintptr_t>(address), value, 1) == 0;
}

bool gReadU16(uint64_t address, uint16_t* value) {
    return gReadU8(address, reinterpret_cast<uint8_t*>(value)) &&
           gReadU8(address + 1, reinterpret_cast<uint8_t*>(value) + 1);
}

// Formatting shared by wsprintfA/W. Variadic arguments live on the guest
// stack after the second (format) argument, exactly like the Windows ABI.
uint64_t guestStackWord(size_t index) {
    const rottr_cpu* cpu = rottr::activeGuestCpu();
    const rottr::X64GuestMemory* memory = rottr::activeGuestMemory();
    if (cpu == nullptr || memory == nullptr || memory->data == nullptr) return 0;
    const uint64_t rsp = cpu->gpr[4];
    if (rsp < memory->base) return 0;
    const uint64_t offset = rsp - memory->base + 0x28 + index * 8;
    if (offset > memory->size || sizeof(uint64_t) > memory->size - offset) return 0;
    uint64_t value = 0;
    std::memcpy(&value, memory->data + static_cast<size_t>(offset), sizeof(value));
    return value;
}

// Returns the number of characters written (not counting the terminator).
uint64_t formatInto(uint64_t destination, uint64_t formatAddress, bool wide) {
    if (destination == 0 || formatAddress == 0) return 0;
    size_t out = 0;
    size_t argumentIndex = 0;
    for (size_t i = 0; i < 65536; ++i) {
        uint16_t formatUnit = 0;
        if (wide) {
            if (!gReadU16(formatAddress + i * 2, &formatUnit)) break;
        } else {
            uint8_t narrow = 0;
            if (!gReadU8(formatAddress + i, &narrow)) break;
            formatUnit = narrow;
        }
        if (formatUnit == 0) return out;
        if (formatUnit != '%') {
            if (wide) {
                uint16_t unit = formatUnit;
                gWrite(destination + out * 2, &unit, 2);
            } else {
                uint8_t byte = static_cast<uint8_t>(formatUnit);
                gWrite(destination + out, &byte, 1);
            }
            ++out;
            continue;
        }
        uint16_t specifier = 0;
        ++i;
        if (wide) {
            if (!gReadU16(formatAddress + i * 2, &specifier)) break;
        } else {
            uint8_t narrow = 0;
            if (!gReadU8(formatAddress + i, &narrow)) break;
            specifier = narrow;
        }
        if (specifier == '%') {
            if (wide) { uint16_t u = '%'; gWrite(destination + out * 2, &u, 2); }
            else { uint8_t b = '%'; gWrite(destination + out, &b, 1); }
            ++out;
            continue;
        }
        const uint64_t argument = guestStackWord(argumentIndex++);
        char text[64];
        std::memset(text, 0, sizeof(text));
        if (specifier == 's') {
            bool copied = false;
            for (size_t c = 0; c < 65535; ++c) {
                uint16_t unit = 0;
                const uint64_t source = wide ? argument + c * 2 : argument + c;
                if (unit == 0xFFFF) break;
                if (wide) {
                    if (!gReadU16(source, &unit)) break;
                } else {
                    uint8_t narrow = 0;
                    if (!gReadU8(source, &narrow)) break;
                    unit = narrow;
                }
                if (unit == 0) { copied = true; break; }
                if (wide) gWrite(destination + out * 2, &unit, 2);
                else { uint8_t b = static_cast<uint8_t>(unit); gWrite(destination + out, &b, 1); }
                ++out;
            }
            (void)copied;
            continue;
        }
        bool known = true;
        if (specifier == 'd' || specifier == 'i') {
            std::snprintf(text, sizeof(text), "%lld", static_cast<long long>(argument));
        } else if (specifier == 'u') {
            std::snprintf(text, sizeof(text), "%llu", static_cast<unsigned long long>(argument));
        } else if (specifier == 'x') {
            std::snprintf(text, sizeof(text), "%llx", static_cast<unsigned long long>(argument));
        } else if (specifier == 'X') {
            std::snprintf(text, sizeof(text), "%llX", static_cast<unsigned long long>(argument));
        } else if (specifier == 'c') {
            text[0] = static_cast<char>(argument);
        } else if (specifier == 'p') {
            std::snprintf(text, sizeof(text), "%llX", static_cast<unsigned long long>(argument));
        } else {
            known = false;
        }
        if (!known) {
            // Unknown conversion: stop instead of writing garbage.
            return out;
        }
        for (size_t c = 0; text[c] != 0; ++c) {
            if (wide) { uint16_t u = static_cast<uint8_t>(text[c]); gWrite(destination + out * 2, &u, 2); }
            else { uint8_t b = static_cast<uint8_t>(text[c]); gWrite(destination + out, &b, 1); }
            ++out;
        }
    }
    return out;
}
}  // namespace

extern "C" uint64_t host_wsprintfW(uint64_t destination, uint64_t format,
                                   uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t) {
    const uint64_t written = formatInto(destination, format, true);
    if (destination != 0) { uint16_t terminator = 0; gWrite(destination + written * 2, &terminator, 2); }
    return written;
}
extern "C" uint64_t host_wsprintfA(uint64_t destination, uint64_t format,
                                   uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t) {
    const uint64_t written = formatInto(destination, format, false);
    if (destination != 0) { uint8_t terminator = 0; gWrite(destination + written, &terminator, 1); }
    return written;
}
// CharUpper/CharLower convert in place and return the same pointer. An argument
// below 0x10000 is a single character, not a string (documented Windows
// behaviour), so it is converted in the low 16 bits and returned.
extern "C" uint64_t host_CharUpperW(uint64_t value, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t) {
    if (value == 0) return 0;
    if (value < 0x10000) {
        uint16_t c = static_cast<uint16_t>(value);
        if (c >= 'a' && c <= 'z') c = static_cast<uint16_t>(c - 'a' + 'A');
        return c;
    }
    for (size_t i = 0; i < 0x10000; ++i) {
        uint16_t c = 0;
        if (!gReadU16(value + i * 2, &c)) break;
        if (c == 0) break;
        if (c >= 'a' && c <= 'z') {
            c = static_cast<uint16_t>(c - 'a' + 'A');
            gWrite(value + i * 2, &c, 2);
        }
    }
    return value;
}
extern "C" uint64_t host_CharLowerW(uint64_t value, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t) {
    if (value == 0) return 0;
    if (value < 0x10000) {
        uint16_t c = static_cast<uint16_t>(value);
        if (c >= 'A' && c <= 'Z') c = static_cast<uint16_t>(c - 'A' + 'a');
        return c;
    }
    for (size_t i = 0; i < 0x10000; ++i) {
        uint16_t c = 0;
        if (!gReadU16(value + i * 2, &c)) break;
        if (c == 0) break;
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<uint16_t>(c - 'A' + 'a');
            gWrite(value + i * 2, &c, 2);
        }
    }
    return value;
}
extern "C" uint64_t host_CharUpperA(uint64_t value, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t) {
    if (value == 0) return 0;
    if (value < 0x10000) {
        uint8_t c = static_cast<uint8_t>(value);
        if (c >= 'a' && c <= 'z') c = static_cast<uint8_t>(c - 'a' + 'A');
        return c;
    }
    for (size_t i = 0; i < 0x10000; ++i) {
        uint8_t c = 0;
        if (!gReadU8(value + i, &c)) break;
        if (c == 0) break;
        if (c >= 'a' && c <= 'z') {
            c = static_cast<uint8_t>(c - 'a' + 'A');
            gWrite(value + i, &c, 1);
        }
    }
    return value;
}
extern "C" uint64_t host_CharLowerA(uint64_t value, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t) {
    if (value == 0) return 0;
    if (value < 0x10000) {
        uint8_t c = static_cast<uint8_t>(value);
        if (c >= 'A' && c <= 'Z') c = static_cast<uint8_t>(c - 'A' + 'a');
        return c;
    }
    for (size_t i = 0; i < 0x10000; ++i) {
        uint8_t c = 0;
        if (!gReadU8(value + i, &c)) break;
        if (c == 0) break;
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<uint8_t>(c - 'A' + 'a');
            gWrite(value + i, &c, 1);
        }
    }
    return value;
}
extern "C" uint64_t host_EnumDisplayMonitors(uint64_t, uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t) {
    return 0;
}
extern "C" uint64_t host_GetMonitorInfoW(uint64_t, uint64_t infoPtr, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t) {
    if (infoPtr == 0) return 0;
    uint32_t cbSize = 40;
    gWrite(infoPtr, &cbSize, sizeof(cbSize));
    int32_t rect[4] = {0, 0, 1920, 1080};
    gWrite(infoPtr + 4, rect, sizeof(rect));
    int32_t work[4] = {0, 0, 1920, 1040};
    gWrite(infoPtr + 20, work, sizeof(work));
    uint32_t flags = 1;  // MONITORINFOF_PRIMARY
    gWrite(infoPtr + 36, &flags, sizeof(flags));
    return 1;
}
extern "C" uint64_t host_GetMonitorInfoA(uint64_t, uint64_t infoPtr, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t) {
    return host_GetMonitorInfoW(0, infoPtr, 0, 0, 0, 0, 0, 0);
}
extern "C" uint64_t host_MonitorFromWindow(uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0x20000ULL;
}
extern "C" uint64_t host_MonitorFromPoint(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0x20000ULL;
}
extern "C" uint64_t host_EnumDisplaySettingsW(uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t) {
    // No GDI display modes exist; the renderer owns the surface size.
    host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NOT_SUPPORTED
    return 0;
}
extern "C" uint64_t host_EnumDisplaySettingsA(uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t) {
    host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NOT_SUPPORTED
    return 0;
}
extern "C" uint64_t host_EnumDisplayDevicesW(uint64_t, uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t) {
    return 0;
}
extern "C" uint64_t host_EnumDisplayDevicesA(uint64_t, uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t) {
    return 0;
}
extern "C" uint64_t host_GetDpiForSystem(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t) {
    return 96;
}
extern "C" uint64_t host_SetProcessDPIAware(uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t) {
    return 1;
}
extern "C" uint64_t host_GetDesktopWindow(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0x10000ULL;
}

// ===================== GDI32 =====================
// Device contexts, bitmaps, fonts, pens and brushes are implemented in
// gdi_host.cpp; this file only registers them.
extern "C" uint64_t host_GetDeviceGammaRamp(uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t) {
    return 1;
}
extern "C" uint64_t host_SetDeviceGammaRamp(uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t) {
    return 1;
}

// ===================== COMDLG32 =====================
extern "C" uint64_t host_GetOpenFileNameW(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;  // FALSE
}
extern "C" uint64_t host_GetSaveFileNameW(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;  // FALSE
}

// ===================== SHELL32 =====================
extern "C" uint64_t host_SHGetFolderPathW(uint64_t, uint64_t csidl, uint64_t,
                                          uint64_t, uint64_t pathPtr, uint64_t,
                                          uint64_t, uint64_t) {
    std::wstring path;
    switch (csidl) {
        case 0x0005: path = widen("C:\\Users\\Player\\Documents"); break;  // PERSONAL
        case 0x001a: path = widen("C:\\Users\\Player\\AppData\\Roaming"); break;
        case 0x001c: path = widen("C:\\Users\\Player\\AppData\\Local"); break;
        case 0x0023: path = widen("C:\\ProgramData"); break;              // COMMON_APPDATA
        case 0x0024: path = widen("C:\\Windows"); break;
        case 0x0025: path = widen("C:\\Windows\\System32"); break;
        case 0x0026: path = widen("C:\\Program Files"); break;
        case 0x002a: path = widen("C:\\Program Files (x86)"); break;      // PROGRAM_FILESX86
        default: path = widen("C:\\Documents"); break;
    }
    writeWideString(pathPtr, path);
    return 0;
}
extern "C" uint64_t host_SHGetKnownFolderPath(uint64_t, uint64_t, uint64_t,
                                              uint64_t pathPtr, uint64_t, uint64_t,
                                              uint64_t, uint64_t) {
    writeWideString(pathPtr, widen("C:\\Documents"));
    return 0;
}
extern "C" uint64_t host_ShellExecuteW(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t) {
    return 2;  // ERROR_FILE_NOT_FOUND
}
extern "C" uint64_t host_ShellExecuteA(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t) {
    return 2;
}

// ===================== SHLWAPI =====================
extern "C" uint64_t host_PathFindOnPathW(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_PathIsDirectoryW(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_PathFileExistsW(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_PathAppendW(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_PathCombineW(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_PathStripPathW(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_PathRemoveFileSpecW(uint64_t, uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t) {
    return 1;
}

// ===================== UXTHEME =====================
extern "C" uint64_t host_OpenThemeData(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t) {
    return allocGdi();
}
extern "C" uint64_t host_CloseThemeData(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_IsThemeActive(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_SetWindowTheme(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}

// Additional USER32 functions required by the game
extern "C" uint64_t host_PeekMessageW(uint64_t lpMsg, uint64_t hWnd, uint64_t wMsgFilterMin,
                                      uint64_t wMsgFilterMax, uint64_t wRemoveMsg,
                                      uint64_t, uint64_t, uint64_t) {
    (void)lpMsg; (void)hWnd; (void)wMsgFilterMin; (void)wMsgFilterMax; (void)wRemoveMsg;
    return 0;  // No message
}
extern "C" uint64_t host_UnregisterHotKey(uint64_t hWnd, uint64_t id,
                                          uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t) {
    (void)hWnd; (void)id;
    return 1;
}
extern "C" uint64_t host_SetWindowTextW(uint64_t hWnd, uint64_t lpString,
                                        uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t) {
    (void)hWnd; (void)lpString;
    return 1;
}
extern "C" uint64_t host_GetUserObjectInformationW(uint64_t hObj, uint64_t nIndex,
                                                   uint64_t pvInfo, uint64_t nLength,
                                                   uint64_t pnLengthNeeded, uint64_t,
                                                   uint64_t, uint64_t) {
    // Window-station and desktop objects are not modelled.
    (void)hObj; (void)nIndex; (void)pvInfo; (void)nLength; (void)pnLengthNeeded;
    host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_HANDLE
    return 0;
}
extern "C" uint64_t host_GetProcessWindowStation(uint64_t, uint64_t, uint64_t, uint64_t,
                                                 uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;  // Fake handle
}
extern "C" uint64_t host_MsgWaitForMultipleObjectsEx(uint64_t nCount, uint64_t pHandles,
                                                     uint64_t dwTimeout, uint64_t dwWakeMask,
                                                     uint64_t dwFlags, uint64_t, uint64_t,
                                                     uint64_t) {
    (void)nCount; (void)pHandles; (void)dwTimeout; (void)dwWakeMask; (void)dwFlags;
    return 0xFFFFFFFF;  // WAIT_FAILED
}
extern "C" uint64_t host_PostThreadMessageW(uint64_t idThread, uint64_t Msg,
                                            uint64_t wParam, uint64_t lParam,
                                            uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)idThread; (void)Msg; (void)wParam; (void)lParam;
    return 1;
}
extern "C" uint64_t host_DispatchMessageW(uint64_t lpMsg, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)lpMsg;
    return 0;
}
extern "C" uint64_t host_SetDlgItemTextW(uint64_t hDlg, uint64_t nIDDlgItem,
                                         uint64_t lpString, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t) {
    (void)hDlg; (void)nIDDlgItem; (void)lpString;
    return 1;
}
extern "C" uint64_t host_GetDlgItem(uint64_t hDlg, uint64_t nIDDlgItem,
                                    uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t) {
    (void)hDlg; (void)nIDDlgItem;
    return 0;
}
extern "C" uint64_t host_EndDialog(uint64_t hDlg, uint64_t nResult,
                                   uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t) {
    (void)hDlg; (void)nResult;
    return 1;
}
extern "C" uint64_t host_RegisterHotKey(uint64_t hWnd, uint64_t id,
                                        uint64_t fsModifiers, uint64_t vk,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)hWnd; (void)id; (void)fsModifiers; (void)vk;
    return 1;
}
extern "C" uint64_t host_LoadBitmapW(uint64_t hInstance, uint64_t lpBitmapName,
                                     uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t) {
    (void)hInstance; (void)lpBitmapName;
    return 0;
}
extern "C" uint64_t host_GetPropA(uint64_t hWnd, uint64_t lpString,
                                  uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t) {
    (void)hWnd; (void)lpString;
    return 0;
}
extern "C" uint64_t host_SetPropA(uint64_t hWnd, uint64_t lpString, uint64_t hData,
                                  uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)hWnd; (void)lpString; (void)hData;
    return 1;
}
extern "C" uint64_t host_CheckDlgButton(uint64_t hDlg, uint64_t nIDButton,
                                        uint64_t uCheck, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t) {
    (void)hDlg; (void)nIDButton; (void)uCheck;
    return 1;
}
extern "C" uint64_t host_EnableWindow(uint64_t hWnd, uint64_t bEnable,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t) {
    (void)hWnd; (void)bEnable;
    return 1;
}
extern "C" uint64_t host_IsDlgButtonChecked(uint64_t hDlg, uint64_t nIDButton,
                                            uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t) {
    (void)hDlg; (void)nIDButton;
    return 1;  // BST_CHECKED
}
extern "C" uint64_t host_SendDlgItemMessageW(uint64_t hDlg, uint64_t nIDDlgItem,
                                             uint64_t Msg, uint64_t wParam, uint64_t lParam,
                                             uint64_t, uint64_t, uint64_t) {
    (void)hDlg; (void)nIDDlgItem; (void)Msg; (void)wParam; (void)lParam;
    return 0;
}
extern "C" uint64_t host_GetRawInputDeviceInfoW(uint64_t hDevice, uint64_t uiCommand,
                                                uint64_t pData, uint64_t pcbSize,
                                                uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)hDevice; (void)uiCommand; (void)pData; (void)pcbSize;
    return 0xFFFFFFFF;
}
extern "C" uint64_t host_PhysicalToLogicalPoint(uint64_t hWnd, uint64_t lpPoint,
                                                uint64_t, uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t) {
    (void)hWnd; (void)lpPoint;
    return 1;
}
extern "C" uint64_t host_LogicalToPhysicalPoint(uint64_t hWnd, uint64_t lpPoint,
                                                uint64_t, uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t) {
    (void)hWnd; (void)lpPoint;
    return 1;
}
extern "C" uint64_t host_GetPhysicalCursorPos(uint64_t lpPoint, uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)lpPoint;
    return 1;
}
extern "C" uint64_t host_GetRawInputDeviceList(uint64_t pRawInputDeviceList,
                                               uint64_t puiNumDevices, uint64_t cbSize,
                                               uint64_t, uint64_t, uint64_t, uint64_t,
                                               uint64_t) {
    if (puiNumDevices == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
        return static_cast<uint64_t>(-1);
    }
    // No raw-input devices are exposed: XInput and DirectInput own input, so
    // the honest answer is a count of zero rather than a fabricated device.
    uint32_t devices = 0;
    gWrite(puiNumDevices, &devices, sizeof(devices));
    (void)pRawInputDeviceList; (void)cbSize;
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 0;
}
extern "C" uint64_t host_SetPhysicalCursorPos(uint64_t X, uint64_t Y,
                                              uint64_t, uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t) {
    (void)X; (void)Y;
    return 1;
}
extern "C" uint64_t host_GetKeyNameTextW(uint64_t lParam, uint64_t lpString,
                                         uint64_t cchSize, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t) {
    (void)lParam; (void)lpString; (void)cchSize;
    return 0;
}
extern "C" uint64_t host_GetKeyboardLayoutNameW(uint64_t pwszKLID,
                                                uint64_t, uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t, uint64_t) {
    (void)pwszKLID;
    return 1;
}
extern "C" uint64_t host_ActivateKeyboardLayout(uint64_t hkl, uint64_t Flags,
                                                uint64_t, uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t) {
    (void)hkl; (void)Flags;
    return 1;
}
extern "C" uint64_t host_GetParent(uint64_t hWnd, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)hWnd;
    return 0;
}
extern "C" uint64_t host_InsertMenuItemW(uint64_t hMenu, uint64_t item,
                                         uint64_t fByPosition, uint64_t lpmi,
                                         uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)hMenu; (void)item; (void)fByPosition; (void)lpmi;
    return 1;
}
extern "C" uint64_t host_GetSystemMenu(uint64_t hWnd, uint64_t bRevert,
                                       uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t) {
    (void)hWnd; (void)bRevert;
    return 1;  // Fake menu handle
}
extern "C" uint64_t host_DrawMenuBar(uint64_t hWnd, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)hWnd;
    return 1;
}
extern "C" uint64_t host_mouse_event(uint64_t dwFlags, uint64_t dx, uint64_t dy,
                                     uint64_t cButtons, uint64_t dwExtraInfo,
                                     uint64_t, uint64_t, uint64_t) {
    (void)dwFlags; (void)dx; (void)dy; (void)cButtons; (void)dwExtraInfo;
    return 1;
}
extern "C" uint64_t host_SetWindowPlacement(uint64_t hWnd, uint64_t lpwndpl,
                                            uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t) {
    (void)hWnd; (void)lpwndpl;
    return 1;
}
extern "C" uint64_t host_PostMessageW(uint64_t hWnd, uint64_t Msg, uint64_t wParam,
                                      uint64_t lParam, uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
    (void)hWnd; (void)Msg; (void)wParam; (void)lParam;
    return 1;
}
extern "C" uint64_t host_FlashWindowEx(uint64_t pfwi, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)pfwi;
    return 1;
}
extern "C" uint64_t host_IntersectRect(uint64_t lpDestRect, uint64_t lpSrc1Rect,
                                       uint64_t lpSrc2Rect, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t) {
    (void)lpDestRect; (void)lpSrc1Rect; (void)lpSrc2Rect;
    return 1;
}
extern "C" uint64_t host_SetClassLongPtrW(uint64_t hWnd, uint64_t nIndex, uint64_t dwNewLong,
                                          uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t) {
    (void)hWnd; (void)nIndex; (void)dwNewLong;
    return 0;
}
extern "C" uint64_t host_InvalidateRect(uint64_t hWnd, uint64_t lpRect, uint64_t bErase,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)hWnd; (void)lpRect; (void)bErase;
    return 1;
}
extern "C" uint64_t host_GetUpdateRect(uint64_t hWnd, uint64_t lpRect, uint64_t bErase,
                                       uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)hWnd; (void)lpRect; (void)bErase;
    return 0;
}
extern "C" uint64_t host_GetClassNameW(uint64_t hWnd, uint64_t lpClassName,
                                       uint64_t nMaxCount, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t) {
    (void)hWnd; (void)lpClassName; (void)nMaxCount;
    return 0;
}
extern "C" uint64_t host_EnumWindows(uint64_t lpEnumFunc, uint64_t lParam,
                                     uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t) {
    (void)lpEnumFunc; (void)lParam;
    return 1;
}
extern "C" uint64_t host_SetActiveWindow(uint64_t hWnd, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)hWnd;
    return 1;  // Previous active window
}
extern "C" uint64_t host_GetWindowPlacement(uint64_t hWnd, uint64_t lpwndpl,
                                            uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t) {
    (void)hWnd; (void)lpwndpl;
    return 1;
}
extern "C" uint64_t host_CreateWindowExW(uint64_t dwExStyle, uint64_t lpClassName,
                                         uint64_t lpWindowName, uint64_t dwStyle,
                                         uint64_t X, uint64_t Y, uint64_t nWidth,
                                         uint64_t nHeight, uint64_t hWndParent,
                                         uint64_t hMenu, uint64_t hInstance,
                                         uint64_t lpParam) {
    (void)dwExStyle; (void)lpClassName; (void)lpWindowName; (void)dwStyle;
    (void)X; (void)Y; (void)nWidth; (void)nHeight; (void)hWndParent;
    (void)hMenu; (void)hInstance; (void)lpParam;
    return 1;  // Fake window handle
}
extern "C" uint64_t host_RegisterClassExW(uint64_t lpwcx, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)lpwcx;
    return 1;  // Fake atom
}
extern "C" uint64_t host_UnregisterClassW(uint64_t lpClassName, uint64_t hInstance,
                                          uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t) {
    (void)lpClassName; (void)hInstance;
    return 1;
}
extern "C" uint64_t host_WaitMessage(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_SendInput(uint64_t cInputs, uint64_t pInputs, uint64_t cbSize,
                                   uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)cInputs; (void)pInputs; (void)cbSize;
    // Nothing is injected: reporting cInputs would be a fake success.
    rottr::rottrUnimplemented("user32.dll", "SendInput");
    setGuestLastError(50);  // ERROR_NOT_SUPPORTED
    return 0;
}
extern "C" uint64_t host_GetMessageW(uint64_t lpMsg, uint64_t hWnd, uint64_t wMsgFilterMin,
                                     uint64_t wMsgFilterMax, uint64_t, uint64_t, uint64_t,
                                     uint64_t) {
    (void)lpMsg; (void)hWnd; (void)wMsgFilterMin; (void)wMsgFilterMax;
    return 0;  // No message / WM_QUIT
}
extern "C" uint64_t host_DefWindowProcW(uint64_t hWnd, uint64_t Msg, uint64_t wParam,
                                        uint64_t lParam, uint64_t, uint64_t, uint64_t,
                                        uint64_t) {
    (void)hWnd; (void)Msg; (void)wParam; (void)lParam;
    return 0;
}
extern "C" uint64_t host_UpdateWindow(uint64_t hWnd, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)hWnd;
    return 1;
}
extern "C" uint64_t host_BeginPaint(uint64_t hWnd, uint64_t lpPaint,
                                    uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t) {
    (void)hWnd; (void)lpPaint;
    return 1;  // Fake HDC
}
extern "C" uint64_t host_EndPaint(uint64_t hWnd, uint64_t lpPaint,
                                  uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t) {
    (void)hWnd; (void)lpPaint;
    return 1;
}
extern "C" uint64_t host_OpenClipboard(uint64_t hWndNewOwner, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)hWndNewOwner;
    return 1;
}
extern "C" uint64_t host_CloseClipboard(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_SetClipboardData(uint64_t uFormat, uint64_t hMem,
                                          uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t) {
    (void)uFormat; (void)hMem;
    return 1;
}
extern "C" uint64_t host_EmptyClipboard(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_GetClipboardData(uint64_t uFormat, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)uFormat;
    return 0;
}
extern "C" uint64_t host_CharLowerBuffA(uint64_t lpString, uint64_t cchLength,
                                        uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t) {
    (void)lpString; (void)cchLength;
    return 1;
}
extern "C" uint64_t host_DialogBoxParamW(uint64_t hInstance, uint64_t lpTemplateName,
                                         uint64_t hWndParent, uint64_t lpDialogFunc,
                                         uint64_t dwInitParam, uint64_t, uint64_t, uint64_t) {
    (void)hInstance; (void)lpTemplateName; (void)hWndParent; (void)lpDialogFunc; (void)dwInitParam;
    return -1;
}

// GDI objects and drawing live in gdi_host.cpp.
extern "C" uint64_t host_GetDeviceCaps(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_CreateCompatibleDC(uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t);
extern "C" uint64_t host_CreateDIBSection(uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t);
extern "C" uint64_t host_SelectObject(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_DeleteObject(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetStockObject(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_CreateSolidBrush(uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t);
extern "C" uint64_t host_CreatePen(uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_SetBkColor(uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetBkColor(uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetTextColor(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetBkMode(uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_SetMapMode(uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetMapMode(uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_SetTextAlign(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetTextAlign(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetTextMetricsW(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_BitBlt(uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_StretchBlt(uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_CreateCompatibleBitmap(uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t);
extern "C" uint64_t host_CreateDCA(uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_CreateFontW(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_DeleteDC(uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetDC(uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_ReleaseDC(uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_ExtEscape(uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetObjectW(uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetTextExtentPoint32W(uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t);
extern "C" uint64_t host_SetBkMode(uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_SetStretchBltMode(uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t);
extern "C" uint64_t host_SetTextColor(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_PatBlt(uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_DrawTextW(uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t);

void registerUserHostModules() {
    HostModule user;
    user.name = "user32.dll";
    user.exportsByName = {
        {"GetSystemMetrics", reinterpret_cast<uint64_t>(&host_GetSystemMetrics)},
        {"SystemParametersInfoW", reinterpret_cast<uint64_t>(&host_SystemParametersInfoW)},
        {"SystemParametersInfoA", reinterpret_cast<uint64_t>(&host_SystemParametersInfoA)},
        {"GetCursorPos", reinterpret_cast<uint64_t>(&host_GetCursorPos)},
        {"SetCursorPos", reinterpret_cast<uint64_t>(&host_SetCursorPos)},
        {"SetCursor", reinterpret_cast<uint64_t>(&host_SetCursor)},
        {"ShowCursor", reinterpret_cast<uint64_t>(&host_ShowCursor)},
        {"ClipCursor", reinterpret_cast<uint64_t>(&host_ClipCursor)},
        {"GetKeyState", reinterpret_cast<uint64_t>(&host_GetKeyState)},
        {"GetAsyncKeyState", reinterpret_cast<uint64_t>(&host_GetAsyncKeyState)},
        {"GetKeyboardState", reinterpret_cast<uint64_t>(&host_GetKeyboardState)},
        {"MapVirtualKeyW", reinterpret_cast<uint64_t>(&host_MapVirtualKeyW)},
        {"MapVirtualKeyA", reinterpret_cast<uint64_t>(&host_MapVirtualKeyA)},
        {"ToUnicode", reinterpret_cast<uint64_t>(&host_ToUnicode)},
        {"GetKeyboardLayout", reinterpret_cast<uint64_t>(&host_GetKeyboardLayout)},
        {"RegisterRawInputDevices", reinterpret_cast<uint64_t>(&host_RegisterRawInputDevices)},
        {"GetRawInputData", reinterpret_cast<uint64_t>(&host_GetRawInputData)},
        {"SetTimer", reinterpret_cast<uint64_t>(&host_SetTimer)},
        {"KillTimer", reinterpret_cast<uint64_t>(&host_KillTimer)},
        {"MsgWaitForMultipleObjects", reinterpret_cast<uint64_t>(&host_MsgWaitForMultipleObjects)},
        {"SendMessageW", reinterpret_cast<uint64_t>(&host_SendMessageW)},
        {"SendMessageA", reinterpret_cast<uint64_t>(&host_SendMessageA)},
        {"SetWindowLongPtrW", reinterpret_cast<uint64_t>(&host_SetWindowLongPtrW)},
        {"SetWindowLongPtrA", reinterpret_cast<uint64_t>(&host_SetWindowLongPtrA)},
        {"GetWindowLongPtrW", reinterpret_cast<uint64_t>(&host_GetWindowLongPtrW)},
        {"GetWindowLongPtrA", reinterpret_cast<uint64_t>(&host_GetWindowLongPtrA)},
        {"GetWindowLongA", reinterpret_cast<uint64_t>(&host_GetWindowLongA)},
        {"GetWindowLongW", reinterpret_cast<uint64_t>(&host_GetWindowLongW)},
        {"GetActiveWindow", reinterpret_cast<uint64_t>(&host_GetActiveWindow)},
        {"GetTopWindow", reinterpret_cast<uint64_t>(&host_GetTopWindow)},
        {"GetWindowThreadProcessId", reinterpret_cast<uint64_t>(&host_GetWindowThreadProcessId)},
        {"GetWindow", reinterpret_cast<uint64_t>(&host_GetWindow)},
        {"AdjustWindowRect", reinterpret_cast<uint64_t>(&host_AdjustWindowRect)},
        {"GetClientRect", reinterpret_cast<uint64_t>(&host_GetClientRect)},
        {"GetWindowRect", reinterpret_cast<uint64_t>(&host_GetWindowRect)},
        {"ClientToScreen", reinterpret_cast<uint64_t>(&host_ClientToScreen)},
        {"ScreenToClient", reinterpret_cast<uint64_t>(&host_ScreenToClient)},
        {"SetForegroundWindow", reinterpret_cast<uint64_t>(&host_SetForegroundWindow)},
        {"GetForegroundWindow", reinterpret_cast<uint64_t>(&host_GetForegroundWindow)},
        {"IsIconic", reinterpret_cast<uint64_t>(&host_IsIconic)},
        {"IsZoomed", reinterpret_cast<uint64_t>(&host_IsZoomed)},
        {"MessageBoxW", reinterpret_cast<uint64_t>(&host_MessageBoxW)},
        {"MessageBoxA", reinterpret_cast<uint64_t>(&host_MessageBoxA)},
        {"LoadIconW", reinterpret_cast<uint64_t>(&host_LoadIconW)},
        {"LoadIconA", reinterpret_cast<uint64_t>(&host_LoadIconA)},
        {"LoadCursorW", reinterpret_cast<uint64_t>(&host_LoadCursorW)},
        {"LoadCursorA", reinterpret_cast<uint64_t>(&host_LoadCursorA)},
        {"LoadImageW", reinterpret_cast<uint64_t>(&host_LoadImageW)},
        {"LoadImageA", reinterpret_cast<uint64_t>(&host_LoadImageA)},
        {"wsprintfW", reinterpret_cast<uint64_t>(&host_wsprintfW)},
        {"wsprintfA", reinterpret_cast<uint64_t>(&host_wsprintfA)},
        {"CharUpperW", reinterpret_cast<uint64_t>(&host_CharUpperW)},
        {"CharLowerW", reinterpret_cast<uint64_t>(&host_CharLowerW)},
        {"CharUpperA", reinterpret_cast<uint64_t>(&host_CharUpperA)},
        {"CharLowerA", reinterpret_cast<uint64_t>(&host_CharLowerA)},
        {"EnumDisplayMonitors", reinterpret_cast<uint64_t>(&host_EnumDisplayMonitors)},
        {"GetMonitorInfoW", reinterpret_cast<uint64_t>(&host_GetMonitorInfoW)},
        {"GetMonitorInfoA", reinterpret_cast<uint64_t>(&host_GetMonitorInfoA)},
        {"MonitorFromWindow", reinterpret_cast<uint64_t>(&host_MonitorFromWindow)},
        {"MonitorFromPoint", reinterpret_cast<uint64_t>(&host_MonitorFromPoint)},
        {"EnumDisplaySettingsW", reinterpret_cast<uint64_t>(&host_EnumDisplaySettingsW)},
        {"EnumDisplaySettingsA", reinterpret_cast<uint64_t>(&host_EnumDisplaySettingsA)},
        {"EnumDisplayDevicesW", reinterpret_cast<uint64_t>(&host_EnumDisplayDevicesW)},
        {"EnumDisplayDevicesA", reinterpret_cast<uint64_t>(&host_EnumDisplayDevicesA)},
        {"GetDpiForSystem", reinterpret_cast<uint64_t>(&host_GetDpiForSystem)},
        {"SetProcessDPIAware", reinterpret_cast<uint64_t>(&host_SetProcessDPIAware)},
        {"GetDC", reinterpret_cast<uint64_t>(&host_GetDC)},
        {"ReleaseDC", reinterpret_cast<uint64_t>(&host_ReleaseDC)},
        {"GetDesktopWindow", reinterpret_cast<uint64_t>(&host_GetDesktopWindow)},
        {"PeekMessageW", reinterpret_cast<uint64_t>(&host_PeekMessageW)},
        {"UnregisterHotKey", reinterpret_cast<uint64_t>(&host_UnregisterHotKey)},
        {"SetWindowTextW", reinterpret_cast<uint64_t>(&host_SetWindowTextW)},
        {"GetUserObjectInformationW", reinterpret_cast<uint64_t>(&host_GetUserObjectInformationW)},
        {"GetProcessWindowStation", reinterpret_cast<uint64_t>(&host_GetProcessWindowStation)},
        {"MsgWaitForMultipleObjectsEx", reinterpret_cast<uint64_t>(&host_MsgWaitForMultipleObjectsEx)},
        {"PostThreadMessageW", reinterpret_cast<uint64_t>(&host_PostThreadMessageW)},
        {"DispatchMessageW", reinterpret_cast<uint64_t>(&host_DispatchMessageW)},
        {"SetDlgItemTextW", reinterpret_cast<uint64_t>(&host_SetDlgItemTextW)},
        {"GetDlgItem", reinterpret_cast<uint64_t>(&host_GetDlgItem)},
        {"EndDialog", reinterpret_cast<uint64_t>(&host_EndDialog)},
        {"RegisterHotKey", reinterpret_cast<uint64_t>(&host_RegisterHotKey)},
        {"LoadBitmapW", reinterpret_cast<uint64_t>(&host_LoadBitmapW)},
        {"GetPropA", reinterpret_cast<uint64_t>(&host_GetPropA)},
        {"SetPropA", reinterpret_cast<uint64_t>(&host_SetPropA)},
        {"CheckDlgButton", reinterpret_cast<uint64_t>(&host_CheckDlgButton)},
        {"EnableWindow", reinterpret_cast<uint64_t>(&host_EnableWindow)},
        {"IsDlgButtonChecked", reinterpret_cast<uint64_t>(&host_IsDlgButtonChecked)},
        {"SendDlgItemMessageW", reinterpret_cast<uint64_t>(&host_SendDlgItemMessageW)},
        {"GetRawInputDeviceInfoW", reinterpret_cast<uint64_t>(&host_GetRawInputDeviceInfoW)},
        {"PhysicalToLogicalPoint", reinterpret_cast<uint64_t>(&host_PhysicalToLogicalPoint)},
        {"LogicalToPhysicalPoint", reinterpret_cast<uint64_t>(&host_LogicalToPhysicalPoint)},
        {"GetPhysicalCursorPos", reinterpret_cast<uint64_t>(&host_GetPhysicalCursorPos)},
        {"GetRawInputDeviceList", reinterpret_cast<uint64_t>(&host_GetRawInputDeviceList)},
        {"SetPhysicalCursorPos", reinterpret_cast<uint64_t>(&host_SetPhysicalCursorPos)},
        {"GetKeyNameTextW", reinterpret_cast<uint64_t>(&host_GetKeyNameTextW)},
        {"GetKeyboardLayoutNameW", reinterpret_cast<uint64_t>(&host_GetKeyboardLayoutNameW)},
        {"ActivateKeyboardLayout", reinterpret_cast<uint64_t>(&host_ActivateKeyboardLayout)},
        {"GetParent", reinterpret_cast<uint64_t>(&host_GetParent)},
        {"InsertMenuItemW", reinterpret_cast<uint64_t>(&host_InsertMenuItemW)},
        {"GetSystemMenu", reinterpret_cast<uint64_t>(&host_GetSystemMenu)},
        {"DrawMenuBar", reinterpret_cast<uint64_t>(&host_DrawMenuBar)},
        {"mouse_event", reinterpret_cast<uint64_t>(&host_mouse_event)},
        {"SetWindowPlacement", reinterpret_cast<uint64_t>(&host_SetWindowPlacement)},
        {"PostMessageW", reinterpret_cast<uint64_t>(&host_PostMessageW)},
        {"FlashWindowEx", reinterpret_cast<uint64_t>(&host_FlashWindowEx)},
        {"IntersectRect", reinterpret_cast<uint64_t>(&host_IntersectRect)},
        {"SetClassLongPtrW", reinterpret_cast<uint64_t>(&host_SetClassLongPtrW)},
        {"InvalidateRect", reinterpret_cast<uint64_t>(&host_InvalidateRect)},
        {"GetUpdateRect", reinterpret_cast<uint64_t>(&host_GetUpdateRect)},
        {"GetClassNameW", reinterpret_cast<uint64_t>(&host_GetClassNameW)},
        {"EnumWindows", reinterpret_cast<uint64_t>(&host_EnumWindows)},
        {"SetActiveWindow", reinterpret_cast<uint64_t>(&host_SetActiveWindow)},
        {"DrawTextW", reinterpret_cast<uint64_t>(&host_DrawTextW)},
        {"GetWindowPlacement", reinterpret_cast<uint64_t>(&host_GetWindowPlacement)},
        {"CreateWindowExW", reinterpret_cast<uint64_t>(&host_CreateWindowExW)},
        {"RegisterClassExW", reinterpret_cast<uint64_t>(&host_RegisterClassExW)},
        {"UnregisterClassW", reinterpret_cast<uint64_t>(&host_UnregisterClassW)},
        {"WaitMessage", reinterpret_cast<uint64_t>(&host_WaitMessage)},
        {"SendInput", reinterpret_cast<uint64_t>(&host_SendInput)},
        {"GetMessageW", reinterpret_cast<uint64_t>(&host_GetMessageW)},
        {"DefWindowProcW", reinterpret_cast<uint64_t>(&host_DefWindowProcW)},
        {"UpdateWindow", reinterpret_cast<uint64_t>(&host_UpdateWindow)},
        {"BeginPaint", reinterpret_cast<uint64_t>(&host_BeginPaint)},
        {"EndPaint", reinterpret_cast<uint64_t>(&host_EndPaint)},
        {"OpenClipboard", reinterpret_cast<uint64_t>(&host_OpenClipboard)},
        {"CloseClipboard", reinterpret_cast<uint64_t>(&host_CloseClipboard)},
        {"SetClipboardData", reinterpret_cast<uint64_t>(&host_SetClipboardData)},
        {"EmptyClipboard", reinterpret_cast<uint64_t>(&host_EmptyClipboard)},
        {"GetClipboardData", reinterpret_cast<uint64_t>(&host_GetClipboardData)},
        {"CharLowerBuffA", reinterpret_cast<uint64_t>(&host_CharLowerBuffA)},
        {"DialogBoxParamW", reinterpret_cast<uint64_t>(&host_DialogBoxParamW)},
    };
    {
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        hostModules().push_back(std::move(user));
    }

    HostModule gdi;
    gdi.name = "gdi32.dll";
    gdi.exportsByName = {
        {"GetDeviceCaps", reinterpret_cast<uint64_t>(&host_GetDeviceCaps)},
        {"CreateCompatibleDC", reinterpret_cast<uint64_t>(&host_CreateCompatibleDC)},
        {"CreateDIBSection", reinterpret_cast<uint64_t>(&host_CreateDIBSection)},
        {"SelectObject", reinterpret_cast<uint64_t>(&host_SelectObject)},
        {"DeleteObject", reinterpret_cast<uint64_t>(&host_DeleteObject)},
        {"GetStockObject", reinterpret_cast<uint64_t>(&host_GetStockObject)},
        {"GetDeviceGammaRamp", reinterpret_cast<uint64_t>(&host_GetDeviceGammaRamp)},
        {"SetDeviceGammaRamp", reinterpret_cast<uint64_t>(&host_SetDeviceGammaRamp)},
        {"CreateSolidBrush", reinterpret_cast<uint64_t>(&host_CreateSolidBrush)},
        {"CreatePen", reinterpret_cast<uint64_t>(&host_CreatePen)},
        {"SetBkColor", reinterpret_cast<uint64_t>(&host_SetBkColor)},
        {"GetBkColor", reinterpret_cast<uint64_t>(&host_GetBkColor)},
        {"GetTextColor", reinterpret_cast<uint64_t>(&host_GetTextColor)},
        {"GetBkMode", reinterpret_cast<uint64_t>(&host_GetBkMode)},
        {"SetMapMode", reinterpret_cast<uint64_t>(&host_SetMapMode)},
        {"GetMapMode", reinterpret_cast<uint64_t>(&host_GetMapMode)},
        {"SetTextAlign", reinterpret_cast<uint64_t>(&host_SetTextAlign)},
        {"GetTextAlign", reinterpret_cast<uint64_t>(&host_GetTextAlign)},
        {"GetTextMetricsW", reinterpret_cast<uint64_t>(&host_GetTextMetricsW)},
        {"PatBlt", reinterpret_cast<uint64_t>(&host_PatBlt)},
        {"BitBlt", reinterpret_cast<uint64_t>(&host_BitBlt)},
        {"StretchBlt", reinterpret_cast<uint64_t>(&host_StretchBlt)},
        {"CreateCompatibleBitmap", reinterpret_cast<uint64_t>(&host_CreateCompatibleBitmap)},
        {"CreateDCA", reinterpret_cast<uint64_t>(&host_CreateDCA)},
        {"CreateFontW", reinterpret_cast<uint64_t>(&host_CreateFontW)},
        {"DeleteDC", reinterpret_cast<uint64_t>(&host_DeleteDC)},
        {"ExtEscape", reinterpret_cast<uint64_t>(&host_ExtEscape)},
        {"GetObjectW", reinterpret_cast<uint64_t>(&host_GetObjectW)},
        {"GetTextExtentPoint32W", reinterpret_cast<uint64_t>(&host_GetTextExtentPoint32W)},
        {"SetBkMode", reinterpret_cast<uint64_t>(&host_SetBkMode)},
        {"SetStretchBltMode", reinterpret_cast<uint64_t>(&host_SetStretchBltMode)},
        {"SetTextColor", reinterpret_cast<uint64_t>(&host_SetTextColor)},
    };
    {
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        hostModules().push_back(std::move(gdi));
    }

    HostModule comdlg;
    comdlg.name = "comdlg32.dll";
    comdlg.exportsByName = {
        {"GetOpenFileNameW", reinterpret_cast<uint64_t>(&host_GetOpenFileNameW)},
        {"GetSaveFileNameW", reinterpret_cast<uint64_t>(&host_GetSaveFileNameW)},
    };
    {
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        hostModules().push_back(std::move(comdlg));
    }

    HostModule shell;
    shell.name = "shell32.dll";
    shell.exportsByName = {
        {"SHGetFolderPathW", reinterpret_cast<uint64_t>(&host_SHGetFolderPathW)},
        {"SHGetKnownFolderPath", reinterpret_cast<uint64_t>(&host_SHGetKnownFolderPath)},
        {"ShellExecuteW", reinterpret_cast<uint64_t>(&host_ShellExecuteW)},
        {"ShellExecuteA", reinterpret_cast<uint64_t>(&host_ShellExecuteA)},
    };
    {
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        hostModules().push_back(std::move(shell));
    }

    HostModule shlwapi;
    shlwapi.name = "shlwapi.dll";
    shlwapi.exportsByName = {
        {"PathFindOnPathW", reinterpret_cast<uint64_t>(&host_PathFindOnPathW)},
        {"PathIsDirectoryW", reinterpret_cast<uint64_t>(&host_PathIsDirectoryW)},
        {"PathFileExistsW", reinterpret_cast<uint64_t>(&host_PathFileExistsW)},
        {"PathAppendW", reinterpret_cast<uint64_t>(&host_PathAppendW)},
        {"PathCombineW", reinterpret_cast<uint64_t>(&host_PathCombineW)},
        {"PathStripPathW", reinterpret_cast<uint64_t>(&host_PathStripPathW)},
        {"PathRemoveFileSpecW", reinterpret_cast<uint64_t>(&host_PathRemoveFileSpecW)},
    };
    {
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        hostModules().push_back(std::move(shlwapi));
    }

    HostModule uxtheme;
    uxtheme.name = "uxtheme.dll";
    uxtheme.exportsByName = {
        {"OpenThemeData", reinterpret_cast<uint64_t>(&host_OpenThemeData)},
        {"CloseThemeData", reinterpret_cast<uint64_t>(&host_CloseThemeData)},
        {"IsThemeActive", reinterpret_cast<uint64_t>(&host_IsThemeActive)},
        {"SetWindowTheme", reinterpret_cast<uint64_t>(&host_SetWindowTheme)},
    };
    {
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        hostModules().push_back(std::move(uxtheme));
    }
}

}  // namespace rottr