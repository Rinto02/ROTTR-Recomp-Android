// Roadmap step 44: system APIs the game calls. All values come from the host
// or from documented defaults; no call blocks on the network.

#include "rottr/x64_bridge.h"
#include "rottr/win32_host.h"

#include <cerrno>
#include <map>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <time.h>
#include <sys/statvfs.h>
#include <unistd.h>

extern "C" uint64_t host_CompareStringW(uint64_t locale, uint64_t compareFlags,
                                         uint64_t lpString1, uint64_t cchString1,
                                         uint64_t lpString2, uint64_t cchString2,
                                         uint64_t retFlags, uint64_t,
                                         uint64_t);
extern "C" uint64_t host_EnumSystemLocalesW(uint64_t lpLocaleEnumFunc, uint64_t flags,
                                              uint64_t, uint64_t,
                                              uint64_t, uint64_t);
extern "C" uint64_t host_FlsAlloc(uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_FlsFree(uint64_t flsIndex, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_FlsGetValue(uint64_t flsIndex, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_FlsSetValue(uint64_t flsIndex, uint64_t value, uint64_t,
                                       uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t);
extern "C" uint64_t host_FormatMessageA(uint64_t dwFlags, uint64_t lpSource,
                                          uint64_t dwMessageId, uint64_t dwLanguageId,
                                          uint64_t lpBuffer, uint64_t nSize,
                                          uint64_t vaList, uint64_t);
extern "C" uint64_t host_FormatMessageW(uint64_t dwFlags, uint64_t lpSource,
                                          uint64_t dwMessageId, uint64_t dwLanguageId,
                                          uint64_t lpBuffer, uint64_t nSize,
                                          uint64_t vaList, uint64_t);
extern "C" uint64_t host_FreeEnvironmentStringsW(uint64_t envBlock, uint64_t,
                                                 uint64_t, uint64_t,
                                                 uint64_t, uint64_t,
                                                 uint64_t, uint64_t);
extern "C" uint64_t host_GetACP(uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetCPInfo(uint64_t codePage, uint64_t lpCpInfo,
                                    uint64_t, uint64_t,
                                    uint64_t, uint64_t,
                                    uint64_t, uint64_t);
extern "C" uint64_t host_GetCurrentDirectoryA(uint64_t nBufferLength,
                                                uint64_t lpBuffer, uint64_t,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t);
extern "C" uint64_t host_GetCurrentDirectoryW(uint64_t nBufferLength,
                                                uint64_t lpBuffer, uint64_t,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t);
extern "C" uint64_t host_GetEnvironmentStringsW(uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t);
extern "C" uint64_t host_GetFileAttributesA(uint64_t lpFileName, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetFileInformationByHandle(uint64_t hFile,
                                                    uint64_t lpFileInformation,
                                                    uint64_t, uint64_t,
                                                    uint64_t, uint64_t,
                                                    uint64_t, uint64_t);
extern "C" uint64_t host_GetFinalPathNameByHandleW(uint64_t hFile,
                                                   uint64_t lpFileName,
                                                   uint64_t nFileNameLength,
                                                   uint64_t, uint64_t);
extern "C" uint64_t host_GetModuleFileNameA(uint64_t hModule, uint64_t lpFilename,
                                              uint64_t nSize, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetModuleFileNameW(uint64_t hModule, uint64_t lpFilename,
                                              uint64_t nSize, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetNativeSystemInfo(uint64_t lpSystemInfo,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t,
                                              uint64_t, uint64_t);
extern "C" uint64_t host_GetOEMCP(uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetProductInfo(uint64_t osMajorVersion, uint64_t osMinorVersion,
                                         uint64_t spMajorVersion, uint64_t spMinorVersion,
                                         uint64_t, uint64_t,
                                         uint64_t, uint64_t);
extern "C" uint64_t host_GetStartupInfoW(uint64_t lpStartupInfo, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t);
extern "C" uint64_t host_GetStringTypeW(uint64_t charSet, uint64_t lpCharType,
                                         uint64_t charCount, uint64_t flags,
                                         uint64_t lpCharTypes, uint64_t,
                                         uint64_t, uint64_t);
extern "C" uint64_t host_GetSystemDefaultLangID(uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t);
extern "C" uint64_t host_GetThreadId(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetUserDefaultLCID(uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t);
extern "C" uint64_t host_IsValidCodePage(uint64_t codePage, uint64_t flags,
                                          uint64_t, uint64_t,
                                          uint64_t, uint64_t);
extern "C" uint64_t host_IsValidLocale(uint64_t locale, uint64_t flags,
                                        uint64_t, uint64_t,
                                        uint64_t, uint64_t);
extern "C" uint64_t host_LCMapStringW(uint64_t locale, uint64_t lcMapFlags,
                                        uint64_t lpSrcString, uint64_t cchSrc,
                                        uint64_t lpDestBuf, uint64_t cchDest,
                                        uint64_t, uint64_t);
extern "C" uint64_t host_ResumeThread(uint64_t handle, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t);
extern "C" uint64_t host_SetCurrentDirectoryA(uint64_t pathPtr, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_SetCurrentDirectoryW(uint64_t pathPtr, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_SetEnvironmentVariableW(uint64_t namePtr, uint64_t valuePtr,
                                                  uint64_t, uint64_t,
                                                  uint64_t, uint64_t,
                                                  uint64_t, uint64_t);
extern "C" uint64_t host_SuspendThread(uint64_t handle, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t);
extern "C" uint64_t host_GetVolumeInformationW(uint64_t lpRootPathName, uint64_t lpVolumeNameBuffer, uint64_t nVolumeNameLength, uint64_t lpVolumeSerialNumber, uint64_t lpMaximumComponentLength, uint64_t lpFileSystemFlags, uint64_t lpFileSystemNameBuffer, uint64_t nFileSystemNameLength);
extern "C" uint64_t host_TerminateProcess(uint64_t hProcess, uint64_t exitCode,
                                          uint64_t, uint64_t,
                                          uint64_t, uint64_t,
                                          uint64_t, uint64_t);
extern "C" uint64_t host_VerifyVersionInfoW(uint64_t lpVersionInformation,
                                             uint64_t dwType,
                                             uint64_t conditions,
                                             uint64_t);

namespace rottr {
namespace {

void writeU16(uint8_t* base, size_t offset, uint16_t value) {
    std::memcpy(base + offset, &value, sizeof(value));
}

void writeU32(uint8_t* base, size_t offset, uint32_t value) {
    std::memcpy(base + offset, &value, sizeof(value));
}

void writeU64(uint8_t* base, size_t offset, uint64_t value) {
    std::memcpy(base + offset, &value, sizeof(value));
}

void writeSystemTime(uint8_t* base, const struct tm& value) {
    writeU16(base, 0, static_cast<uint16_t>(value.tm_year + 1900));
    writeU16(base, 2, static_cast<uint16_t>(value.tm_mon + 1));
    writeU16(base, 4, static_cast<uint16_t>(value.tm_wday));
    writeU16(base, 6, static_cast<uint16_t>(value.tm_mday));
    writeU16(base, 8, static_cast<uint16_t>(value.tm_hour));
    writeU16(base, 10, static_cast<uint16_t>(value.tm_min));
    writeU16(base, 12, static_cast<uint16_t>(value.tm_sec));
    writeU16(base, 14, 0);
}

uint32_t copyName(const char* source, uint64_t buffer, uint64_t sizePtr) {
    if (sizePtr == 0) return 0;
    uint32_t capacity = *reinterpret_cast<uint32_t*>(sizePtr);
    const uint32_t required = static_cast<uint32_t>(std::strlen(source) + 1);
    if (buffer == 0 || capacity < required) {
        *reinterpret_cast<uint32_t*>(sizePtr) = required;
        return 0;
    }
    std::memcpy(reinterpret_cast<void*>(buffer), source, required);
    *reinterpret_cast<uint32_t*>(sizePtr) = required - 1;
    return 1;
}

}  // namespace

extern "C" uint64_t host_GetSystemInfo(uint64_t infoPtr, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t) {
    if (infoPtr == 0) return 0;
    auto* info = reinterpret_cast<uint8_t*>(infoPtr);
    std::memset(info, 0, 48);
    writeU16(info, 0, 9);   // PROCESSOR_ARCHITECTURE_AMD64
    writeU32(info, 4, 4096);  // dwPageSize
    writeU64(info, 8, 0x10000ULL);
    writeU64(info, 16, 0x7ffffeffffULL);
    const long processors = sysconf(_SC_NPROCESSORS_ONLN);
    const uint32_t count = processors > 0 ? static_cast<uint32_t>(processors) : 1;
    writeU64(info, 24, count >= 64 ? ~0ULL : ((1ULL << count) - 1ULL));
    writeU32(info, 32, count);
    writeU32(info, 36, 8664);       // PROCESSOR_AMD_X8664
    writeU32(info, 40, 65536);      // dwAllocationGranularity
    writeU16(info, 44, 6);          // wProcessorLevel
    writeU16(info, 46, 0x3a09);     // wProcessorRevision
    return 0;
}

extern "C" uint64_t host_GetVersionExA(uint64_t versionPtr, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t) {
    if (versionPtr == 0) return 0;
    auto* version = reinterpret_cast<uint8_t*>(versionPtr);
    writeU32(version, 4, 10);
    writeU32(version, 8, 0);
    writeU32(version, 12, 19045);
    writeU32(version, 16, 2);  // VER_PLATFORM_WIN32_NT
    return 1;
}

extern "C" uint64_t host_GetComputerNameA(uint64_t buffer, uint64_t sizePtr,
                                          uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t) {
    char name[256] = {};
    if (gethostname(name, sizeof(name) - 1) != 0 || name[0] == '\0') {
        std::snprintf(name, sizeof(name), "android");
    }
    return copyName(name, buffer, sizePtr);
}

extern "C" uint64_t host_GetUserNameA(uint64_t buffer, uint64_t sizePtr, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
    const char* user = getlogin();
    if (user == nullptr || user[0] == '\0') user = getenv("USER");
    if (user == nullptr || user[0] == '\0') user = "player";
    return copyName(user, buffer, sizePtr);
}

extern "C" uint64_t host_GetSystemTime(uint64_t timePtr, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t) {
    if (timePtr == 0) return 0;
    const std::time_t now = std::time(nullptr);
    struct tm value{};
    gmtime_r(&now, &value);
    writeSystemTime(reinterpret_cast<uint8_t*>(timePtr), value);
    return 0;
}

extern "C" uint64_t host_GetLocalTime(uint64_t timePtr, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
    if (timePtr == 0) return 0;
    const std::time_t now = std::time(nullptr);
    struct tm value{};
    localtime_r(&now, &value);
    writeSystemTime(reinterpret_cast<uint8_t*>(timePtr), value);
    return 0;
}

extern "C" uint64_t host_GetSystemTimeAsFileTime(uint64_t fileTimePtr, uint64_t,
                                                 uint64_t, uint64_t, uint64_t,
                                                 uint64_t, uint64_t, uint64_t) {
    if (fileTimePtr == 0) return 0;
    const uint64_t unixSeconds = static_cast<uint64_t>(std::time(nullptr));
    const uint64_t value = (unixSeconds + 11644473600ULL) * 10000000ULL;
    writeU64(reinterpret_cast<uint8_t*>(fileTimePtr), 0, value);
    return 0;
}

// A4: the precise variant reads the host's realtime clock instead of the
// second-resolution `time()` that GetSystemTimeAsFileTime uses. FILETIME is
// 100 ns ticks since 1601-01-01; clock_gettime supplies nanoseconds, so the
// value still moves between two calls inside the same second.
extern "C" uint64_t host_GetSystemTimePreciseAsFileTime(
        uint64_t fileTimePtr, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t) {
    if (fileTimePtr == 0) return 0;
    struct timespec now{};
    if (clock_gettime(CLOCK_REALTIME, &now) != 0) {
        // No host clock: leave the guest buffer untouched rather than claiming
        // a timestamp it did not read.
        return 0;
    }
    const uint64_t value =
            (static_cast<uint64_t>(now.tv_sec) + 11644473600ULL) * 10000000ULL +
            static_cast<uint64_t>(now.tv_nsec) / 100ULL;
    writeU64(reinterpret_cast<uint8_t*>(fileTimePtr), 0, value);
    return 0;
}

// A4: the app has no MSIX/package identity, so the documented result is
// APPMODEL_ERROR_NO_PACKAGE (15700) and a zero buffer length. Returning success
// or a fabricated package id would hide that from the guest.
extern "C" uint64_t host_GetCurrentPackageId(uint64_t bufferLengthPtr,
                                            uint64_t /*buffer*/, uint64_t,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t) {
    if (bufferLengthPtr != 0) {
        const uint32_t zero = 0;
        std::memcpy(reinterpret_cast<void*>(bufferLengthPtr), &zero,
                    sizeof(zero));
    }
    // SetLastError so a guest that checks GetLastError after the return code
    // sees the same value.
    setGuestLastError(15700);  // APPMODEL_ERROR_NO_PACKAGE
    return 15700;
}

extern "C" uint64_t host_GetTimeZoneInformation(uint64_t infoPtr, uint64_t,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t, uint64_t) {
    if (infoPtr != 0) std::memset(reinterpret_cast<void*>(infoPtr), 0, 172);
    return 0;  // TIME_ZONE_ID_UNKNOWN
}

// Defined in win32_host.cpp.
extern "C" uint64_t host_GetDriveTypeA(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t);

extern "C" uint64_t host_GetDiskFreeSpaceExA(uint64_t pathPtr, uint64_t freePtr,
                                             uint64_t totalPtr, uint64_t totalFreePtr,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t) {
    const char* path = reinterpret_cast<const char*>(pathPtr);
    struct statvfs stats{};
    if (statvfs(path != nullptr && path[0] != '\0' ? path : "/", &stats) != 0) {
        return 0;  // caller observes GetLastError from the host layer
    }
    const uint64_t total = static_cast<uint64_t>(stats.f_blocks) * stats.f_frsize;
    const uint64_t free = static_cast<uint64_t>(stats.f_bavail) * stats.f_frsize;
    if (freePtr != 0) writeU64(reinterpret_cast<uint8_t*>(freePtr), 0, free);
    if (totalPtr != 0) writeU64(reinterpret_cast<uint8_t*>(totalPtr), 0, total);
    if (totalFreePtr != 0) writeU64(reinterpret_cast<uint8_t*>(totalFreePtr), 0, free);
    return 1;
}

extern "C" uint64_t host_GetSystemDirectoryA(uint64_t buffer, uint64_t size,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t, uint64_t) {
    const char* value = "C:\\Windows\\System32";
    const size_t length = std::strlen(value) + 1;
    if (buffer == 0 || size < length) return static_cast<uint64_t>(length);
    std::memcpy(reinterpret_cast<void*>(buffer), value, length);
    return length - 1;
}

extern "C" uint64_t host_GetWindowsDirectoryA(uint64_t buffer, uint64_t size,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t) {
    const char* value = "C:\\Windows";
    const size_t length = std::strlen(value) + 1;
    if (buffer == 0 || size < length) return static_cast<uint64_t>(length);
    std::memcpy(reinterpret_cast<void*>(buffer), value, length);
    return length - 1;
}

extern "C" uint64_t host_GlobalMemoryStatusEx(uint64_t statusPtr, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t) {
    if (statusPtr == 0) return 0;
    auto* status = reinterpret_cast<uint8_t*>(statusPtr);
    const uint64_t pageSize = static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
    const uint64_t pages = static_cast<uint64_t>(sysconf(_SC_PHYS_PAGES));
    uint64_t availablePages = pages / 2;
#ifdef _SC_AVPHYS_PAGES
    const long availableCount = sysconf(_SC_AVPHYS_PAGES);
    if (availableCount > 0) availablePages = static_cast<uint64_t>(availableCount);
#endif
    const uint64_t total = pages * pageSize;
    const uint64_t available = availablePages * pageSize;
    writeU32(status, 0, 64);
    writeU32(status, 4, total != 0
                            ? static_cast<uint32_t>((total - available) * 100 / total)
                            : 0);
    writeU64(status, 8, total);
    writeU64(status, 16, available);
    writeU64(status, 24, total);
    writeU64(status, 32, available);
    writeU64(status, 40, 0x7ffffffffffULL);
    writeU64(status, 48, 0x7ffffffffffULL);
    writeU64(status, 56, 0);
    return 1;
}

extern "C" uint64_t host_IsProcessorFeaturePresent(uint64_t feature, uint64_t,
                                                   uint64_t, uint64_t, uint64_t,
                                                   uint64_t, uint64_t, uint64_t) {
    // PF_FASTFAIL_AVAILABLE (23): the executor implements `int 29h`, and the
    // C runtime uses it for its fatal errors. Reporting it lets the guest raise
    // a fast-fail whose code (ECX) is recorded instead of walking the unwinder.
    // No other CPU feature is advertised before it is implemented.
    return static_cast<uint32_t>(feature) == 23U ? 1 : 0;
}

extern "C" uint64_t host_GetActiveProcessorCount(uint64_t, uint64_t, uint64_t,
                                                 uint64_t, uint64_t, uint64_t,
                                                 uint64_t, uint64_t) {
    const long processors = sysconf(_SC_NPROCESSORS_ONLN);
    return processors > 0 ? static_cast<uint64_t>(processors) : 1;
}

// ---- K3.4: processor topology ----
// LogicalProcessorInformation reports one ProcessorCore entry per online CPU.
// GROUP_AFFINITY layout: Mask(u64) | Group(u16) | Reserved(u16).
extern "C" uint64_t host_GetLogicalProcessorInformation(
        uint64_t buffer, uint64_t returnLengthPtr, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t) {
    if (returnLengthPtr == 0) return 0;
    const long processors = sysconf(_SC_NPROCESSORS_ONLN);
    const int n = processors > 0 ? processors : 1;
    const size_t entrySize = 20;  // 4 relationship + 4 pad + 12 GROUP_AFFINITY
    const size_t needed = static_cast<size_t>(n) * entrySize;
    uint32_t capacity = 0;
    std::memcpy(&capacity, reinterpret_cast<void*>(returnLengthPtr),
                sizeof(capacity));
    if (static_cast<size_t>(capacity) < needed) {
        uint64_t need = needed;
        std::memcpy(reinterpret_cast<void*>(returnLengthPtr), &need,
                    sizeof(need));
        return 0;  // ERROR_INSUFFICIENT_BUFFER
    }
    if (buffer != 0) {
        for (int i = 0; i < n; ++i) {
            uint8_t* p = reinterpret_cast<uint8_t*>(buffer) + i * entrySize;
            const uint32_t rel = 0;  // ProcessorCore
            const uint64_t mask = 1ULL << i;
            const uint16_t group = 0;
            const uint16_t reserved = 0;
            std::memcpy(p, &rel, sizeof(rel));
            p += 4;
            std::memset(p, 0, 4);  // padding
            p += 4;
            std::memcpy(p, &mask, sizeof(mask));
            p += 8;
            std::memcpy(p, &group, sizeof(group));
            p += 2;
            std::memcpy(p, &reserved, sizeof(reserved));
        }
        std::memcpy(reinterpret_cast<void*>(returnLengthPtr), &needed,
                    sizeof(needed));
    } else {
        std::memcpy(reinterpret_cast<void*>(returnLengthPtr), &needed,
                    sizeof(needed));
    }
    return 1;
}

// Per-thread affinity mask.  Each entry maps a Windows thread handle to a
// mask of processor bit indices (bit i set => CPU i allowed).  Defaults to all
// online processors.
namespace {
std::map<uint64_t, uint64_t> g_threadAffinity;
std::mutex g_threadAffinityMutex;
uint64_t allProcessorsMask() {
    const long count = sysconf(_SC_NPROCESSORS_ONLN);
    const int n = count > 0 ? count : 1;
    uint64_t mask = 0;
    for (int i = 0; i < n && i < 64; ++i) mask |= (1ULL << i);
    return mask;
}
uint64_t currentThreadHandle() { return static_cast<uint64_t>(pthread_self()); }
}  // namespace

uint64_t currentThreadHandleOrPseudo(uint64_t threadHandle) {
    // Windows pseudo-handle -2 (GetCurrentThread()) or 0 => current native thread.
    if (threadHandle == static_cast<uint64_t>(-2) || threadHandle == 0)
        return currentThreadHandle();
    return threadHandle;
}

extern "C" uint64_t host_SetThreadAffinityMask(uint64_t threadHandle,
                                               uint64_t mask, uint64_t,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(g_threadAffinityMutex);
    if (mask == 0) return 0;
    const uint64_t h = currentThreadHandleOrPseudo(threadHandle);
    uint64_t previous = allProcessorsMask();
    auto it = g_threadAffinity.find(h);
    if (it != g_threadAffinity.end()) previous = it->second;
    g_threadAffinity[h] = mask;
    return previous;
}
extern "C" uint64_t host_GetThreadAffinityMask(uint64_t threadHandle,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t) {
    std::lock_guard<std::mutex> lock(g_threadAffinityMutex);
    const uint64_t h = currentThreadHandleOrPseudo(threadHandle);
    auto it = g_threadAffinity.find(h);
    if (it != g_threadAffinity.end()) return it->second;
    return allProcessorsMask();
}
extern "C" uint64_t host_GetProcessAffinityMask(uint64_t /*processHandle*/,
                                                uint64_t processMaskPtr,
                                                uint64_t systemMaskPtr,
                                                uint64_t, uint64_t,
                                                uint64_t, uint64_t, uint64_t) {
    const uint64_t systemMask = allProcessorsMask();
    if (processMaskPtr != 0)
        writeU64(reinterpret_cast<uint8_t*>(processMaskPtr), 0, systemMask);
    if (systemMaskPtr != 0)
        writeU64(reinterpret_cast<uint8_t*>(systemMaskPtr), 0, systemMask);
    return 1;
}

extern "C" uint64_t host_GetSystemPowerStatus(uint64_t statusPtr, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t) {
    if (statusPtr == 0) return 0;
    auto* status = reinterpret_cast<uint8_t*>(statusPtr);
    std::memset(status, 0, 12);
    status[0] = 255;  // ACLineStatus unknown
    status[1] = 255;  // BatteryFlag unknown
    status[2] = 255;  // BatteryLifePercent unknown
    writeU32(status, 4, 0xffffffffU);
    writeU32(status, 8, 0xffffffffU);
    return 1;
}

void registerSystemHostModule() {
    HostModule module;
    module.name = "kernel32.dll";
    module.exportsByName = {
        {"GetSystemInfo", reinterpret_cast<uint64_t>(&host_GetSystemInfo)},
        {"GetVersionExA", reinterpret_cast<uint64_t>(&host_GetVersionExA)},
        {"GetComputerNameA", reinterpret_cast<uint64_t>(&host_GetComputerNameA)},
        {"GetUserNameA", reinterpret_cast<uint64_t>(&host_GetUserNameA)},
        {"GetSystemTime", reinterpret_cast<uint64_t>(&host_GetSystemTime)},
        {"GetLocalTime", reinterpret_cast<uint64_t>(&host_GetLocalTime)},
        {"GetSystemTimeAsFileTime", reinterpret_cast<uint64_t>(&host_GetSystemTimeAsFileTime)},
        {"GetSystemTimePreciseAsFileTime",
         reinterpret_cast<uint64_t>(&host_GetSystemTimePreciseAsFileTime)},
        {"GetCurrentPackageId", reinterpret_cast<uint64_t>(&host_GetCurrentPackageId)},
        {"GetTimeZoneInformation", reinterpret_cast<uint64_t>(&host_GetTimeZoneInformation)},
        {"GetDriveTypeA", reinterpret_cast<uint64_t>(&host_GetDriveTypeA)},
        {"GetDiskFreeSpaceExA", reinterpret_cast<uint64_t>(&host_GetDiskFreeSpaceExA)},
        {"GetSystemDirectoryA", reinterpret_cast<uint64_t>(&host_GetSystemDirectoryA)},
        {"GetWindowsDirectoryA", reinterpret_cast<uint64_t>(&host_GetWindowsDirectoryA)},
        {"GlobalMemoryStatusEx", reinterpret_cast<uint64_t>(&host_GlobalMemoryStatusEx)},
        {"IsProcessorFeaturePresent", reinterpret_cast<uint64_t>(&host_IsProcessorFeaturePresent)},
        {"GetActiveProcessorCount", reinterpret_cast<uint64_t>(&host_GetActiveProcessorCount)},
        {"GetLogicalProcessorInformation", reinterpret_cast<uint64_t>(&host_GetLogicalProcessorInformation)},
        {"GetProcessAffinityMask", reinterpret_cast<uint64_t>(&host_GetProcessAffinityMask)},
        {"GetThreadAffinityMask", reinterpret_cast<uint64_t>(&host_GetThreadAffinityMask)},
        {"SetThreadAffinityMask", reinterpret_cast<uint64_t>(&host_SetThreadAffinityMask)},
        {"GetSystemPowerStatus", reinterpret_cast<uint64_t>(&host_GetSystemPowerStatus)},
    };
    std::lock_guard<std::mutex> lock(hostModulesMutex());
    hostModules().push_back(std::move(module));
}

}  // namespace rottr
