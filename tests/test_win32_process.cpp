#include "rottr/win32_host.h"
#include "rottr/x64_bridge.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace rottr {
extern "C" uint64_t host_GetCommandLineA(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetCommandLineW(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t);
}

int main() {
    const char ansi[] = "\"ROTTR.exe\"";
    const uint16_t wide[] = {'"', 'R', 'O', 'T', 'T', 'R', '.', 'e', 'x', 'e', '"', 0};
    rottr::setGuestProcessCommandLine(
            reinterpret_cast<uintptr_t>(ansi),
            reinterpret_cast<uintptr_t>(wide));
    const uint64_t actualAnsi = rottr::host_GetCommandLineA(0, 0, 0, 0, 0, 0, 0, 0);
    const uint64_t actualWide = rottr::host_GetCommandLineW(0, 0, 0, 0, 0, 0, 0, 0);
    if (actualAnsi != reinterpret_cast<uintptr_t>(ansi) ||
        actualWide != reinterpret_cast<uintptr_t>(wide) ||
        std::strcmp(reinterpret_cast<const char*>(actualAnsi), ansi) != 0 ||
        std::memcmp(reinterpret_cast<const void*>(actualWide), wide, sizeof(wide)) != 0) {
        std::fprintf(stderr, "GetCommandLineA/W did not return the process buffers\n");
        return 1;
    }
    rottr::setGuestProcessCommandLine(0, 0);
    if (rottr::host_GetCommandLineA(0, 0, 0, 0, 0, 0, 0, 0) != 0 ||
        rottr::host_GetCommandLineW(0, 0, 0, 0, 0, 0, 0, 0) != 0) {
        std::fprintf(stderr, "GetCommandLineA/W retained stale process buffers\n");
        return 1;
    }
    rottr::ensureHostModulesRegistered();
    const uint64_t exitProcessAddress = rottr::resolveHostExport(
            "kernel32.dll", "ExitProcess", 0, false);
    const rottr::HostProc exitProcess =
            rottr::resolveHostCallProc(exitProcessAddress);
    if (exitProcessAddress == 0 || exitProcess == nullptr) {
        std::fprintf(stderr, "ExitProcess host bridge was not registered\n");
        return 1;
    }
    rottr::resetExitRequest();
    exitProcess(37, 0, 0, 0, 0, 0, 0, 0);
    if (!rottr::isExitRequested() || rottr::getExitCode() != 37 ||
        !rottr::x64ExecutionStopRequested()) {
        std::fprintf(stderr, "ExitProcess did not publish its exit code and stop request\\n");
        return 1;
    }
    rottr::resetExitRequest();
    rottr::resetX64ExecutionStop();
    std::puts("PASS: GetCommandLineA/W expose and clear guest process command lines");
    return 0;
}
