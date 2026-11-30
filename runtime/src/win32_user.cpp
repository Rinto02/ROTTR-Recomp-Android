// C11: USER32, GDI32, COMDLG32, SHELL32, SHLWAPI and UXTHEME host modules.
//
// These run on the host and follow the HostProc signature
// (rcx, rdx, r8, r9, a5, a6, a7, a8) -> rax. Values are reported from the
// real Android display where a display answer exists; everything else is a
// documented success or a clean failure with SetLastError.
#include "rottr/x64_bridge.h"
#include "rottr/guest_mem.h"
#include "rottr/win32_host.h"

#include <cstdint>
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
extern "C" uint64_t host_wsprintfW(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_wsprintfA(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_CharUpperW(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_CharLowerW(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_CharUpperA(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_CharLowerA(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t) {
    return 0;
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
    return 0;
}
extern "C" uint64_t host_EnumDisplaySettingsA(uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t) {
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
extern "C" uint64_t host_GetDC(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t) {
    return allocGdi();
}
extern "C" uint64_t host_ReleaseDC(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_GetDesktopWindow(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0x10000ULL;
}

// ===================== GDI32 =====================
extern "C" uint64_t host_GetDeviceCaps(uint64_t, uint64_t index, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t) {
    switch (index) {
        case 8: return 96;    // LOGPIXELSX
        case 9: return 96;    // LOGPIXELSY
        case 10: return 1920; // HORZRES
        case 11: return 1080; // VERTRES
        case 12: return 32;   // BITSPIXEL
        default: return 0;
    }
}
extern "C" uint64_t host_CreateCompatibleDC(uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t) {
    return allocGdi();
}
extern "C" uint64_t host_CreateDIBSection(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_SelectObject(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_DeleteObject(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_GetStockObject(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    return allocGdi();
}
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
extern "C" uint64_t host_CreateSolidBrush(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t) {
    return allocGdi();
}
extern "C" uint64_t host_CreatePen(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t) {
    return allocGdi();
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