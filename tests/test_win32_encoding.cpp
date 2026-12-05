#include "rottr/x64_bridge.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {
bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}
}  // namespace

int main() {
    rottr::registerHostModules();
    std::vector<uint8_t> data(0x1000, 0);
    const uint64_t base = reinterpret_cast<uint64_t>(data.data());
    rottr::X64GuestMemory memory{base, data.data(), data.size(), true, true};
    rottr_cpu cpu{};
    cpu.gpr[4] = base + 0x800;

    auto invoke = [&](const char* name, const std::array<uint64_t, 8>& args,
                      uint64_t& result) {
        const uint64_t proc =
            rottr::resolveHostExport("kernel32.dll", name, 0, false);
        if (proc == 0) return false;
        cpu.gpr[1] = args[0];
        cpu.gpr[2] = args[1];
        cpu.gpr[8] = args[2];
        cpu.gpr[9] = args[3];
        std::memcpy(data.data() + 0x828, args.data() + 4,
                    4 * sizeof(uint64_t));
        return rottr::callHostProc(proc, cpu, memory, result);
    };

    const uint64_t source = base + 0x100;
    const uint64_t wideOutput = base + 0x200;
    const uint64_t narrowOutput = base + 0x300;
    const uint64_t callCount = 0xffffffffULL;
    const uint8_t utf8Text[] = {0xc3, 0xa9, 0};
    std::memcpy(data.data() + 0x100, utf8Text, sizeof(utf8Text));
    uint64_t result = 0;
    if (!expect(invoke("MultiByteToWideChar",
                       {65001, 0, source, callCount, wideOutput, 8, 0, 0},
                       result) && result == 2,
                "UTF-8 conversion must include the terminator"))
        return 1;
    uint16_t wideText[2]{};
    std::memcpy(wideText, data.data() + 0x200, sizeof(wideText));
    if (!expect(wideText[0] == 0x00e9 && wideText[1] == 0,
                "UTF-8 conversion must decode a multibyte character"))
        return 1;

    if (!expect(invoke("MultiByteToWideChar",
                       {65001, 0, source, callCount, 0, 0, 0, 0}, result) &&
                    result == 2,
                "MultiByteToWideChar must support required-size queries"))
        return 1;

    if (!expect(invoke("WideCharToMultiByte",
                       {65001, 0, wideOutput, 2, narrowOutput, 8, 0, 0},
                       result) && result == 3 &&
                    std::memcmp(data.data() + 0x300, utf8Text,
                                sizeof(utf8Text)) == 0,
                "UTF-16 conversion must encode the matching UTF-8 bytes"))
        return 1;

    const uint8_t ansiText[] = {0xe9, 0};
    std::memcpy(data.data() + 0x120, ansiText, sizeof(ansiText));
    if (!expect(invoke("MultiByteToWideChar",
                       {0, 0, base + 0x120, callCount, wideOutput, 8, 0, 0},
                       result) && result == 2,
                "CP_ACP conversion must decode Windows-1252"))
        return 1;
    std::memcpy(wideText, data.data() + 0x200, sizeof(wideText));
    if (!expect(wideText[0] == 0x00e9 && wideText[1] == 0,
                "Windows-1252 conversion must preserve accented characters"))
        return 1;

    const uint16_t emoji[] = {0xd83d, 0xde00, 0};
    std::memcpy(data.data() + 0x140, emoji, sizeof(emoji));
    data[0x160] = '?';
    if (!expect(invoke("WideCharToMultiByte",
                       {0, 0, base + 0x140, callCount, narrowOutput, 8,
                        base + 0x160, base + 0x170},
                       result) && result == 2 &&
                    data[0x300] == '?' && data[0x301] == 0,
                "unrepresentable ANSI characters must use the requested fallback"))
        return 1;
    uint32_t usedDefault = 0;
    std::memcpy(&usedDefault, data.data() + 0x170, sizeof(usedDefault));
    if (!expect(usedDefault == 1,
                "WideCharToMultiByte must report fallback-character use"))
        return 1;

    const uint8_t invalidUtf8[] = {0xc0, 0xaf};
    std::memcpy(data.data() + 0x180, invalidUtf8, sizeof(invalidUtf8));
    if (!expect(invoke("MultiByteToWideChar",
                       {65001, 0x8, base + 0x180, sizeof(invalidUtf8),
                        wideOutput, 8, 0, 0},
                       result) && result == 0,
                "strict UTF-8 conversion must reject invalid sequences"))
        return 1;
    if (!expect(invoke("GetLastError", {0, 0, 0, 0, 0, 0, 0, 0}, result) &&
                    result == 1113,
                "invalid UTF-8 must set ERROR_NO_UNICODE_TRANSLATION"))
        return 1;

    // The CRT start-up converts a single-byte code page with MB_PRECOMPOSED (1).
    {
        const uint8_t ansi[] = {'A', 0xe9, 'z'};
        std::memcpy(data.data() + 0x1c0, ansi, sizeof(ansi));
        if (!expect(invoke("MultiByteToWideChar",
                           {1252, 0x1, base + 0x1c0, sizeof(ansi), wideOutput, 8, 0, 0},
                           result) && result == 3,
                    "MultiByteToWideChar(1252, MB_PRECOMPOSED) must convert, not fail with 87"))
            return 1;
        // A -1 count with garbage in the upper register half still means
        // "NUL terminated": the CRT passes int -1 in a 64-bit register.
        if (!expect(invoke("MultiByteToWideChar",
                           {1252, 0x1, base + 0x1c0, 0xabcd0000ffffffffULL, 0, 0, 0, 0},
                           result) && result == 4,
                    "count -1 with dirty upper bits must read up to the terminator"))
            return 1;
        // The count registers are C ints: upper register bits are garbage.
        if (!expect(invoke("MultiByteToWideChar",
                           {1252, 0x1, base + 0x1c0, 0xdead00000003ULL, 0,
                            0x0010001000000000ULL, 0, 0},
                           result) && result == 3,
                    "count arguments must be read as 32-bit ints (size query)"))
            return 1;
        if (!expect(invoke("MultiByteToWideChar",
                           {1252, 0x3, base + 0x1c0, sizeof(ansi), wideOutput, 8, 0, 0},
                           result) && result == 0,
                    "PRECOMPOSED|COMPOSITE together must be rejected"))
            return 1;
    }

    if (!expect(invoke("WideCharToMultiByte",
                       {65001, 0, wideOutput, 2, narrowOutput, 1, 0, 0},
                       result) && result == 0,
                "short conversion buffers must fail instead of truncating"))
        return 1;
    if (!expect(invoke("GetLastError", {0, 0, 0, 0, 0, 0, 0, 0}, result) &&
                    result == 122,
                "short conversion buffers must set ERROR_INSUFFICIENT_BUFFER"))
        return 1;

    const uint16_t mixedCase[] = {'A', 'l', 'p', 'h', 'a', 0};
    const uint16_t lowerCase[] = {'a', 'l', 'p', 'h', 'a', 0};
    std::memcpy(data.data() + 0x400, mixedCase, sizeof(mixedCase));
    std::memcpy(data.data() + 0x420, lowerCase, sizeof(lowerCase));
    constexpr uint64_t kNullTerminated = 0xffffffffffffffffULL;
    if (!expect(invoke("CompareStringEx",
                       {0, 1, base + 0x400, kNullTerminated, base + 0x420,
                        kNullTerminated, 0, 0},
                       result) && result == 2,
                "CompareStringEx must reuse case-insensitive wide comparison"))
        return 1;

    if (!expect(invoke("LCMapStringEx",
                       {0, 0x200, base + 0x400, kNullTerminated,
                        base + 0x500, 16, 0, 0},
                       result) && result == 5,
                "LCMapStringEx must use the wide upper-case mapping path"))
        return 1;
    uint16_t mappedText[6]{};
    std::memcpy(mappedText, data.data() + 0x500, sizeof(mappedText));
    if (!expect(mappedText[0] == 'A' && mappedText[1] == 'L' &&
                        mappedText[4] == 'A' && mappedText[5] == 0,
                "LCMapStringEx must write mapped UTF-16 output"))
        return 1;

    const char firstAnsi[] = "Alpha";
    const char secondAnsi[] = "Beta";
    std::memcpy(data.data() + 0x600, firstAnsi, sizeof(firstAnsi));
    std::memcpy(data.data() + 0x620, secondAnsi, sizeof(secondAnsi));
    if (!expect(invoke("lstrcmpA",
                       {base + 0x600, base + 0x620, 0, 0, 0, 0, 0, 0},
                       result) && static_cast<int64_t>(result) < 0,
                "lstrcmpA must compare null-terminated ANSI strings"))
        return 1;

    const uint16_t environmentName[] = {
            'R', 'O', 'T', 'T', 'R', '_', 'E', 'N', 'C', 'O', 'D', 'I', 'N',
            'G', '_', 'T', 'E', 'S', 'T', 0};
    const uint16_t environmentValue[] = {'v', 'i', 's', 'i', 'b', 'l', 'e', 0};
    std::memcpy(data.data() + 0x640, environmentName, sizeof(environmentName));
    std::memcpy(data.data() + 0x680, environmentValue,
                sizeof(environmentValue));
    if (!expect(invoke("SetEnvironmentVariableW",
                       {base + 0x640, base + 0x680, 0, 0, 0, 0, 0, 0},
                       result) && result == 1,
                "seed the shared environment with a wide variable"))
        return 1;
    const char expansionSource[] =
            "%ROTTR_ENCODING_TEST%|%ROTTR_MISSING_TEST%";
    std::memcpy(data.data() + 0x900, expansionSource, sizeof(expansionSource));
    if (!expect(invoke("ExpandEnvironmentStringsA",
                       {base + 0x900, base + 0xa00, 64, 0, 0, 0, 0, 0},
                       result) &&
                        result == sizeof("visible|%ROTTR_MISSING_TEST%"),
                "ExpandEnvironmentStringsA must expand known names and retain missing ones"))
        return 1;
    const char expectedExpansion[] = "visible|%ROTTR_MISSING_TEST%";
    if (!expect(std::memcmp(data.data() + 0xa00, expectedExpansion,
                            sizeof(expectedExpansion)) == 0,
                "environment expansion must include a terminating NUL"))
        return 1;
    if (!expect(invoke("ExpandEnvironmentStringsA",
                       {base + 0x900, base + 0xa00, 4, 0, 0, 0, 0, 0},
                       result) &&
                        result == sizeof(expectedExpansion),
                "short expansion buffers must return the required size"))
        return 1;
    if (!expect(invoke("GetLastError", {0, 0, 0, 0, 0, 0, 0, 0}, result) &&
                        result == 122 &&
                        std::memcmp(data.data() + 0xa00, "vis", 3) == 0 &&
                        data[0xa03] == 0,
                "short expansion buffers must be terminated and report insufficient space"))
        return 1;

    unsetenv("LC_ALL");
    unsetenv("LC_MESSAGES");
    setenv("LANG", "en_US.UTF-8", 1);
    if (!expect(invoke("GetUserGeoID", {16, 0, 0, 0, 0, 0, 0, 0}, result) &&
                        result == 244,
                "GetUserGeoID must derive the current country from the locale"))
        return 1;
    if (!expect(invoke("GetGeoInfoA",
                       {244, 4, base + 0xa00, 16, 0, 0, 0, 0}, result) &&
                        result == 3 &&
                        std::memcmp(data.data() + 0xa00, "US", 3) == 0,
                "GetGeoInfoA must report the ISO country code"))
        return 1;
    if (!expect(invoke("GetGeoInfoA",
                       {244, 2, base + 0xa00, 16, 0, 0, 0, 0}, result) &&
                        result == 0 &&
                        invoke("GetLastError",
                               {0, 0, 0, 0, 0, 0, 0, 0}, result) &&
                        result == 120,
                "unsupported geographic measurements must return a real error"))
        return 1;

    const char ansiVariableName[] = "ROTTR_CP1252_VALUE";
    const uint8_t ansiVariableValue[] = {'c', 'a', 'f', 0xe9, 0};
    std::memcpy(data.data() + 0x6a0, ansiVariableName,
                sizeof(ansiVariableName));
    std::memcpy(data.data() + 0x6d0, ansiVariableValue,
                sizeof(ansiVariableValue));
    if (!expect(invoke("SetEnvironmentVariableA",
                       {base + 0x6a0, base + 0x6d0, 0, 0, 0, 0, 0, 0},
                       result) && result == 1,
                "SetEnvironmentVariableA must accept CP1252 values"))
        return 1;
    uint16_t wideVariableName[sizeof(ansiVariableName)]{};
    for (size_t i = 0; i < sizeof(ansiVariableName); ++i) {
        char character = ansiVariableName[i];
        if (character >= 'A' && character <= 'Z')
            character = static_cast<char>(character + ('a' - 'A'));
        wideVariableName[i] = static_cast<uint8_t>(character);
    }
    std::memcpy(data.data() + 0x700, wideVariableName,
                sizeof(wideVariableName));
    if (!expect(invoke("GetEnvironmentVariableW",
                       {base + 0x700, 0, 0, 0, 0, 0, 0, 0}, result) &&
                        result == 5,
                "GetEnvironmentVariableW size queries must include the NUL"))
        return 1;
    if (!expect(invoke("GetEnvironmentVariableW",
                       {base + 0x700, base + 0x740, 4, 0, 0, 0, 0, 0},
                       result) && result == 5,
                "small environment buffers must report the required size"))
        return 1;
    if (!expect(invoke("GetEnvironmentVariableW",
                       {base + 0x700, base + 0x740, 8, 0, 0, 0, 0, 0},
                       result) && result == 4,
                "GetEnvironmentVariableW must return characters excluding NUL"))
        return 1;
    uint16_t wideVariableValue[5]{};
    std::memcpy(wideVariableValue, data.data() + 0x740,
                sizeof(wideVariableValue));
    if (!expect(wideVariableValue[0] == 'c' &&
                        wideVariableValue[1] == 'a' &&
                        wideVariableValue[2] == 'f' &&
                        wideVariableValue[3] == 0x00e9 &&
                        wideVariableValue[4] == 0,
                "ANSI environment values must convert to UTF-16"))
        return 1;

    const char emptyVariableName[] = "ROTTR_EMPTY_VALUE";
    const char emptyVariable[] = "";
    std::memcpy(data.data() + 0x780, emptyVariableName,
                sizeof(emptyVariableName));
    std::memcpy(data.data() + 0x7a0, emptyVariable,
                sizeof(emptyVariable));
    uint16_t wideEmptyName[sizeof(emptyVariableName)]{};
    for (size_t i = 0; i < sizeof(emptyVariableName); ++i)
        wideEmptyName[i] = static_cast<uint8_t>(emptyVariableName[i]);
    std::memcpy(data.data() + 0x7c0, wideEmptyName, sizeof(wideEmptyName));
    if (!expect(invoke("SetEnvironmentVariableA",
                       {base + 0x780, base + 0x7a0, 0, 0, 0, 0, 0, 0},
                       result) && result == 1 &&
                        invoke("GetEnvironmentVariableW",
                               {base + 0x7c0, 0, 0, 0, 0, 0, 0, 0}, result) &&
                        result == 0 &&
                        invoke("GetLastError",
                               {0, 0, 0, 0, 0, 0, 0, 0}, result) &&
                        result == 0,
                "empty environment values must be distinct from missing names"))
        return 1;
    if (!expect(invoke("SetEnvironmentVariableA",
                       {base + 0x780, 0, 0, 0, 0, 0, 0, 0}, result) &&
                        result == 1 &&
                        invoke("GetEnvironmentVariableW",
                               {base + 0x7c0, 0, 0, 0, 0, 0, 0, 0}, result) &&
                        result == 0 &&
                        invoke("GetLastError",
                               {0, 0, 0, 0, 0, 0, 0, 0}, result) &&
                        result == 203,
                "a missing environment variable must report ERROR_ENVVAR_NOT_FOUND"))
        return 1;

    // Boot step 1: bink2w64.dll imports EncodePointer/DecodePointer before any
    // ROTTR.exe code runs. Both must exist and must round-trip a pointer.
    const uint64_t encodedInput = 0x1a2b3c4d5e6f7081ULL;
    if (!expect(invoke("EncodePointer", {encodedInput, 0, 0, 0, 0, 0, 0, 0},
                       result),
                "kernel32!EncodePointer must be exported"))
        return 1;
    const uint64_t encoded = result;
    if (!expect(invoke("DecodePointer", {encoded, 0, 0, 0, 0, 0, 0, 0},
                       result),
                "kernel32!DecodePointer must be exported"))
        return 1;
    if (!expect(result == encodedInput,
                "DecodePointer(EncodePointer(p)) must return p"))
        return 1;

    std::puts("OK");
    return 0;
}
