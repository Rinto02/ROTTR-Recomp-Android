// Roadmap step 4: provide the CRT-facing kernel32 entry points.
// Pass: every name ucrtbase.dll imports resolves, and the CRT startup path
// (startup info, environment, LocalAlloc, thread lookup, wide FindFirstFile)
// behaves like Windows instead of trapping.
#include "rottr/x64_bridge.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

extern "C" {
namespace rottr {
uint64_t host_CreateFileA(uint64_t namePtr, uint64_t access, uint64_t share,
                          uint64_t sa, uint64_t disp, uint64_t flags,
                          uint64_t templateFile, uint64_t);
uint64_t host_ReadFile(uint64_t handle, uint64_t buffer, uint64_t bytesToRead,
                       uint64_t bytesRead, uint64_t overlapped, uint64_t,
                       uint64_t, uint64_t);
uint64_t host_CloseHandle(uint64_t handle, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_GetLastError(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t);
uint64_t host_GetCurrentThreadId(uint64_t, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_GetExitCodeThread(uint64_t handle, uint64_t exitCodePtr,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t);
uint64_t host_GetProcessHeap(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                             uint64_t, uint64_t, uint64_t);
uint64_t host_LocalAlloc(uint64_t flags, uint64_t bytes, uint64_t, uint64_t,
                         uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_LocalReAlloc(uint64_t block, uint64_t bytes, uint64_t flags,
                           uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_LocalFree(uint64_t block, uint64_t, uint64_t, uint64_t, uint64_t,
                        uint64_t, uint64_t, uint64_t);
uint64_t host_GetStartupInfoA(uint64_t startupInfo, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t);
uint64_t host_GetEnvironmentStringsA(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_FreeEnvironmentStringsA(uint64_t block, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t);
uint64_t host_GetStringTypeA(uint64_t codePage, uint64_t infoType,
                             uint64_t source, uint64_t count,
                             uint64_t charTypePtr, uint64_t, uint64_t,
                             uint64_t);
uint64_t host_SetHandleCount(uint64_t count, uint64_t, uint64_t, uint64_t,
                             uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_OpenThread(uint64_t access, uint64_t inherit, uint64_t threadId,
                         uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_GetThreadPriority(uint64_t handle, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_GetFileTime(uint64_t handle, uint64_t creationPtr,
                          uint64_t accessPtr, uint64_t writePtr, uint64_t,
                          uint64_t, uint64_t, uint64_t);
uint64_t host_SetFileTime(uint64_t handle, uint64_t creation, uint64_t accessPtr,
                          uint64_t writePtr, uint64_t, uint64_t, uint64_t,
                          uint64_t);
uint64_t host_LockFileEx(uint64_t handle, uint64_t flags, uint64_t,
                         uint64_t bytesLow, uint64_t bytesHigh,
                         uint64_t overlapped, uint64_t, uint64_t);
uint64_t host_UnlockFileEx(uint64_t handle, uint64_t, uint64_t, uint64_t bytesLow,
                           uint64_t bytesHigh, uint64_t overlapped, uint64_t,
                           uint64_t);
uint64_t host_SystemTimeToFileTime(uint64_t systemTimePtr, uint64_t fileTimePtr,
                                   uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t);
uint64_t host_FileTimeToSystemTime(uint64_t fileTimePtr, uint64_t systemTimePtr,
                                   uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t);
uint64_t host_HeapValidate(uint64_t heap, uint64_t, uint64_t block, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_HeapWalk(uint64_t heap, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t);
uint64_t host_HeapQueryInformation(uint64_t heap, uint64_t infoClass,
                                   uint64_t info, uint64_t infoLength,
                                   uint64_t returnLengthPtr, uint64_t, uint64_t,
                                   uint64_t);
uint64_t host_HeapCompact(uint64_t heap, uint64_t, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t);
uint64_t host_DuplicateHandle(uint64_t sourceProcess, uint64_t sourceHandle,
                              uint64_t targetProcess, uint64_t targetPtr,
                              uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_InitializeSListHead(uint64_t headPtr, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t);
uint64_t host_InterlockedPushEntrySList(uint64_t headPtr, uint64_t entryPtr,
                                        uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t);
uint64_t host_InterlockedPopEntrySList(uint64_t headPtr, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t);
uint64_t host_InterlockedFlushSList(uint64_t headPtr, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t);
uint64_t host_QueryDepthSList(uint64_t headPtr, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_GetConsoleMode(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                             uint64_t, uint64_t, uint64_t);
uint64_t host_GetConsoleCP(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t);
uint64_t host_SetConsoleCtrlHandler(uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t);
}  // namespace rottr
}

namespace {
[[maybe_unused]] bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

// /tmp does not exist in Termux; ROTTR_TEST_TMP points at a writable dir.
std::string testRoot() {
    const char* env = std::getenv("ROTTR_TEST_TMP");
    return std::string(env ? env : "/tmp") + "/rottr_step4_test";
}

std::u16string widen(const std::string& ascii) {
    return std::u16string(ascii.begin(), ascii.end());
}

constexpr uint64_t kGenericRead = 0x80000000ULL;
constexpr uint64_t kGenericWrite = 0x40000000ULL;

// 2001-02-03T04:05:06Z as a FILETIME.
constexpr uint64_t kKnownFileTime = 126256467060000000ULL;
}  // namespace

int main() {
    rottr::registerHostModules();

    // ---- Test 1: every step-4 name resolves through the kernel32 module ----
    static const char* const kStep4Names[] = {
            "LocalAlloc", "LocalFree", "LocalReAlloc", "GetStartupInfoA",
            "GetEnvironmentStrings", "GetEnvironmentStringsA",
            "FreeEnvironmentStringsA", "GetStringTypeA", "SetHandleCount",
            "OpenThread", "GetThreadPriority", "FindFirstFileW",
            "FindNextFileW", "FindFirstFileExW", "FindFirstFileExA",
            "MoveFileExW", "SetFileTime", "GetFileTime", "LockFileEx",
            "UnlockFileEx", "GetLogicalDrives", "GetDiskFreeSpaceW",
            "SetLocalTime", "SystemTimeToFileTime", "FileTimeToSystemTime",
            "SystemTimeToTzSpecificLocalTime",
            "TzSpecificLocalTimeToSystemTime", "Beep", "HeapValidate",
            "HeapWalk", "HeapQueryInformation", "HeapCompact",
            "FreeLibraryAndExitThread", "DuplicateHandle", "PeekNamedPipe",
            "GetConsoleMode", "SetConsoleMode", "GetConsoleCP",
            "SetConsoleCtrlHandler", "GetNumberOfConsoleInputEvents",
            "ReadConsoleInputW", "PeekConsoleInputA", "RtlUnwind",
            "RtlPcToFileHeader", "InitializeSListHead",
            "InterlockedPushEntrySList", "InterlockedPopEntrySList",
            "InterlockedFlushSList", "QueryDepthSList"};
    for (const char* name : kStep4Names) {
        if (!expect(rottr::resolveHostExport("kernel32.dll", name, 0, false) != 0,
                    name))
            return 1;
    }

    // ---- Test 2: LocalAlloc / LocalReAlloc / LocalFree ----
    uint64_t block = rottr::host_LocalAlloc(0x40, 8, 0, 0, 0, 0, 0, 0);
    if (!expect(block != 0, "LocalAlloc must return guest memory"))
        return 1;
    for (size_t i = 0; i < 8; ++i) {
        if (!expect(reinterpret_cast<uint8_t*>(block)[i] == 0,
                    "LMEM_ZEROINIT must clear the block"))
            return 1;
    }
    for (size_t i = 0; i < 8; ++i)
        reinterpret_cast<uint8_t*>(block)[i] = static_cast<uint8_t>(0x5a + i);
    const uint64_t grown =
            rottr::host_LocalReAlloc(block, 64, 0x40, 0, 0, 0, 0, 0);
    if (!expect(grown != 0, "LocalReAlloc must grow a local block"))
        return 1;
    for (size_t i = 0; i < 8; ++i) {
        if (!expect(reinterpret_cast<uint8_t*>(grown)[i] ==
                            static_cast<uint8_t>(0x5a + i),
                    "LocalReAlloc must preserve the original bytes"))
            return 1;
    }
    for (size_t i = 8; i < 64; ++i) {
        if (!expect(reinterpret_cast<uint8_t*>(grown)[i] == 0,
                    "LocalReAlloc with LMEM_ZEROINIT must clear new bytes"))
            return 1;
    }
    if (!expect(rottr::host_LocalFree(grown, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 0,
                "LocalFree must succeed and clear the last error"))
        return 1;
    if (!expect(rottr::host_LocalFree(grown, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 87,
                "LocalFree of a freed block must report ERROR_INVALID_PARAMETER"))
        return 1;
    if (!expect(rottr::host_LocalAlloc(0x2, 16, 0, 0, 0, 0, 0, 0) == 0 &&
                        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 87,
                "moveable LocalAlloc must fail instead of returning a handle"))
        return 1;

    // ---- Test 3: GetStartupInfoA fills a 104-byte STARTUPINFOA ----
    uint8_t startupInfo[104];
    std::memset(startupInfo, 0xcc, sizeof(startupInfo));
    if (!expect(rottr::host_GetStartupInfoA(
                        reinterpret_cast<uint64_t>(startupInfo),
                        0, 0, 0, 0, 0, 0, 0) == 1,
                "GetStartupInfoA must succeed"))
        return 1;
    uint32_t cb = 0;
    uint32_t startupFlags = 0;
    uint16_t showWindow = 0;
    std::memcpy(&cb, startupInfo, sizeof(cb));
    std::memcpy(&startupFlags, startupInfo + 60, sizeof(startupFlags));
    std::memcpy(&showWindow, startupInfo + 64, sizeof(showWindow));
    if (!expect(cb == 104, "STARTUPINFOA.cb must be sizeof(STARTUPINFOA)"))
        return 1;
    if (!expect((startupFlags & 0x1) != 0,
                "GetStartupInfoA must set STARTF_USESHOWWINDOW"))
        return 1;
    if (!expect(showWindow == 0xa, "GetStartupInfoA must request SW_SHOWDEFAULT"))
        return 1;

    // ---- Test 4: environment block round trip ----
    const uint64_t ansiEnv =
            rottr::host_GetEnvironmentStringsA(0, 0, 0, 0, 0, 0, 0, 0);
    if (!expect(ansiEnv != 0, "GetEnvironmentStringsA must return a block"))
        return 1;
    const char* cursor = reinterpret_cast<const char*>(ansiEnv);
    while (*cursor != '\0') {
        const char* end = std::strchr(cursor, '\0');
        if (!expect(end != nullptr && std::strchr(cursor, '=') != nullptr,
                    "each environment entry must be NAME=VALUE"))
            return 1;
        cursor = end + 1;
    }
    // The block is empty until the guest sets a variable, but it is always a
    // double-null terminated list, which is what the CRT startup probes for.
    if (!expect(cursor[1] == '\0',
                "the environment block must be double-null terminated"))
        return 1;
    if (!expect(rottr::host_FreeEnvironmentStringsA(
                        ansiEnv, 0, 0, 0, 0, 0, 0, 0) == 1,
                "FreeEnvironmentStringsA must release the block"))
        return 1;
    if (!expect(rottr::host_FreeEnvironmentStringsA(0, 0, 0, 0, 0, 0, 0, 0) ==
                        0,
                "FreeEnvironmentStringsA must reject a null block"))
        return 1;

    // ---- Test 5: GetStringTypeA classifies ANSI text ----
    const char* sample = "aZ1 !";
    uint16_t types[5] = {};
    if (!expect(rottr::host_GetStringTypeA(
                        0, 1, reinterpret_cast<uint64_t>(sample), -1,
                        reinterpret_cast<uint64_t>(types), 0, 0, 0) == 1,
                "GetStringTypeA must succeed for CT_CTYPE1"))
        return 1;
    constexpr uint16_t kUpper = 0x0001;
    constexpr uint16_t kLower = 0x0002;
    constexpr uint16_t kDigit = 0x0004;
    constexpr uint16_t kSpace = 0x0008;
    constexpr uint16_t kPunct = 0x0010;
    constexpr uint16_t kXdigit = 0x0080;
    constexpr uint16_t kAlpha = 0x0100;
    if (!expect((types[0] & (kAlpha | kLower)) == (kAlpha | kLower) &&
                        (types[0] & kUpper) == 0,
                "lowercase letters must be C1_ALPHA|C1_LOWER"))
        return 1;
    if (!expect((types[1] & (kAlpha | kUpper)) == (kAlpha | kUpper) &&
                        (types[1] & kLower) == 0,
                "uppercase letters must be C1_ALPHA|C1_UPPER"))
        return 1;
    if (!expect((types[2] & (kDigit | kXdigit)) == (kDigit | kXdigit),
                "digits must be C1_DIGIT|C1_XDIGIT"))
        return 1;
    if (!expect((types[3] & kSpace) != 0, "space must be C1_SPACE"))
        return 1;
    if (!expect((types[4] & kPunct) != 0, "punctuation must be C1_PUNCT"))
        return 1;
    if (!expect(rottr::host_GetStringTypeA(
                        0, 2, reinterpret_cast<uint64_t>(sample), 5,
                        reinterpret_cast<uint64_t>(types), 0, 0, 0) == 0 &&
                        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 1004,
                "GetStringTypeA must reject an unmodelled CT_CTYPE2 request"))
        return 1;

    // ---- Test 6: SetHandleCount ----
    if (!expect(rottr::host_SetHandleCount(2048, 0, 0, 0, 0, 0, 0, 0) == 2048,
                "SetHandleCount must report the usable handle count"))
        return 1;

    // ---- Test 7: OpenThread / GetThreadPriority / exit code ----
    const uint64_t threadId = rottr::host_GetCurrentThreadId(0, 0, 0, 0, 0, 0, 0, 0);
    const uint64_t threadHandle =
            rottr::host_OpenThread(0x40, 0, threadId, 0, 0, 0, 0, 0);
    if (!expect(threadHandle != 0 && threadHandle != static_cast<uint64_t>(-1),
                "OpenThread must open the calling thread"))
        return 1;
    if (!expect(rottr::host_GetThreadPriority(threadHandle, 0, 0, 0, 0, 0, 0, 0) ==
                        0,
                "GetThreadPriority must report THREAD_PRIORITY_NORMAL"))
        return 1;
    uint32_t exitCode = 0;
    if (!expect(rottr::host_GetExitCodeThread(
                        threadHandle, reinterpret_cast<uint64_t>(&exitCode),
                        0, 0, 0, 0, 0, 0) == 1 &&
                        exitCode == 259,
                "an OpenThread handle must still be STILL_ACTIVE"))
        return 1;
    if (!expect(rottr::host_CloseHandle(threadHandle, 0, 0, 0, 0, 0, 0, 0) == 1,
                "closing an OpenThread handle must succeed"))
        return 1;
    if (!expect(rottr::host_OpenThread(0, 0, 0xdeadbeef, 0, 0, 0, 0, 0) == 0 &&
                        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 87,
                "OpenThread must reject a thread id that is not in this process"))
        return 1;

    // ---- Test 8: heap introspection ----
    const uint64_t processHeap = rottr::host_GetProcessHeap(0, 0, 0, 0, 0, 0, 0, 0);
    const uint64_t probed = rottr::host_LocalAlloc(0, 32, 0, 0, 0, 0, 0, 0);
    if (!expect(rottr::host_HeapValidate(processHeap, 0, probed, 0, 0, 0, 0, 0) ==
                        1,
                "HeapValidate must accept a live allocation"))
        return 1;
    if (!expect(rottr::host_HeapValidate(processHeap, 0, probed + 1, 0, 0, 0, 0,
                                         0) == 0,
                "HeapValidate must reject a pointer it never handed out"))
        return 1;
    uint32_t compatibility = 0xffffffffU;
    uint32_t returned = 0;
    if (!expect(rottr::host_HeapQueryInformation(
                        processHeap, 0, reinterpret_cast<uint64_t>(&compatibility),
                        sizeof(compatibility), reinterpret_cast<uint64_t>(&returned),
                        0, 0, 0) == 1 &&
                        compatibility == 0 && returned == sizeof(uint32_t),
                "HeapQueryInformation must report the standard heap policy"))
        return 1;
    if (!expect(rottr::host_HeapWalk(processHeap, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 120,
                "HeapWalk must report ERROR_CALL_NOT_IMPLEMENTED"))
        return 1;
    if (!expect(rottr::host_HeapCompact(processHeap, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 120,
                "HeapCompact must report ERROR_CALL_NOT_IMPLEMENTED"))
        return 1;
    rottr::host_LocalFree(probed, 0, 0, 0, 0, 0, 0, 0);

    // ---- Test 9: FILETIME <-> SYSTEMTIME ----
    uint16_t systemTime[8] = {2001, 2, 6, 3, 4, 5, 6, 0};
    uint64_t fileTime = 0;
    if (!expect(rottr::host_SystemTimeToFileTime(
                        reinterpret_cast<uint64_t>(systemTime),
                        reinterpret_cast<uint64_t>(&fileTime), 0, 0, 0, 0, 0,
                        0) == 1 &&
                        fileTime == kKnownFileTime,
                "SystemTimeToFileTime must convert 2001-02-03T04:05:06Z"))
        return 1;
    uint16_t roundTrip[8] = {};
    if (!expect(rottr::host_FileTimeToSystemTime(
                        reinterpret_cast<uint64_t>(&fileTime),
                        reinterpret_cast<uint64_t>(roundTrip), 0, 0, 0, 0, 0,
                        0) == 1,
                "FileTimeToSystemTime must succeed"))
        return 1;
    if (!expect(std::memcmp(roundTrip, systemTime, sizeof(systemTime)) == 0,
                "SYSTEMTIME must survive a FILETIME round trip"))
        return 1;
    // 2000-02-29 exercises the leap-year rules in both directions.
    uint16_t leapDay[8] = {2000, 2, 2, 29, 23, 59, 59, 999};
    if (!expect(rottr::host_SystemTimeToFileTime(
                        reinterpret_cast<uint64_t>(leapDay),
                        reinterpret_cast<uint64_t>(&fileTime), 0, 0, 0, 0, 0,
                        0) == 1,
                "SystemTimeToFileTime must accept a leap day"))
        return 1;
    uint16_t leapRoundTrip[8] = {};
    if (!expect(rottr::host_FileTimeToSystemTime(
                        reinterpret_cast<uint64_t>(&fileTime),
                        reinterpret_cast<uint64_t>(leapRoundTrip), 0, 0, 0, 0,
                        0, 0) == 1 &&
                        std::memcmp(leapRoundTrip, leapDay, sizeof(leapDay)) == 0,
                "a leap day must survive a FILETIME round trip"))
        return 1;

    // ---- Test 10: SetFileTime / GetFileTime / LockFileEx ----
    const std::string testDirPath = testRoot();
    std::error_code directoryError;
    std::filesystem::create_directories(testDirPath, directoryError);
    if (directoryError) {
        std::fprintf(stderr, "cannot create test directory: %s\n",
                     directoryError.message().c_str());
        return 1;
    }
    const std::string timeFileStr = testDirPath + "/Time.txt";
    const std::string renameFromStr = testDirPath + "/RenameFrom.bin";
    const std::string renameToStr = testDirPath + "/RenameTo.bin";
    {
        FILE* f = std::fopen(timeFileStr.c_str(), "wb");
        if (!f) { std::fprintf(stderr, "cannot create time test file\n"); return 1; }
        std::fwrite("0123456789", 1, 10, f);
        std::fclose(f);
        f = std::fopen(renameFromStr.c_str(), "wb");
        if (!f) { std::fprintf(stderr, "cannot create rename test file\n"); return 1; }
        std::fclose(f);
    }
    const uint64_t timeHandle = rottr::host_CreateFileA(
            reinterpret_cast<uint64_t>(timeFileStr.c_str()),
            kGenericRead | kGenericWrite, 0, 0, 3, 0, 0, 0);
    if (!expect(timeHandle != 0 && timeHandle != static_cast<uint64_t>(-1),
                "CreateFileA must open the time test file"))
        return 1;
    const uint64_t written = kKnownFileTime;
    if (!expect(rottr::host_SetFileTime(timeHandle, 0, 0,
                                        reinterpret_cast<uint64_t>(&written),
                                        0, 0, 0, 0) == 1,
                "SetFileTime must accept a write timestamp"))
        return 1;
    uint64_t created = 1;
    uint64_t accessed = 1;
    uint64_t writtenBack = 0;
    if (!expect(rottr::host_GetFileTime(
                        timeHandle, reinterpret_cast<uint64_t>(&created),
                        reinterpret_cast<uint64_t>(&accessed),
                        reinterpret_cast<uint64_t>(&writtenBack), 0, 0, 0,
                        0) == 1,
                "GetFileTime must succeed on a disk handle"))
        return 1;
    if (!expect(writtenBack == written && created == 0,
                "GetFileTime must read back the timestamp that was set"))
        return 1;

    uint64_t overlapped[4] = {0, 0, 2, 0};  // offset 2 at bytes 16..23
    if (!expect(rottr::host_LockFileEx(timeHandle, 0x2, 0, 4, 0,
                                       reinterpret_cast<uint64_t>(overlapped),
                                       0, 0) == 1,
                "LockFileEx must lock a byte range"))
        return 1;
    if (!expect(rottr::host_UnlockFileEx(
                        timeHandle, 0, 0, 4, 0,
                        reinterpret_cast<uint64_t>(overlapped), 0, 0) == 1,
                "UnlockFileEx must release the byte range"))
        return 1;

    // DuplicateHandle after the original is closed still reads through its own
    // descriptor (the CRT duplicates stdin/stdout this way).
    uint64_t duplicate = 0;
    if (!expect(rottr::host_DuplicateHandle(
                        0, timeHandle, 0, reinterpret_cast<uint64_t>(&duplicate),
                        0x100, 0, 0, 0) == 1 &&
                        duplicate != 0,
                "DuplicateHandle must duplicate a file handle"))
        return 1;
    rottr::host_CloseHandle(timeHandle, 0, 0, 0, 0, 0, 0, 0);
    uint8_t text[4] = {};
    uint32_t bytesRead = 0;
    if (!expect(rottr::host_ReadFile(
                        duplicate, reinterpret_cast<uint64_t>(text), 4,
                        reinterpret_cast<uint64_t>(&bytesRead), 0, 0, 0, 0) == 1 &&
                        bytesRead == 4 && std::memcmp(text, "0123", 4) == 0,
                "a duplicated handle must keep working after CloseHandle"))
        return 1;
    rottr::host_CloseHandle(duplicate, 0, 0, 0, 0, 0, 0, 0);
    std::error_code cleanupError;
    std::filesystem::remove(timeFileStr, cleanupError);

    // ---- Test 11: SLIST operations ----
    uint64_t listHead[2] = {0, 0};
    struct Entry {
        uint64_t next;
        uint64_t value;
    } first = {0, 111}, second = {0, 222};
    if (!expect(rottr::host_InitializeSListHead(
                        reinterpret_cast<uint64_t>(listHead), 0, 0, 0, 0, 0, 0,
                        0) == 0 &&
                        listHead[0] == 0,
                "InitializeSListHead must empty the header"))
        return 1;
    rottr::host_InterlockedPushEntrySList(reinterpret_cast<uint64_t>(listHead),
                                          reinterpret_cast<uint64_t>(&first),
                                          0, 0, 0, 0, 0, 0);
    rottr::host_InterlockedPushEntrySList(reinterpret_cast<uint64_t>(listHead),
                                          reinterpret_cast<uint64_t>(&second),
                                          0, 0, 0, 0, 0, 0);
    if (!expect(rottr::host_QueryDepthSList(
                        reinterpret_cast<uint64_t>(listHead), 0, 0, 0, 0, 0, 0,
                        0) == 3,
                "QueryDepthSList must report depth + 1"))
        return 1;
    if (!expect(rottr::host_InterlockedPopEntrySList(
                        reinterpret_cast<uint64_t>(listHead), 0, 0, 0, 0, 0, 0,
                        0) == reinterpret_cast<uint64_t>(&second) &&
                        second.next == reinterpret_cast<uint64_t>(&first),
                "InterlockedPopEntrySList must pop the last pushed entry"))
        return 1;
    if (!expect(rottr::host_InterlockedFlushSList(
                        reinterpret_cast<uint64_t>(listHead), 0, 0, 0, 0, 0, 0,
                        0) == reinterpret_cast<uint64_t>(&first) &&
                        listHead[0] == 0,
                "InterlockedFlushSList must return the remaining entry"))
        return 1;

    // ---- Test 12: no console, but registration is accepted ----
    if (!expect(rottr::host_GetConsoleMode(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 6,
                "GetConsoleMode must report ERROR_INVALID_HANDLE"))
        return 1;
    if (!expect(rottr::host_GetConsoleCP(0, 0, 0, 0, 0, 0, 0, 0) == 65001,
                "GetConsoleCP must match the runtime UTF-8 code page"))
        return 1;
    if (!expect(rottr::host_SetConsoleCtrlHandler(0, 0, 0, 0, 0, 0, 0, 0) == 1,
                "SetConsoleCtrlHandler must accept a handler"))
        return 1;

    // ---- Test 13: wide directory search and wide moves ----
    for (const char* name : {"Alpha.txt", "Beta.txt"}) {
        const std::string path = testDirPath + "/" + name;
        FILE* f = std::fopen(path.c_str(), "wb");
        if (!f) { std::fprintf(stderr, "cannot create %s\n", name); return 1; }
        std::fwrite("hello", 1, 5, f);
        std::fclose(f);
    }

    std::vector<uint8_t> guestData(0x1000, 0);
    const uint64_t guestBase = reinterpret_cast<uint64_t>(guestData.data());
    rottr::X64GuestMemory guestMemory{
        guestBase, guestData.data(), guestData.size(), true, true};
    rottr_cpu guestCpu{};
    guestCpu.gpr[4] = guestBase + 0x800;
    constexpr size_t kFindDataOffset = 0x400;
    auto invoke = [&](const char* api, const std::vector<uint64_t>& args) {
        guestCpu.gpr[1] = 0;
        guestCpu.gpr[2] = 0;
        guestCpu.gpr[9] = 0;
        guestCpu.gpr[10] = 0;
        const uint64_t zeroStack[4] = {0, 0, 0, 0};
        std::memcpy(guestData.data() + 0x828, zeroStack, sizeof(zeroStack));
        // RCX, RDX, R8, R9
        uint64_t* registers[4] = {&guestCpu.gpr[1], &guestCpu.gpr[2],
                                  &guestCpu.gpr[9], &guestCpu.gpr[10]};
        for (size_t i = 0; i < args.size() && i < 4; ++i)
            *registers[i] = args[i];
        uint64_t stackArgs[4] = {0, 0, 0, 0};
        for (size_t i = 4; i < args.size() && i < 8; ++i)
            stackArgs[i - 4] = args[i];
        std::memcpy(guestData.data() + 0x828, stackArgs, sizeof(stackArgs));
        const uint64_t proc = rottr::resolveHostExport("kernel32.dll", api, 0, false);
        uint64_t result = 0;
        if (proc == 0 || !rottr::callHostProc(proc, guestCpu, guestMemory, result))
            return static_cast<uint64_t>(-1);
        return result;
    };
    auto writeWide = [&](size_t offset, const std::u16string& text) {
        std::memcpy(guestData.data() + offset, text.data(),
                    text.size() * sizeof(char16_t));
        guestData[offset + text.size() * 2] = 0;
        guestData[offset + text.size() * 2 + 1] = 0;
    };
    auto readWideField = [&](size_t offset, size_t units) {
        std::u16string text;
        for (size_t i = 0; i < units; ++i) {
            const uint16_t unit = static_cast<uint16_t>(
                    guestData[offset + i * 2] |
                    (guestData[offset + i * 2 + 1] << 8));
            if (unit == 0) break;
            text.push_back(static_cast<char16_t>(unit));
        }
        return text;
    };

    // A variable the guest sets shows up in the ANSI block the CRT reads.
    std::fill(guestData.begin(), guestData.end(), 0);
    writeWide(0x100, u"ROTTR_STEP4");
    writeWide(0x200, u"1");
    if (!expect(invoke("SetEnvironmentVariableW",
                       {guestBase + 0x100, guestBase + 0x200}) == 1,
                "SetEnvironmentVariableW must succeed"))
        return 1;
    const uint64_t seededEnv =
            rottr::host_GetEnvironmentStringsA(0, 0, 0, 0, 0, 0, 0, 0);
    if (!expect(seededEnv != 0, "GetEnvironmentStringsA must return a block"))
        return 1;
    size_t seededLength = 0;
    while (reinterpret_cast<const char*>(seededEnv)[seededLength] != '\0' ||
           reinterpret_cast<const char*>(seededEnv)[seededLength + 1] != '\0')
        ++seededLength;
    const std::string seededBlock(reinterpret_cast<const char*>(seededEnv),
                                  seededLength);
    if (!expect(seededBlock.find("ROTTR_STEP4=1") != std::string::npos,
                "the environment block must contain a variable the guest set"))
        return 1;
    if (!expect(rottr::host_FreeEnvironmentStringsA(
                        seededEnv, 0, 0, 0, 0, 0, 0, 0) == 1,
                "the seeded environment block must be freeable"))
        return 1;

    constexpr size_t kDirectoryOffset = 0x100;
    std::fill(guestData.begin(), guestData.end(), 0);
    writeWide(kDirectoryOffset, widen(testDirPath));
    const uint64_t findHandle = invoke(
            "FindFirstFileW",
            {guestBase + kDirectoryOffset, guestBase + kFindDataOffset});
    if (!expect(findHandle != 0 && findHandle != static_cast<uint64_t>(-1),
                "FindFirstFileW must open a directory listing"))
        return 1;
    size_t listed = 0;
    bool sawAlpha = false;
    while (true) {
        std::u16string name = readWideField(kFindDataOffset + 44, 260);
        if (name.empty()) {
            std::fprintf(stderr, "  empty entry from FindFirstFileW\n");
            return 1;
        }
        uint32_t attributes = 0;
        std::memcpy(&attributes, guestData.data() + kFindDataOffset, 4);
        if (!expect((attributes & 0x10) == 0,
                    "a listed file must not be marked as a directory"))
            return 1;
        if (listed == 0) {
            uint32_t sizeHigh = 0;
            uint32_t sizeLow = 0;
            std::memcpy(&sizeHigh, guestData.data() + kFindDataOffset + 28, 4);
            std::memcpy(&sizeLow, guestData.data() + kFindDataOffset + 32, 4);
            if (!expect(sizeHigh == 0 && sizeLow == 5,
                        "WIN32_FIND_DATAW must carry the file size"))
                return 1;
            if (!expect(guestData[kFindDataOffset + 44 + 260 * 2 + 1] == 0 &&
                                guestData[kFindDataOffset + 591] == 0,
                        "WIN32_FIND_DATAW must be zeroed up to 592 bytes"))
                return 1;
        }
        if (name == u"Alpha.txt") sawAlpha = true;
        ++listed;
        std::fill(guestData.begin() + kFindDataOffset,
                  guestData.begin() + kFindDataOffset + 592, 0);
        if (invoke("FindNextFileW",
                   {findHandle, guestBase + kFindDataOffset}) != 1)
            break;
    }
    if (!expect(rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 18,
                "FindNextFileW must end with ERROR_NO_MORE_FILES"))
        return 1;
    if (!expect(sawAlpha && listed >= 2,
                "FindFirstFileW/FindNextFileW must list every file"))
        return 1;
    rottr::host_CloseHandle(findHandle, 0, 0, 0, 0, 0, 0, 0);

    std::fill(guestData.begin(), guestData.end(), 0);
    writeWide(kDirectoryOffset, widen(testDirPath));
    if (!expect(invoke("FindFirstFileExW",
                       {guestBase + kDirectoryOffset, 0,
                        guestBase + kFindDataOffset, 0, 0, 0}) !=
                        static_cast<uint64_t>(-1),
                "FindFirstFileExW must accept FindExInfoStandard"))
        return 1;
    if (!expect(invoke("FindFirstFileExW",
                       {guestBase + kDirectoryOffset, 3,
                        guestBase + kFindDataOffset, 0, 0, 0}) == 0 &&
                        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 87,
                "FindFirstFileExW must reject an unknown info level"))
        return 1;
    if (!expect(invoke("FindFirstFileW",
                       {guestBase + kDirectoryOffset + 0x40,
                        guestBase + kFindDataOffset}) ==
                        static_cast<uint64_t>(-1) &&
                        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 2,
                "FindFirstFileW must report ERROR_FILE_NOT_FOUND for a missing "
                "directory"))
        return 1;

    constexpr size_t kSourceOffset = 0x100;
    constexpr size_t kTargetOffset = 0x200;
    std::fill(guestData.begin(), guestData.end(), 0);
    writeWide(kSourceOffset, widen(renameFromStr));
    writeWide(kTargetOffset, widen(renameToStr));
    if (!expect(invoke("MoveFileExW",
                       {guestBase + kSourceOffset, guestBase + kTargetOffset,
                        0x1}) == 1 &&
                        !std::filesystem::exists(renameFromStr) &&
                        std::filesystem::exists(renameToStr),
                "MoveFileExW must rename with MOVEFILE_REPLACE_EXISTING"))
        return 1;
    if (!expect(invoke("MoveFileExW",
                       {guestBase + kTargetOffset, guestBase + kSourceOffset,
                        0x4}) == 0 &&
                        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 120,
                "MoveFileExW must refuse MOVEFILE_DELAY_UNTIL_REBOOT"))
        return 1;
    std::filesystem::remove(renameToStr, cleanupError);

    // ---- Test 14: disk free space on the test volume ----
    std::fill(guestData.begin(), guestData.end(), 0);
    writeWide(kDirectoryOffset, widen(testDirPath));
    const uint32_t outputs[4] = {0, 0, 0, 0};
    std::memcpy(guestData.data() + 0x500, outputs, sizeof(outputs));
    if (!expect(invoke("GetDiskFreeSpaceW",
                       {guestBase + kDirectoryOffset, guestBase + 0x500,
                        guestBase + 0x508, guestBase + 0x510,
                        guestBase + 0x518}) == 1,
                "GetDiskFreeSpaceW must succeed for a real directory"))
        return 1;
    uint32_t sectorsPerCluster = 0;
    uint32_t bytesPerSector = 0;
    uint32_t freeClusters = 0;
    uint32_t totalClusters = 0;
    std::memcpy(&sectorsPerCluster, guestData.data() + 0x500, 4);
    std::memcpy(&bytesPerSector, guestData.data() + 0x508, 4);
    std::memcpy(&freeClusters, guestData.data() + 0x510, 4);
    std::memcpy(&totalClusters, guestData.data() + 0x518, 4);
    if (!expect(sectorsPerCluster != 0 && bytesPerSector == 512 &&
                        totalClusters != 0 && freeClusters <= totalClusters,
                "GetDiskFreeSpaceW must report a consistent geometry"))
        return 1;

    std::error_code removeError;
    std::filesystem::remove_all(testDirPath, removeError);
    std::puts("OK");
    return 0;
}
