#include "rottr/x64_bridge.h"

#include <array>
#include <cstdint>
#include <cstdio>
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
        cpu.gpr[9] = args[2];
        cpu.gpr[10] = args[3];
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

    if (!expect(invoke("WideCharToMultiByte",
                       {65001, 0, wideOutput, 2, narrowOutput, 1, 0, 0},
                       result) && result == 0,
                "short conversion buffers must fail instead of truncating"))
        return 1;
    if (!expect(invoke("GetLastError", {0, 0, 0, 0, 0, 0, 0, 0}, result) &&
                    result == 122,
                "short conversion buffers must set ERROR_INSUFFICIENT_BUFFER"))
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
