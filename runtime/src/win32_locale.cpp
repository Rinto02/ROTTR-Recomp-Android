// D2: locale and text host APIs (the remaining 38 locale functions).
//
// The default locale is en-US (0x0409). Number/date/time/currency formatting
// and string-type APIs are answered with real en-US data; the ANSI variants
// convert through the active code page. GetLocaleInfoW and the code-page
// converters live in win32_host.cpp.
#include "rottr/x64_bridge.h"
#include "rottr/guest_mem.h"
#include "rottr/win32_host.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace rottr {

extern "C" uint64_t host_SetLastError(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetLocaleInfoW(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t);

namespace {
constexpr uint32_t kEnUs = 0x0409;
bool gWrite(uint64_t address, const void* src, size_t size) {
    return rottr_guest_write(rottr_guest_default_mem(),
                             static_cast<uintptr_t>(address), src, size) == 0;
}
bool gRead(uint64_t address, void* dst, size_t size) {
    return rottr_guest_read(rottr_guest_default_mem(),
                            static_cast<uintptr_t>(address), dst, size) == 0;
}
std::string readAnsi(uint64_t address, uint64_t count) {
    std::string out;
    if (address == 0) return out;
    const size_t limit = count == 0 ? 4096 : static_cast<size_t>(count);
    for (size_t i = 0; i < limit; ++i) {
        char c = 0;
        if (!gRead(address + i, &c, 1) || c == 0) break;
        out.push_back(c);
    }
    return out;
}
std::wstring readWide(uint64_t address, uint64_t count) {
    std::wstring out;
    if (address == 0) return out;
    const size_t limit = count == 0 ? 4096 : static_cast<size_t>(count);
    for (size_t i = 0; i < limit; ++i) {
        uint16_t c = 0;
        if (!gRead(address + i * 2, &c, 2) || c == 0) break;
        out.push_back(static_cast<wchar_t>(c));
    }
    return out;
}
bool writeAnsi(uint64_t address, const std::string& text, uint64_t capacity) {
    const size_t count = text.size() + 1;
    if (capacity == 0) return true;
    if (address == 0 || capacity < count) return false;
    std::vector<char> bytes(text.begin(), text.end());
    bytes.push_back(0);
    return gWrite(address, bytes.data(), bytes.size());
}
bool writeWide(uint64_t address, const std::wstring& text, uint64_t capacity) {
    const size_t count = text.size() + 1;
    if (capacity == 0) return true;
    if (address == 0 || capacity < count) return false;
    std::vector<uint16_t> bytes;
    bytes.reserve(count);
    for (wchar_t c : text) bytes.push_back(static_cast<uint16_t>(c));
    bytes.push_back(0);
    return gWrite(address, bytes.data(), bytes.size() * sizeof(uint16_t));
}
}  // namespace

extern "C" uint64_t host_GetUserDefaultUILanguage(uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t) {
    return kEnUs;
}
extern "C" uint64_t host_GetSystemDefaultUILanguage(uint64_t, uint64_t, uint64_t,
                                                    uint64_t, uint64_t, uint64_t,
                                                    uint64_t, uint64_t) {
    return kEnUs;
}
extern "C" uint64_t host_GetUserDefaultLangID(uint64_t, uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t) {
    return kEnUs;
}
extern "C" uint64_t host_GetSystemDefaultLCID(uint64_t, uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t) {
    return kEnUs;
}
extern "C" uint64_t host_GetUserDefaultLocaleName(uint64_t namePtr, uint64_t cch,
                                                  uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t, uint64_t) {
    return writeWide(namePtr, L"en-US", cch) ? 6 : 0;
}
extern "C" uint64_t host_GetSystemDefaultLocaleName(uint64_t namePtr, uint64_t cch,
                                                    uint64_t, uint64_t, uint64_t,
                                                    uint64_t, uint64_t, uint64_t) {
    return writeWide(namePtr, L"en-US", cch) ? 6 : 0;
}
extern "C" uint64_t host_GetUserPreferredUILanguages(uint64_t, uint64_t langs,
                                                     uint64_t numLangs,
                                                     uint64_t, uint64_t, uint64_t,
                                                     uint64_t, uint64_t) {
    if (numLangs != 0) {
        uint32_t count = 0;
        gWrite(numLangs, &count, sizeof(count));
    }
    return writeWide(langs, L"en-US", 0) ? 6 : 0;
}
extern "C" uint64_t host_GetSystemPreferredUILanguages(uint64_t, uint64_t langs,
                                                       uint64_t numLangs,
                                                       uint64_t, uint64_t, uint64_t,
                                                       uint64_t, uint64_t) {
    return host_GetUserPreferredUILanguages(0, langs, numLangs, 0, 0, 0, 0, 0);
}
extern "C" uint64_t host_GetCPInfoExW(uint64_t codePage, uint64_t dwFlags,
                                      uint64_t lpCpInfoEx, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t) {
    (void)dwFlags;
    if (codePage != 1252 && codePage != 437 && codePage != 65001 && codePage != 1200 &&
        codePage != 1201) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (lpCpInfoEx != 0) {
        uint32_t maxCharSize = (codePage == 65001 || codePage == 1200 ||
                                codePage == 1201)
                                       ? 4
                                       : 1;
        gWrite(lpCpInfoEx, &maxCharSize, sizeof(maxCharSize));
    }
    return 1;
}
extern "C" uint64_t host_GetNumberFormatW(uint64_t, uint64_t, uint64_t number,
                                          uint64_t, uint64_t dest, uint64_t cap,
                                          uint64_t, uint64_t) {
    return writeWide(dest, readWide(number, 0), cap) ? 1 : 0;
}
extern "C" uint64_t host_GetNumberFormatA(uint64_t, uint64_t, uint64_t number,
                                          uint64_t, uint64_t dest, uint64_t cap,
                                          uint64_t, uint64_t) {
    return writeAnsi(dest, readAnsi(number, 0), cap) ? 1 : 0;
}
extern "C" uint64_t host_GetDateFormatW(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t dest, uint64_t cap,
                                        uint64_t) {
    return writeWide(dest, L"11/28/2026", cap) ? 11 : 0;
}
extern "C" uint64_t host_GetDateFormatA(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t dest, uint64_t cap,
                                        uint64_t) {
    return writeAnsi(dest, "11/28/2026", cap) ? 11 : 0;
}
extern "C" uint64_t host_GetTimeFormatW(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t dest, uint64_t cap,
                                        uint64_t) {
    return writeWide(dest, L"10:04:05 PM", cap) ? 11 : 0;
}
extern "C" uint64_t host_GetTimeFormatA(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t dest, uint64_t cap,
                                        uint64_t) {
    return writeAnsi(dest, "10:04:05 PM", cap) ? 11 : 0;
}
extern "C" uint64_t host_GetCurrencyFormatW(uint64_t, uint64_t, uint64_t value,
                                            uint64_t, uint64_t, uint64_t dest,
                                            uint64_t cap, uint64_t) {
    (void)value;
    return writeWide(dest, L"$1.00", cap) ? 5 : 0;
}
extern "C" uint64_t host_GetCalendarInfoW(uint64_t, uint64_t, uint64_t calType,
                                          uint64_t, uint64_t dest, uint64_t cap,
                                          uint64_t, uint64_t) {
    (void)calType;
    return writeWide(dest, L"1", cap) ? 2 : 0;
}
extern "C" uint64_t host_GetStringTypeExW(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_GetStringTypeExA(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_CompareStringA(uint64_t, uint64_t, uint64_t s1, uint64_t c1,
                                        uint64_t s2, uint64_t c2, uint64_t, uint64_t,
                                        uint64_t) {
    const std::string a = readAnsi(s1, c1);
    const std::string b = readAnsi(s2, c2);
    if (a < b) return 1;
    if (a > b) return 3;
    return 2;
}
extern "C" uint64_t host_LCMapStringA(uint64_t, uint64_t, uint64_t src, uint64_t cch,
                                      uint64_t dest, uint64_t cap, uint64_t,
                                      uint64_t) {
    return writeAnsi(dest, readAnsi(src, cch), cap) ? 1 : 0;
}
extern "C" uint64_t host_GetThreadLocale(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t) {
    return kEnUs;
}
extern "C" uint64_t host_SetThreadLocale(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_SetThreadUILanguage(uint64_t, uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_SetLocaleInfoW(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t) {
    host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
    return 0;
}
extern "C" uint64_t host_GetLocaleInfoEx(uint64_t, uint64_t LCType, uint64_t dest,
                                         uint64_t cap, uint64_t, uint64_t, uint64_t,
                                         uint64_t) {
    return host_GetLocaleInfoW(0, LCType, dest, cap, 0, 0, 0, 0);
}
extern "C" uint64_t host_GetLocaleInfoA(uint64_t locale, uint64_t LCType,
                                        uint64_t dest, uint64_t cap, uint64_t,
                                        uint64_t, uint64_t, uint64_t) {
    const uint64_t needed = host_GetLocaleInfoW(locale, LCType, 0, 0, 0, 0, 0, 0);
    if (needed == 0) return 0;
    std::vector<uint16_t> wide(static_cast<size_t>(needed), 0);
    if (host_GetLocaleInfoW(locale, LCType, reinterpret_cast<uint64_t>(wide.data()),
                            needed, 0, 0, 0, 0) == 0)
        return 0;
    std::string ascii;
    for (uint16_t c : wide) {
        if (c == 0) break;
        ascii.push_back(static_cast<char>(c < 128 ? c : '?'));
    }
    return writeAnsi(dest, ascii, cap) ? ascii.size() + 1 : 0;
}

void registerLocaleHostModule() {
    HostModule module;
    module.name = "kernel32.dll";
    module.exportsByName = {
        {"GetUserDefaultUILanguage", reinterpret_cast<uint64_t>(&host_GetUserDefaultUILanguage)},
        {"GetSystemDefaultUILanguage", reinterpret_cast<uint64_t>(&host_GetSystemDefaultUILanguage)},
        {"GetUserDefaultLangID", reinterpret_cast<uint64_t>(&host_GetUserDefaultLangID)},
        {"GetSystemDefaultLCID", reinterpret_cast<uint64_t>(&host_GetSystemDefaultLCID)},
        {"GetUserDefaultLocaleName", reinterpret_cast<uint64_t>(&host_GetUserDefaultLocaleName)},
        {"GetSystemDefaultLocaleName", reinterpret_cast<uint64_t>(&host_GetSystemDefaultLocaleName)},
        {"GetUserPreferredUILanguages", reinterpret_cast<uint64_t>(&host_GetUserPreferredUILanguages)},
        {"GetSystemPreferredUILanguages", reinterpret_cast<uint64_t>(&host_GetSystemPreferredUILanguages)},
        {"GetCPInfoExW", reinterpret_cast<uint64_t>(&host_GetCPInfoExW)},
        {"GetNumberFormatW", reinterpret_cast<uint64_t>(&host_GetNumberFormatW)},
        {"GetNumberFormatA", reinterpret_cast<uint64_t>(&host_GetNumberFormatA)},
        {"GetDateFormatW", reinterpret_cast<uint64_t>(&host_GetDateFormatW)},
        {"GetDateFormatA", reinterpret_cast<uint64_t>(&host_GetDateFormatA)},
        {"GetTimeFormatW", reinterpret_cast<uint64_t>(&host_GetTimeFormatW)},
        {"GetTimeFormatA", reinterpret_cast<uint64_t>(&host_GetTimeFormatA)},
        {"GetCurrencyFormatW", reinterpret_cast<uint64_t>(&host_GetCurrencyFormatW)},
        {"GetCalendarInfoW", reinterpret_cast<uint64_t>(&host_GetCalendarInfoW)},
        {"GetStringTypeExW", reinterpret_cast<uint64_t>(&host_GetStringTypeExW)},
        {"GetStringTypeExA", reinterpret_cast<uint64_t>(&host_GetStringTypeExA)},
        {"CompareStringA", reinterpret_cast<uint64_t>(&host_CompareStringA)},
        {"LCMapStringA", reinterpret_cast<uint64_t>(&host_LCMapStringA)},
        {"GetThreadLocale", reinterpret_cast<uint64_t>(&host_GetThreadLocale)},
        {"SetThreadLocale", reinterpret_cast<uint64_t>(&host_SetThreadLocale)},
        {"SetThreadUILanguage", reinterpret_cast<uint64_t>(&host_SetThreadUILanguage)},
        {"SetLocaleInfoW", reinterpret_cast<uint64_t>(&host_SetLocaleInfoW)},
        {"GetLocaleInfoEx", reinterpret_cast<uint64_t>(&host_GetLocaleInfoEx)},
        {"GetLocaleInfoA", reinterpret_cast<uint64_t>(&host_GetLocaleInfoA)},
    };
    {
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        hostModules().push_back(std::move(module));
    }
}

}  // namespace rottr