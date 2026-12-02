// S22: named pipes are unavailable on Android. Every entry point must return
// its documented failure value and set a specific error, and must resolve from
// kernel32.dll.
#include "rottr/x64_bridge.h"

#include <cstdint>
#include <cstdio>

extern "C" {
namespace rottr {
uint64_t host_CreateNamedPipeA(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t);
uint64_t host_ConnectNamedPipe(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t);
uint64_t host_DisconnectNamedPipe(uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_CallNamedPipeA(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                             uint64_t, uint64_t, uint64_t);
uint64_t host_CallNamedPipeW(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                             uint64_t, uint64_t, uint64_t);
uint64_t host_TransactNamedPipe(uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_WaitNamedPipeA(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                             uint64_t, uint64_t, uint64_t);
uint64_t host_WaitNamedPipeW(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                             uint64_t, uint64_t, uint64_t);
uint64_t host_GetLastError(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t);
}  // namespace rottr
}

namespace {
bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

uint32_t lastError() {
    return static_cast<uint32_t>(
            rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0));
}
}

int main() {
    rottr::registerHostModules();

    static const char* const kNames[] = {
            "ConnectNamedPipe", "DisconnectNamedPipe", "CallNamedPipeA",
            "CallNamedPipeW", "TransactNamedPipe", "WaitNamedPipeA",
            "WaitNamedPipeW", "CreateNamedPipeA", "CreateNamedPipeW",
    };
    for (const char* name : kNames) {
        if (!expect(rottr::resolveHostExport("kernel32.dll", name, 0, false) != 0,
                    name))
            return 1;
    }

    // No pipe can be created, so every handle-addressed call fails.
    if (!expect(rottr::host_CreateNamedPipeA(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                        lastError() == 120,
                "CreateNamedPipeA must fail with ERROR_CALL_NOT_IMPLEMENTED"))
        return 1;
    if (!expect(rottr::host_ConnectNamedPipe(0x1234, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                        lastError() == 6,
                "ConnectNamedPipe must fail with ERROR_INVALID_HANDLE"))
        return 1;
    if (!expect(rottr::host_DisconnectNamedPipe(0x1234, 0, 0, 0, 0, 0, 0, 0) ==
                        0 &&
                        lastError() == 6,
                "DisconnectNamedPipe must fail with ERROR_INVALID_HANDLE"))
        return 1;
    if (!expect(rottr::host_TransactNamedPipe(0x1234, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                        lastError() == 6,
                "TransactNamedPipe must fail with ERROR_INVALID_HANDLE"))
        return 1;
    if (!expect(rottr::host_CallNamedPipeA(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                        lastError() == 2,
                "CallNamedPipeA must fail with ERROR_FILE_NOT_FOUND"))
        return 1;
    if (!expect(rottr::host_CallNamedPipeW(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                        lastError() == 2,
                "CallNamedPipeW must fail with ERROR_FILE_NOT_FOUND"))
        return 1;
    if (!expect(rottr::host_WaitNamedPipeA(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                        lastError() == 2,
                "WaitNamedPipeA must fail with ERROR_FILE_NOT_FOUND"))
        return 1;
    if (!expect(rottr::host_WaitNamedPipeW(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                        lastError() == 2,
                "WaitNamedPipeW must fail with ERROR_FILE_NOT_FOUND"))
        return 1;

    std::puts("OK");
    return 0;
}
