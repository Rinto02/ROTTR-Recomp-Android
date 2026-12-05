#include "rottr/win32_host.h"
#include "rottr/x64_bridge.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unistd.h>
#include <vector>

namespace rottr {
extern "C" uint64_t host_GetCommandLineA(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetCommandLineW(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetProcessTimes(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetThreadTimes(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_OpenProcess(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_SetPriorityClass(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_SetThreadErrorMode(uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_SetHandleInformation(uint64_t, uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_TerminateThread(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetCurrentThreadId(uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetLastError(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetCurrentPackageId(uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t);
extern "C" uint64_t host_CloseHandle(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_FlushProcessWriteBuffers(uint64_t, uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_DebugBreak(uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_SetEvent(uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_WaitForSingleObject(uint64_t, uint64_t, uint64_t, uint64_t,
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

    std::vector<uint8_t> guestData(0x2000, 0);
    const uint64_t guestBase =
            reinterpret_cast<uint64_t>(guestData.data());
    rottr::X64GuestMemory guestMemory{
            guestBase, guestData.data(), guestData.size(), true, true};
    rottr_cpu guestCpu{};
    guestCpu.gpr[4] = guestBase + 0x1000;
    auto invoke = [&](const char* api, uint64_t rcx, uint64_t rdx,
                      uint64_t r8, uint64_t r9,
                      const uint64_t stackArgs[4]) {
        guestCpu.gpr[1] = rcx;
        guestCpu.gpr[2] = rdx;
        guestCpu.gpr[8] = r8;
        guestCpu.gpr[9] = r9;
        std::memcpy(guestData.data() + 0x1028, stackArgs,
                    sizeof(uint64_t) * 4);
        const uint64_t address =
                rottr::resolveHostExport("kernel32.dll", api, 0, false);
        uint64_t result = 0;
        if (address == 0 ||
            !rottr::callHostProc(address, guestCpu, guestMemory, result))
            return static_cast<uint64_t>(-1);
        return result;
    };
    const uint64_t creationAddress = guestBase + 0x100;
    const uint64_t exitAddress = guestBase + 0x108;
    const uint64_t kernelAddress = guestBase + 0x110;
    const uint64_t userAddress = guestBase + 0x118;
    if (rottr::host_GetProcessTimes(
                static_cast<uint64_t>(-1), creationAddress, exitAddress,
                kernelAddress, userAddress, 0, 0, 0) != 1) {
        std::fprintf(stderr, "GetProcessTimes failed for current process\n");
        return 1;
    }
    uint64_t processCreation = 0;
    std::memcpy(&processCreation, guestData.data() + 0x100,
                sizeof(processCreation));
    if (processCreation == 0) {
        std::fprintf(stderr, "GetProcessTimes returned no process creation time\n");
        return 1;
    }

    const uint64_t processHandle = rottr::host_OpenProcess(
            0x1000, 0, static_cast<uint64_t>(::getpid()), 0, 0, 0, 0, 0);
    if (processHandle == 0 ||
        rottr::host_GetProcessTimes(processHandle, creationAddress, exitAddress,
                                    kernelAddress, userAddress, 0, 0, 0) != 1) {
        std::fprintf(stderr, "OpenProcess/GetProcessTimes failed for self\n");
        return 1;
    }
    if (rottr::host_SetPriorityClass(processHandle, 0x20, 0, 0, 0, 0, 0, 0) != 0 ||
        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) != 50) {
        std::fprintf(stderr, "unsupported process priority class must fail honestly\n");
        return 1;
    }
    if (rottr::host_SetHandleInformation(
                processHandle, 0x2, 0x2, 0, 0, 0, 0, 0) != 1 ||
        rottr::host_CloseHandle(processHandle, 0, 0, 0, 0, 0, 0, 0) != 0 ||
        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) != 5 ||
        rottr::host_SetHandleInformation(
                processHandle, 0x2, 0, 0, 0, 0, 0, 0) != 1 ||
        rottr::host_CloseHandle(processHandle, 0, 0, 0, 0, 0, 0, 0) != 1) {
        std::fprintf(stderr, "SetHandleInformation protect-close behavior failed\n");
        return 1;
    }
    if (rottr::host_OpenProcess(0x1000, 0, 0, 0, 0, 0, 0, 0) != 0 ||
        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) != 87) {
        std::fprintf(stderr, "OpenProcess must reject an invalid process id\n");
        return 1;
    }

    const uint32_t firstMode = 0x1U | 0x8000U;
    const uint32_t secondMode = 0x2U;
    const uint64_t modeOutput = guestBase + 0x130;
    if (rottr::host_SetThreadErrorMode(firstMode, modeOutput, 0, 0, 0, 0, 0, 0) != 1 ||
        rottr::host_SetThreadErrorMode(secondMode, modeOutput, 0, 0, 0, 0, 0, 0) != 1) {
        std::fprintf(stderr, "SetThreadErrorMode rejected supported modes\n");
        return 1;
    }
    uint32_t previousMode = 0;
    std::memcpy(&previousMode, guestData.data() + 0x130, sizeof(previousMode));
    if (previousMode != firstMode ||
        rottr::host_SetThreadErrorMode(0x10000, 0, 0, 0, 0, 0, 0, 0) != 0 ||
        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) != 87) {
        std::fprintf(stderr, "SetThreadErrorMode did not preserve/validate mode state\n");
        return 1;
    }

    if (rottr::host_GetThreadTimes(
                static_cast<uint64_t>(-2), creationAddress, exitAddress,
                kernelAddress, userAddress, 0, 0, 0) != 1) {
        std::fprintf(stderr, "GetThreadTimes failed for current thread\n");
        return 1;
    }
    const uint64_t currentThreadId = rottr::host_GetCurrentThreadId(
            0, 0, 0, 0, 0, 0, 0, 0);
    const uint64_t threadStack[4] = {};
    const uint64_t threadHandle = invoke(
            "OpenThread", 0x1000, 0, currentThreadId, 0, threadStack);
    if (threadHandle == 0 || threadHandle == static_cast<uint64_t>(-1) ||
        rottr::host_GetThreadTimes(threadHandle, creationAddress, exitAddress,
                                   kernelAddress, userAddress, 0, 0, 0) != 1 ||
        rottr::host_CloseHandle(threadHandle, 0, 0, 0, 0, 0, 0, 0) != 1) {
        std::fprintf(stderr, "OpenThread/GetThreadTimes failed for current thread\n");
        return 1;
    }

    const std::u16string eventName = u"RottrProcessTestEvent";
    std::memcpy(guestData.data() + 0x200, eventName.data(),
                eventName.size() * sizeof(char16_t));
    const uint64_t eventNameAddress = guestBase + 0x200;
    const uint64_t createEventAddress =
            rottr::resolveHostExport("kernel32.dll", "CreateEventW", 0, false);
    uint64_t namedEvent = 0;
    guestCpu.gpr[1] = 0;
    guestCpu.gpr[2] = 1;
    guestCpu.gpr[8] = 0;
    guestCpu.gpr[9] = eventNameAddress;
    if (!rottr::callHostProc(createEventAddress, guestCpu, guestMemory,
                             namedEvent) ||
        createEventAddress == 0 || namedEvent == 0) {
        std::fprintf(stderr, "CreateEventW failed for named event\n");
        return 1;
    }
    const uint64_t openEventAddress =
            rottr::resolveHostExport("kernel32.dll", "OpenEventW", 0, false);
    guestCpu.gpr[1] = 0x1f0003;
    guestCpu.gpr[2] = 0;
    guestCpu.gpr[8] = eventNameAddress;
    guestCpu.gpr[9] = 0;
    uint64_t openedEvent = 0;
    if (openEventAddress == 0 ||
        !rottr::callHostProc(openEventAddress, guestCpu, guestMemory,
                             openedEvent) ||
        openedEvent == 0 ||
        rottr::host_SetEvent(namedEvent, 0, 0, 0, 0, 0, 0, 0) != 1 ||
        rottr::host_WaitForSingleObject(
                openedEvent, 0, 0, 0, 0, 0, 0, 0) != 0) {
        std::fprintf(stderr, "OpenEventW must open and share the named event\n");
        return 1;
    }
    rottr::host_CloseHandle(openedEvent, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_CloseHandle(namedEvent, 0, 0, 0, 0, 0, 0, 0);

    const char ansiEventName[] = "RottrProcessTestAnsiEvent";
    std::memcpy(guestData.data() + 0x280, ansiEventName,
                sizeof(ansiEventName));
    const uint64_t ansiEventNameAddress = guestBase + 0x280;
    const uint64_t createEventAAddress =
            rottr::resolveHostExport("kernel32.dll", "CreateEventA", 0, false);
    guestCpu.gpr[1] = 0;
    guestCpu.gpr[2] = 0;
    guestCpu.gpr[8] = 0;
    guestCpu.gpr[9] = ansiEventNameAddress;
    uint64_t ansiEvent = 0;
    if (createEventAAddress == 0 ||
        !rottr::callHostProc(createEventAAddress, guestCpu, guestMemory,
                             ansiEvent) ||
        ansiEvent == 0) {
        std::fprintf(stderr, "CreateEventA failed for named event\n");
        return 1;
    }
    const uint64_t openEventAAddress =
            rottr::resolveHostExport("kernel32.dll", "OpenEventA", 0, false);
    guestCpu.gpr[1] = 0x1f0003;
    guestCpu.gpr[2] = 0;
    guestCpu.gpr[8] = ansiEventNameAddress;
    guestCpu.gpr[9] = 0;
    uint64_t openedAnsiEvent = 0;
    if (openEventAAddress == 0 ||
        !rottr::callHostProc(openEventAAddress, guestCpu, guestMemory,
                             openedAnsiEvent) ||
        openedAnsiEvent == 0 ||
        rottr::host_SetEvent(ansiEvent, 0, 0, 0, 0, 0, 0, 0) != 1 ||
        rottr::host_WaitForSingleObject(
                openedAnsiEvent, 0, 0, 0, 0, 0, 0, 0) != 0) {
        std::fprintf(stderr, "OpenEventA must open and share the named event\n");
        return 1;
    }
    rottr::host_CloseHandle(openedAnsiEvent, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_CloseHandle(ansiEvent, 0, 0, 0, 0, 0, 0, 0);

    const uint64_t computerNameLengthAddress = guestBase + 0x140;
    uint32_t computerNameCapacity = 255;
    std::memcpy(guestData.data() + 0x140, &computerNameCapacity,
                sizeof(computerNameCapacity));
    const uint64_t computerNameAddress = guestBase + 0x300;
    const uint64_t getComputerNameAddress =
            rottr::resolveHostExport("kernel32.dll", "GetComputerNameW", 0, false);
    guestCpu.gpr[1] = computerNameAddress;
    guestCpu.gpr[2] = computerNameLengthAddress;
    guestCpu.gpr[8] = guestCpu.gpr[9] = 0;
    uint64_t computerNameResult = 0;
    if (getComputerNameAddress == 0 ||
        !rottr::callHostProc(getComputerNameAddress, guestCpu, guestMemory,
                             computerNameResult) ||
        computerNameResult != 1) {
        std::fprintf(stderr, "GetComputerNameW failed\n");
        return 1;
    }
    uint32_t computerNameLength = 0;
    std::memcpy(&computerNameLength, guestData.data() + 0x140,
                sizeof(computerNameLength));
    if (computerNameLength == 0 ||
        reinterpret_cast<uint16_t*>(guestData.data() + 0x300)
                        [computerNameLength] != 0) {
        std::fprintf(stderr, "GetComputerNameW returned an invalid name\n");
        return 1;
    }
    if (rottr::host_FlushProcessWriteBuffers(0, 0, 0, 0, 0, 0, 0, 0) != 1 ||
        rottr::host_DebugBreak(0, 0, 0, 0, 0, 0, 0, 0) != 0 ||
        rottr::host_TerminateThread(0, 0, 0, 0, 0, 0, 0, 0) != 0 ||
        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) != 6) {
        std::fprintf(stderr, "process barriers or unsupported APIs returned wrong results\n");
        return 1;
    }

    // A4: the app is not packaged, so GetCurrentPackageId must return
    // APPMODEL_ERROR_NO_PACKAGE (15700), zero the length and set LastError;
    // success here would let a caller wait for package data that cannot exist.
    {
        uint32_t packageLength = 0x7fffffffU;
        uint8_t packageBuffer[64] = {};
        const uint64_t result = rottr::host_GetCurrentPackageId(
                reinterpret_cast<uint64_t>(&packageLength),
                reinterpret_cast<uint64_t>(packageBuffer), 0, 0, 0, 0, 0, 0);
        if (result != 15700) {
            std::fprintf(stderr, "GetCurrentPackageId returned %llu\n",
                         static_cast<unsigned long long>(result));
            return 1;
        }
        if (packageLength != 0 ||
            rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) != 15700) {
            std::fprintf(stderr, "GetCurrentPackageId must clear the length "
                                 "and set APPMODEL_ERROR_NO_PACKAGE\n");
            return 1;
        }
    }

    std::puts("PASS: GetCommandLineA/W expose and clear guest process command lines");
    return 0;
}
