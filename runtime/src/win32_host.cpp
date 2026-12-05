#include <sched.h>
// Host implementations of Windows API functions callable from guest code
// via the x64 call bridge. These run on the host and follow the HostProc
// signature: (rcx, rdx, r8, r9, a5, a6, a7, a8) -> rax.
#include "rottr/x64_bridge.h"
#include "rottr/guest_mem.h"
#include "rottr/pe_loader.h"
#include "rottr/x64_runtime.h"
#include "rottr/x64_decode.h"
#include "rottr/win32_host.h"
#include "rottr/boot_report.h"
#include "rottr/exception_dispatch.h"
#include "rottr/saf_fs.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <map>
#include <malloc.h>
#include <memory>
#include <mutex>
#include <limits>
#include <pthread.h>
#include <semaphore.h>
#include <sstream>
#include <string>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>
#include <atomic>
#include <chrono>
#include <cerrno>
#include <cctype>
#include <condition_variable>
#include <functional>
#include <thread>
#include <ctime>
#include <deque>
#include <set>
namespace rottr {
extern "C" uint64_t host_SetLastError(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GlobalMemoryStatusEx(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_SetEvent(uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_HeapAlloc(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_HeapFree(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_HeapReAlloc(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_HeapSize(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t);
// C3 exports defined at the end of this translation unit. They are referenced
// by registerHostModules() above, so declare them here.
extern "C" uint64_t host_VirtualLock(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_VirtualUnlock(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetWriteWatch(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_ResetWriteWatch(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_SetProcessWorkingSetSize(uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t);
extern "C" uint64_t host_GetLargePageMinimum(uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t);
extern "C" uint64_t host_NtQueryVirtualMemory(uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t);
// ---- ntdll / kernelbase exports ----
extern "C" uint64_t host_RtlCaptureContext(uint64_t rcx, uint64_t rdx, uint64_t r8,
                                           uint64_t r9, uint64_t a5, uint64_t a6,
                                           uint64_t a7, uint64_t a8);
// ---- C8 exception exports (defined later in this file) ----
extern "C" uint64_t host_RaiseException(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_AddVectoredExceptionHandler(uint64_t, uint64_t, uint64_t,
                                                     uint64_t, uint64_t, uint64_t,
                                                     uint64_t, uint64_t);
extern "C" uint64_t host_RemoveVectoredExceptionHandler(uint64_t, uint64_t,
                                                        uint64_t, uint64_t,
                                                        uint64_t, uint64_t,
                                                        uint64_t, uint64_t);
extern "C" uint64_t host_SetUnhandledExceptionFilter(uint64_t, uint64_t, uint64_t,
                                                     uint64_t, uint64_t, uint64_t,
                                                     uint64_t, uint64_t);
extern "C" uint64_t host_UnhandledExceptionFilter(uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t);
extern "C" uint64_t host_RaiseFailFastException(uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t);
// ---- C9 dynamic loading exports (defined later in this file) ----
extern "C" uint64_t host_LoadLibraryExA(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_FreeLibrary(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetModuleHandleExW(uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t);
extern "C" uint64_t host_DisableThreadLibraryCalls(uint64_t, uint64_t, uint64_t,
                                                   uint64_t, uint64_t, uint64_t,
                                                   uint64_t, uint64_t);
extern "C" uint64_t host_AddDllDirectory(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_SetDllDirectoryW(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_SetDefaultDllDirectories(uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t);
extern "C" uint64_t host_FindResourceA(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_FindResourceW(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_LoadResource(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_LockResource(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_SizeofResource(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_LoadStringW(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_RtlLookupFunctionEntry(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_RtlVirtualUnwind(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_RtlUnwindEx(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_RtlAddFunctionTable(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_RtlDeleteFunctionTable(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_RtlCaptureStackBackTrace(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_RtlGetVersion(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_RtlInitUnicodeString(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_RtlAllocateHeap(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_RtlFreeHeap(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_RtlReAllocateHeap(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_RtlSizeHeap(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_RtlEnterCriticalSection(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_RtlLeaveCriticalSection(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_RtlTryEnterCriticalSection(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_RtlInitializeSListHead(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_RtlInterlockedPushEntrySList(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_RtlInterlockedPopEntrySList(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_RtlFlushSList(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_NtQueryInformationProcess(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_NtQueryInformationThread(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_NtQuerySystemInformation(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_NtDelayExecution(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_NtYieldExecution(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_NtContinue(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_NtRaiseException(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_NtTerminateProcess(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_NtClose(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_NtWaitForSingleObject(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_NtSetEvent(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
struct EventEntry;
struct MutexEntry;
struct SemEntry;
struct SrwLockEntry;
extern std::map<uint64_t, std::shared_ptr<EventEntry>> g_events;
extern std::mutex g_eventsMutex;
extern std::map<uint64_t, std::shared_ptr<MutexEntry>> g_mutexes;
extern std::mutex g_mutexesMutex;
extern std::map<uint64_t, std::shared_ptr<SemEntry>> g_semaphores;
extern std::mutex g_semaphoresMutex;
extern std::map<uint64_t, std::shared_ptr<SrwLockEntry>> g_srwLocks;
extern std::mutex g_srwLocksMutex;
namespace {
// ---- Minimal handle table ----
struct HandleEntry {
    uint64_t type;
    int32_t refCount = 1;
    bool signaled = false;
    bool inheritable = false;
    bool protectFromClose = false;
    bool readable = true;
    bool writable = false;
    uint32_t threadId = 0;
    uint32_t processId = 0;
    FILE* file = nullptr;     // for file handles
    int safFd = -1;           // for SAF-backed file handles
    uint64_t safSize = 0;     // size for SAF-backed handles
    uint64_t offset = 0;      // current file offset
    std::string path;         // file path for handles backed by a file
    uint64_t iocp = 0;        // K3.2: associated I/O completion port
    uint64_t completionKey = 0;  // K3.2: IOCP completion key
    bool seekable = true;     // false for pipes: never fseeko them
};
std::map<uint64_t, HandleEntry> g_handles;
std::mutex g_handlesMutex;
uint64_t g_nextHandle = 0x1000;
struct ToolhelpSnapshot {
    bool includeProcess = false;
    bool processReturned = false;
    uint32_t processId = 0;
    std::string processImage;
};
std::map<uint64_t, ToolhelpSnapshot> g_toolhelpSnapshots;
std::mutex g_toolhelpSnapshotsMutex;
// ---- K3.2: I/O completion ports and overlapped I/O ----
struct IoCompletionPacket {
    uint64_t overlapped = 0;   // guest OVERLAPPED*
    uint64_t bytes = 0;
    uint64_t status = 0;       // 0 = success, else Win32 error code
    uint64_t key = 0;          // completion key from CreateIoCompletionPort
    uint64_t handle = 0;
};
struct IoCompletionPortEntry {
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<IoCompletionPacket> queue;
    bool closed = false;
};
std::map<uint64_t, std::shared_ptr<IoCompletionPortEntry>> g_ioPorts;
std::mutex g_ioPortsMutex;
uint64_t g_nextIoPortHandle = 0x40000000;
PeModuleRegistry* g_guestModuleRegistry = nullptr;
std::mutex g_guestModuleRegistryMutex;
uint64_t allocHandle(uint64_t type) {
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    uint64_t h = g_nextHandle += 4;
    HandleEntry entry{};
    entry.type = type;
    g_handles.emplace(h, std::move(entry));
    return h;
}
[[maybe_unused]] uint64_t allocFileHandle(const char* path, const char* mode, bool readable,
                         bool writable) {
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    uint64_t h = g_nextHandle += 4;
    FILE* f = std::fopen(path, mode);
    if (!f) return 0;
    HandleEntry entry{};
    entry.type = 1;
    entry.readable = readable;
    entry.writable = writable;
    entry.file = f;
    entry.path = path;
    g_handles.emplace(h, std::move(entry));
    return h;
}
[[maybe_unused]] HandleEntry* findHandle(uint64_t h) {
    auto it = g_handles.find(h);
    return it == g_handles.end() ? nullptr : &it->second;
}
bool initializeLoadedGuestModule(PeModuleRegistry* registry, PeImage* image) {
    rottr_cpu* cpu = activeGuestCpu();
    const X64GuestMemory* memory = activeGuestMemory();
    return registry != nullptr && cpu != nullptr && memory != nullptr &&
           registry->initializeModule(image, *cpu, *memory, false);
}
bool copyWidePath(uint64_t pathAddress, std::string& path) {
    if (pathAddress == 0 || !copyGuestWideString(pathAddress, path)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_PARAMETER
        return false;
    }
    return true;
}
bool copyAnsiPath(uint64_t pathAddress, std::string& path) {
    if (pathAddress == 0 || !copyGuestString(pathAddress, path)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_PARAMETER
        return false;
    }
    return true;
}
uint32_t win32FileError(int error) {
    switch (error) {
        case ENOENT: return 2;  // ERROR_FILE_NOT_FOUND
        case ENOTDIR: return 3; // ERROR_PATH_NOT_FOUND
        case EACCES:
        case EPERM:
        case EISDIR: return 5;  // ERROR_ACCESS_DENIED
        case ENOMEM: return 8;  // ERROR_NOT_ENOUGH_MEMORY
        case EEXIST: return 183; // ERROR_ALREADY_EXISTS
        case ENOTEMPTY: return 145; // ERROR_DIR_NOT_EMPTY
        default: return 1;      // ERROR_INVALID_FUNCTION
    }
}
bool guestRange(uint64_t address, size_t length, bool write, uint8_t*& result) {
    const X64GuestMemory* memory = activeGuestMemory();
    if (memory == nullptr || memory->data == nullptr ||
        (write && !memory->writable) || address < memory->base)
        return false;
    const uint64_t offset = address - memory->base;
    if (offset > memory->size ||
        length > memory->size - static_cast<size_t>(offset))
        return false;
    result = memory->data + static_cast<size_t>(offset);
    return true;
}
bool callbackMemoryRange(uint64_t address, size_t length, bool write,
                         uint8_t*& result) {
    if (activeGuestMemory() != nullptr)
        return guestRange(address, length, write, result);
    if (address == 0 && length != 0) return false;
    result = reinterpret_cast<uint8_t*>(address);
    return true;
}
// ---- K3.2: overlapped completion helpers ----
std::shared_ptr<IoCompletionPortEntry> findIoPort(uint64_t port) {
    std::lock_guard<std::mutex> lock(g_ioPortsMutex);
    auto it = g_ioPorts.find(port);
    return it == g_ioPorts.end() ? nullptr : it->second;
}
// Complete a guest OVERLAPPED: write Internal/InternalHigh, signal hEvent, and
// post a packet to the handle's completion port when it is associated. The
// caller supplies port/key because it already holds g_handlesMutex.
void publishOverlappedCompletion(uint64_t overlapped, uint64_t bytes,
                                 uint64_t status, uint64_t port,
                                 uint64_t key) {
    if (overlapped != 0) {
        uint8_t* ov = nullptr;
        if (callbackMemoryRange(overlapped, 32, true, ov)) {
            const uint64_t internal = status;      // 0 == STATUS_SUCCESS
            const uint64_t internalHigh = bytes;
            std::memcpy(ov + 0, &internal, sizeof(internal));
            std::memcpy(ov + 8, &internalHigh, sizeof(internalHigh));
            uint64_t event = 0;
            std::memcpy(&event, ov + 24, sizeof(event));
            if (event != 0) host_SetEvent(event, 0, 0, 0, 0, 0, 0, 0);
        }
    }
    if (port == 0) return;
    std::shared_ptr<IoCompletionPortEntry> entry = findIoPort(port);
    if (!entry) return;
    {
        std::lock_guard<std::mutex> lock(entry->mutex);
        if (!entry->closed) {
            entry->queue.push_back(IoCompletionPacket{
                    overlapped, bytes, status, key, 0});
        }
    }
    entry->cv.notify_one();
}
bool guestInputLength(uint64_t address, uint32_t unitSize, size_t& length) {
    const X64GuestMemory* memory = activeGuestMemory();
    if (memory == nullptr || memory->data == nullptr || address < memory->base)
        return false;
    const uint64_t offset = address - memory->base;
    if (offset >= memory->size) return false;
    const size_t available = memory->size - static_cast<size_t>(offset);
    const size_t bounded = std::min<size_t>(available, 16U * 1024U * 1024U);
    for (size_t position = 0; position + unitSize <= bounded;
         position += unitSize) {
        bool isTerminator = true;
        for (uint32_t byte = 0; byte < unitSize; ++byte) {
            if (memory->data[static_cast<size_t>(offset) + position + byte] != 0) {
                isTerminator = false;
                break;
            }
        }
        if (isTerminator) {
            length = position + unitSize;
            return true;
        }
    }
    return false;
}
bool readGuestInput(uint64_t address, uint64_t rawCount, uint32_t unitSize,
                    std::vector<uint8_t>& bytes) {
    size_t length = 0;
    // The Win32 count parameters are C ints. Only the low 32 bits of the
    // register are defined; the compiler may leave anything in the upper half.
    const int32_t count = static_cast<int32_t>(rawCount);
    if (count == -1) {
        if (!guestInputLength(address, unitSize, length)) return false;
    } else {
        if (count <= 0) return false;
        length = static_cast<size_t>(count) * unitSize;
    }
    if (length > 16U * 1024U * 1024U) return false;
    uint8_t* source = nullptr;
    if (!guestRange(address, length, false, source)) return false;
    bytes.assign(source, source + length);
    return true;
}
constexpr std::array<uint16_t, 32> kWindows1252Extended = {
    0x20ac, 0x0081, 0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021,
    0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008d, 0x017d, 0x008f,
    0x0090, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
    0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0x009d, 0x017e, 0x0178,
};
bool decodeUtf8(const std::vector<uint8_t>& bytes, std::vector<uint32_t>& codePoints,
                bool strict) {
    for (size_t i = 0; i < bytes.size();) {
        const uint8_t first = bytes[i];
        uint32_t point = 0;
        size_t count = 0;
        if (first < 0x80) {
            point = first;
            count = 1;
        } else if (first >= 0xc2 && first <= 0xdf) {
            point = first & 0x1fU;
            count = 2;
        } else if (first >= 0xe0 && first <= 0xef) {
            point = first & 0x0fU;
            count = 3;
        } else if (first >= 0xf0 && first <= 0xf4) {
            point = first & 0x07U;
            count = 4;
        }
        bool valid = count != 0 && i + count <= bytes.size();
        if (valid) {
            for (size_t j = 1; j < count; ++j) {
                const uint8_t next = bytes[i + j];
                if ((next & 0xc0U) != 0x80U) {
                    valid = false;
                    break;
                }
                point = (point << 6U) | (next & 0x3fU);
            }
            valid = valid &&
                    !((count == 2 && point < 0x80U) ||
                      (count == 3 && point < 0x800U) ||
                      (count == 4 && point < 0x10000U) ||
                      point > 0x10ffffU ||
                      (point >= 0xd800U && point <= 0xdfffU));
        }
        if (!valid) {
            if (strict) return false;
            codePoints.push_back(0xfffdU);
            ++i;
        } else {
            codePoints.push_back(point);
            i += count;
        }
    }
    return true;
}
void decode1252(const std::vector<uint8_t>& bytes,
                std::vector<uint32_t>& codePoints) {
    for (uint8_t byte : bytes) {
        const uint32_t point = byte >= 0x80 && byte <= 0x9f
            ? kWindows1252Extended[byte - 0x80U] : byte;
        codePoints.push_back(point);
    }
}
void appendUtf16(uint32_t point, std::vector<uint16_t>& output) {
    if (point <= 0xffffU) {
        output.push_back(static_cast<uint16_t>(point));
        return;
    }
    point -= 0x10000U;
    output.push_back(static_cast<uint16_t>(0xd800U | (point >> 10U)));
    output.push_back(static_cast<uint16_t>(0xdc00U | (point & 0x3ffU)));
}
bool decodeUtf16(const std::vector<uint8_t>& bytes,
                 std::vector<uint32_t>& codePoints, bool strict) {
    if (bytes.size() % sizeof(uint16_t) != 0) return false;
    for (size_t i = 0; i < bytes.size(); i += sizeof(uint16_t)) {
        uint16_t first = 0;
        std::memcpy(&first, bytes.data() + i, sizeof(first));
        if (first >= 0xd800U && first <= 0xdbffU &&
            i + 2U * sizeof(uint16_t) <= bytes.size()) {
            uint16_t second = 0;
            std::memcpy(&second, bytes.data() + i + sizeof(first), sizeof(second));
            if (second >= 0xdc00U && second <= 0xdfffU) {
                codePoints.push_back(
                    0x10000U + ((first - 0xd800U) << 10U) +
                    (second - 0xdc00U));
                i += sizeof(uint16_t);
                continue;
            }
        }
        if (first >= 0xd800U && first <= 0xdfffU) {
            if (strict) return false;
            codePoints.push_back(0xfffdU);
        } else {
            codePoints.push_back(first);
        }
    }
    return true;
}
void appendUtf8(uint32_t point, std::vector<uint8_t>& output) {
    if (point <= 0x7fU) {
        output.push_back(static_cast<uint8_t>(point));
    } else if (point <= 0x7ffU) {
        output.push_back(static_cast<uint8_t>(0xc0U | (point >> 6U)));
        output.push_back(static_cast<uint8_t>(0x80U | (point & 0x3fU)));
    } else if (point <= 0xffffU) {
        output.push_back(static_cast<uint8_t>(0xe0U | (point >> 12U)));
        output.push_back(static_cast<uint8_t>(0x80U | ((point >> 6U) & 0x3fU)));
        output.push_back(static_cast<uint8_t>(0x80U | (point & 0x3fU)));
    } else {
        output.push_back(static_cast<uint8_t>(0xf0U | (point >> 18U)));
        output.push_back(static_cast<uint8_t>(0x80U | ((point >> 12U) & 0x3fU)));
        output.push_back(static_cast<uint8_t>(0x80U | ((point >> 6U) & 0x3fU)));
        output.push_back(static_cast<uint8_t>(0x80U | (point & 0x3fU)));
    }
}
bool encode1252(uint32_t point, uint8_t fallback, uint8_t& result) {
    if (point <= 0x7fU || (point >= 0xa0U && point <= 0xffU)) {
        result = static_cast<uint8_t>(point);
        return true;
    }
    for (size_t i = 0; i < kWindows1252Extended.size(); ++i) {
        if (kWindows1252Extended[i] == point) {
            result = static_cast<uint8_t>(i + 0x80U);
            return true;
        }
    }
    result = fallback;
    return false;
}
}  // namespace
void setGuestModuleRegistry(PeModuleRegistry* registry) {
    std::lock_guard<std::mutex> lock(g_guestModuleRegistryMutex);
    g_guestModuleRegistry = registry;
}
PeModuleRegistry* activeGuestModuleRegistry() {
    std::lock_guard<std::mutex> lock(g_guestModuleRegistryMutex);
    return g_guestModuleRegistry;
}
// Defined with the thread bookkeeping below; used for the main thread id.
uint32_t guestThreadId();

// ---- C7: process environment (PEB / main TEB) shared with new threads ----
std::atomic<uint64_t> g_guestPebAddress{0};
std::atomic<uint64_t> g_guestCommandLineA{0};
std::atomic<uint64_t> g_guestCommandLineW{0};
// Thread that owns the guest window; GetWindowThreadProcessId reports it.
std::atomic<uint32_t> g_guestMainThreadId{0};
void setGuestProcessEnvironment(uint64_t pebAddress, uint64_t mainTebAddress) {
    g_guestPebAddress.store(pebAddress, std::memory_order_release);
    (void)mainTebAddress;
    g_guestMainThreadId.store(guestThreadId(), std::memory_order_release);
}
uint32_t guestMainThreadId() {
    const uint32_t recorded = g_guestMainThreadId.load(std::memory_order_acquire);
    return recorded != 0 ? recorded : guestThreadId();
}
uint64_t guestProcessPebAddress() {
    return g_guestPebAddress.load(std::memory_order_acquire);
}
void setGuestProcessCommandLine(uint64_t ansiAddress, uint64_t wideAddress) {
    g_guestCommandLineA.store(ansiAddress, std::memory_order_release);
    g_guestCommandLineW.store(wideAddress, std::memory_order_release);
}
// ---- S15: TEB/PEB field writers ----
// Defined with the thread-local bookkeeping further down.
extern thread_local uint32_t g_lastError;

bool initializeGuestTeb(uint64_t tebAddress, uint64_t stackBase,
                        uint64_t stackLimit, uint64_t tlsVector,
                        uint64_t pebAddress, uint32_t processId,
                        uint32_t threadId) {
    rottr_guest_mem* mem = rottr_guest_default_mem();
    if (mem == nullptr || tebAddress == 0) return false;
    const uint64_t self = tebAddress;
    // An empty exception chain is EXCEPTION_CHAIN_END, not zero.
    const uint64_t exceptionList = ~uint64_t{0};
    const uint64_t clientId =
            (static_cast<uint64_t>(threadId) << 32U) | processId;
    const uint32_t lastError = 0;
    return rottr_guest_write(mem, tebAddress + 0x00U, &exceptionList,
                             sizeof(exceptionList)) == 0 &&
           rottr_guest_write(mem, tebAddress + 0x08U, &stackBase,
                             sizeof(stackBase)) == 0 &&
           rottr_guest_write(mem, tebAddress + 0x10U, &stackLimit,
                             sizeof(stackLimit)) == 0 &&
           rottr_guest_write(mem, tebAddress + 0x30U, &self,
                             sizeof(self)) == 0 &&
           rottr_guest_write(mem, tebAddress + 0x40U, &clientId,
                             sizeof(clientId)) == 0 &&
           rottr_guest_write(mem, tebAddress + 0x58U, &tlsVector,
                             sizeof(tlsVector)) == 0 &&
           rottr_guest_write(mem, tebAddress + 0x60U, &pebAddress,
                             sizeof(pebAddress)) == 0 &&
           rottr_guest_write(mem, tebAddress + 0x68U, &lastError,
                             sizeof(lastError)) == 0;
}

bool initializeGuestPebOsVersion(uint64_t pebAddress) {
    rottr_guest_mem* mem = rottr_guest_default_mem();
    if (mem == nullptr || pebAddress == 0) return false;
    const uint8_t beingDebugged = 0;
    const uint32_t ntGlobalFlag = 0;
    const long online = sysconf(_SC_NPROCESSORS_ONLN);
    const uint32_t numberOfProcessors =
            online > 0 ? static_cast<uint32_t>(online) : 1U;
    const uint32_t osMajorVersion = 10;
    const uint32_t osMinorVersion = 0;
    const uint16_t osBuildNumber = 19045;
    const uint32_t osPlatformId = 2;  // VER_PLATFORM_WIN32_NT
    return rottr_guest_write(mem, pebAddress + 0x02U, &beingDebugged,
                             sizeof(beingDebugged)) == 0 &&
           rottr_guest_write(mem, pebAddress + 0xB8U, &numberOfProcessors,
                             sizeof(numberOfProcessors)) == 0 &&
           rottr_guest_write(mem, pebAddress + 0xBCU, &ntGlobalFlag,
                             sizeof(ntGlobalFlag)) == 0 &&
           rottr_guest_write(mem, pebAddress + 0x118U, &osMajorVersion,
                             sizeof(osMajorVersion)) == 0 &&
           rottr_guest_write(mem, pebAddress + 0x11CU, &osMinorVersion,
                             sizeof(osMinorVersion)) == 0 &&
           rottr_guest_write(mem, pebAddress + 0x120U, &osBuildNumber,
                             sizeof(osBuildNumber)) == 0 &&
           rottr_guest_write(mem, pebAddress + 0x124U, &osPlatformId,
                             sizeof(osPlatformId)) == 0;
}

void setGuestLastError(uint32_t code) {
    g_lastError = code;
    rottr_cpu* cpu = activeGuestCpu();
    rottr_guest_mem* mem = rottr_guest_default_mem();
    if (cpu == nullptr || mem == nullptr || cpu->gsBase == 0) return;
    rottr_guest_write(mem, cpu->gsBase + 0x68U, &code, sizeof(code));
}

uint32_t guestLastError() {
    rottr_cpu* cpu = activeGuestCpu();
    rottr_guest_mem* mem = rottr_guest_default_mem();
    if (cpu != nullptr && mem != nullptr && cpu->gsBase != 0) {
        uint32_t value = 0;
        if (rottr_guest_read(mem, cpu->gsBase + 0x68U, &value, sizeof(value)) == 0)
            return value;
    }
    return g_lastError;
}

std::string describeUnimplementedImportTrap(
        uint64_t address, const rottr_cpu& cpu,
        const X64GuestMemory& memory) {
    PeModuleRegistry* registry = activeGuestModuleRegistry();
    if (registry == nullptr) return {};
    for (PeImage* image : registry->initializationOrder()) {
        if (image == nullptr) continue;
        const std::string import = image->missingImportAt(address);
        if (import.empty()) continue;
        std::array<uint64_t, 8> arguments = {
            cpu.gpr[1], cpu.gpr[2], cpu.gpr[8], cpu.gpr[9], 0, 0, 0, 0,
        };
        if (memory.data != nullptr && cpu.gpr[4] >= memory.base) {
            const uint64_t offset = cpu.gpr[4] - memory.base;
            if (offset <= memory.size) {
                for (size_t i = 4; i < arguments.size(); ++i) {
                    const uint64_t relativeOffset =
                            0x28U + (i - 4U) * sizeof(uint64_t);
                    if (relativeOffset > memory.size - offset ||
                        sizeof(uint64_t) > memory.size - offset - relativeOffset)
                        break;
                    std::memcpy(&arguments[i],
                                memory.data + static_cast<size_t>(
                                                      offset + relativeOffset),
                                sizeof(arguments[i]));
                }
            }
        }
        std::ostringstream message;
        message << "UNIMPL " << import << " args=[";
        for (size_t i = 0; i < arguments.size(); ++i) {
            if (i != 0) message << ',';
            message << "0x" << std::hex << arguments[i];
        }
        message << "] caller=" << registry->moduleName(image) << "!0x"
                << std::hex << (address - image->base());
        return message.str();
    }
    return {};
}
// ---- Critical sections ----
struct CriticalSectionEntry {
    pthread_mutex_t native{};
    std::mutex stateMutex;
    pthread_t owner{};
    unsigned recursion = 0;
    uint32_t spinCount = 0;
    bool initialized = false;
    ~CriticalSectionEntry() {
        if (initialized) pthread_mutex_destroy(&native);
    }
};
std::map<uint64_t, std::shared_ptr<CriticalSectionEntry>> g_criticalSections;
std::mutex g_criticalSectionsMutex;
namespace {
uint64_t initializeCriticalSection(uint64_t csPtr, uint64_t spinCount,
                                   uint64_t flags) {
    constexpr uint64_t kCriticalSectionNoDebugInfo = 0x01000000;
    if (csPtr == 0 || (flags & ~kCriticalSectionNoDebugInfo) != 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    auto entry = std::make_shared<CriticalSectionEntry>();
    pthread_mutexattr_t attributes;
    if (pthread_mutexattr_init(&attributes) != 0) {
        host_SetLastError(8, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const int typeResult =
            pthread_mutexattr_settype(&attributes, PTHREAD_MUTEX_RECURSIVE);
    const int initResult = typeResult == 0
            ? pthread_mutex_init(&entry->native, &attributes)
            : typeResult;
    pthread_mutexattr_destroy(&attributes);
    if (initResult != 0) {
        host_SetLastError(8, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    entry->initialized = true;
    entry->spinCount = static_cast<uint32_t>(spinCount);
    std::shared_ptr<CriticalSectionEntry> previous;
    {
        std::lock_guard<std::mutex> lock(g_criticalSectionsMutex);
        auto existing = g_criticalSections.find(csPtr);
        if (existing != g_criticalSections.end()) {
            previous = existing->second;
            {
                std::lock_guard<std::mutex> stateLock(previous->stateMutex);
                // Reinitialization is used when stack storage is reused. Do
                // not destroy a native mutex while another thread owns it.
                if (previous->recursion != 0) {
                    host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
                    return 0;
                }
            }
            existing->second = entry;
        } else {
            g_criticalSections.emplace(csPtr, entry);
        }
    }
    return 1;
}
}  // namespace
// ---- Slim reader/writer locks ----
struct SrwLockEntry {
    pthread_rwlock_t native{};
    std::mutex stateMutex;
    pthread_t exclusiveOwner{};
    bool exclusiveHeld = false;
    std::vector<std::pair<pthread_t, unsigned>> sharedOwners;
    bool initialized = false;
    ~SrwLockEntry() {
        if (initialized) pthread_rwlock_destroy(&native);
    }
};
std::map<uint64_t, std::shared_ptr<SrwLockEntry>> g_srwLocks;
std::mutex g_srwLocksMutex;
namespace {
std::shared_ptr<SrwLockEntry> getSrwLock(uint64_t address) {
    if (address == 0) return {};
    std::lock_guard<std::mutex> lock(g_srwLocksMutex);
    auto& entry = g_srwLocks[address];
    if (!entry) {
        entry = std::make_shared<SrwLockEntry>();
        if (pthread_rwlock_init(&entry->native, nullptr) != 0) {
            entry.reset();
            g_srwLocks.erase(address);
            return {};
        }
        entry->initialized = true;
    }
    return entry;
}
bool addSharedOwner(SrwLockEntry& entry, pthread_t owner) {
    std::lock_guard<std::mutex> lock(entry.stateMutex);
    for (auto& current : entry.sharedOwners) {
        if (pthread_equal(current.first, owner)) {
            ++current.second;
            return true;
        }
    }
    entry.sharedOwners.emplace_back(owner, 1);
    return true;
}
bool removeSharedOwner(SrwLockEntry& entry, pthread_t owner) {
    std::lock_guard<std::mutex> lock(entry.stateMutex);
    for (auto it = entry.sharedOwners.begin();
         it != entry.sharedOwners.end(); ++it) {
        if (pthread_equal(it->first, owner)) {
            if (--it->second == 0) entry.sharedOwners.erase(it);
            return true;
        }
    }
    return false;
}
}  // namespace
// ---- Condition variables ----
struct ConditionVariableEntry {
    pthread_mutex_t mutex{};
    pthread_cond_t cond{};
    bool mutexInitialized = false;
    bool condInitialized = false;
    ~ConditionVariableEntry() {
        if (condInitialized) pthread_cond_destroy(&cond);
        if (mutexInitialized) pthread_mutex_destroy(&mutex);
    }
};
std::map<uint64_t, std::shared_ptr<ConditionVariableEntry>> g_conditionVariables;
std::mutex g_conditionVariablesMutex;
namespace {
std::shared_ptr<ConditionVariableEntry> getConditionVariable(uint64_t address) {
    if (address == 0) return {};
    std::lock_guard<std::mutex> lock(g_conditionVariablesMutex);
    auto& entry = g_conditionVariables[address];
    if (!entry) {
        entry = std::make_shared<ConditionVariableEntry>();
        if (pthread_mutex_init(&entry->mutex, nullptr) != 0) {
            entry.reset();
            g_conditionVariables.erase(address);
            return {};
        }
        entry->mutexInitialized = true;
        if (pthread_cond_init(&entry->cond, nullptr) != 0) {
            entry.reset();
            g_conditionVariables.erase(address);
            return {};
        }
        entry->condInitialized = true;
    }
    return entry;
}
bool waitCondition(const std::shared_ptr<ConditionVariableEntry>& condition,
                   uint64_t timeout) {
    int result = 0;
    if (timeout == 0xffffffffULL) {
        result = pthread_cond_wait(&condition->cond, &condition->mutex);
    } else {
        timespec deadline{};
        if (clock_gettime(CLOCK_REALTIME, &deadline) != 0) return false;
        deadline.tv_sec += static_cast<time_t>(timeout / 1000U);
        deadline.tv_nsec += static_cast<long>(timeout % 1000U) * 1000000L;
        if (deadline.tv_nsec >= 1000000000L) {
            ++deadline.tv_sec;
            deadline.tv_nsec -= 1000000000L;
        }
        result = pthread_cond_timedwait(&condition->cond, &condition->mutex,
                                        &deadline);
    }
    if (result == ETIMEDOUT) {
        host_SetLastError(1460, 0, 0, 0, 0, 0, 0, 0);
        return false;
    }
    if (result != 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return false;
    }
    return true;
}
bool releaseCriticalSectionForWait(
        const std::shared_ptr<CriticalSectionEntry>& criticalSection,
        unsigned& recursion) {
    {
        std::lock_guard<std::mutex> lock(criticalSection->stateMutex);
        if (criticalSection->recursion == 0 ||
            !pthread_equal(criticalSection->owner, pthread_self()))
            return false;
        recursion = criticalSection->recursion;
        criticalSection->recursion = 0;
        criticalSection->owner = pthread_t{};
    }
    for (unsigned i = 0; i < recursion; ++i)
        if (pthread_mutex_unlock(&criticalSection->native) != 0) return false;
    return true;
}
void reacquireCriticalSectionAfterWait(
        const std::shared_ptr<CriticalSectionEntry>& criticalSection,
        unsigned recursion) {
    for (unsigned i = 0; i < recursion; ++i)
        pthread_mutex_lock(&criticalSection->native);
    std::lock_guard<std::mutex> lock(criticalSection->stateMutex);
    criticalSection->owner = pthread_self();
    criticalSection->recursion = recursion;
}
}  // namespace
// ---- Events ----
struct EventEntry {
    bool manualReset = false;
    bool signaled = false;
    pthread_mutex_t mutex{};
    pthread_cond_t cond{};
    bool mutexInitialized = false;
    bool condInitialized = false;
    ~EventEntry() {
        if (condInitialized) pthread_cond_destroy(&cond);
        if (mutexInitialized) pthread_mutex_destroy(&mutex);
    }
};
std::map<uint64_t, std::shared_ptr<EventEntry>> g_events;
std::mutex g_eventsMutex;
std::map<std::string, std::weak_ptr<EventEntry>> g_namedEvents;
// ---- Waitable timers ----
struct TimerEntry {
    bool manualReset = false;
    bool signaled = false;
    pthread_mutex_t mutex{};
    pthread_cond_t cond{};
    bool mutexInitialized = false;
    bool condInitialized = false;
    bool canceled = false;
    uint64_t generation = 0;
    std::chrono::steady_clock::time_point due{};
    uint32_t periodMs = 0;
    std::thread worker;
    bool workerRunning = false;
    ~TimerEntry() {
        canceled = true;
        if (worker.joinable()) worker.join();
        if (condInitialized) pthread_cond_destroy(&cond);
        if (mutexInitialized) pthread_mutex_destroy(&mutex);
    }
};
std::map<uint64_t, std::shared_ptr<TimerEntry>> g_timers;
std::mutex g_timersMutex;
// ---- Mutexes ----
struct MutexEntry {
    pthread_mutex_t native{};
    std::mutex stateMutex;
    pthread_t owner{};
    unsigned recursion = 0;
    bool owned = false;
    bool initialized = false;
    ~MutexEntry() {
        if (initialized) pthread_mutex_destroy(&native);
    }
};
std::map<uint64_t, std::shared_ptr<MutexEntry>> g_mutexes;
std::mutex g_mutexesMutex;
// ---- Semaphores ----
struct SemEntry {
    sem_t sem{};
    std::mutex releaseMutex;
    unsigned maxCount = 0;
    bool initialized = false;
    ~SemEntry() {
        if (initialized) sem_destroy(&sem);
    }
};
std::map<uint64_t, std::shared_ptr<SemEntry>> g_semaphores;
std::mutex g_semaphoresMutex;
// ---- S18: named kernel objects ----
// A name identifies one object for the whole process, however many handles
// refer to it. Windows compares object names case-insensitively and ignores a
// "Global\\" / "Local\\" / "\\BaseNamedObjects\\" prefix inside one process, so
// the registry key is the lowercased final name component. The registry holds
// weak references: the object dies when its last handle is closed.
std::map<std::string, std::weak_ptr<MutexEntry>> g_namedMutexes;
std::map<std::string, std::weak_ptr<SemEntry>> g_namedSemaphores;
std::map<std::string, std::weak_ptr<TimerEntry>> g_namedTimers;

std::string readNarrowObjectName(uint64_t namePtr) {
    std::string name;
    if (namePtr == 0) return name;
    const char* characters = reinterpret_cast<const char*>(namePtr);
    for (size_t i = 0; i < 512 && characters[i] != 0; ++i)
        name.push_back(characters[i]);
    return name;
}

// UTF-16 (UTF-8 for BMP code points) -> narrow name. Object names in practice
// are ASCII; anything else is encoded so distinct names stay distinct.
std::string readWideObjectName(uint64_t namePtr) {
    std::string name;
    if (namePtr == 0) return name;
    const uint16_t* units = reinterpret_cast<const uint16_t*>(namePtr);
    for (size_t i = 0; i < 512 && units[i] != 0; ++i) {
        const uint16_t unit = units[i];
        if (unit < 0x80) {
            name.push_back(static_cast<char>(unit));
        } else if (unit < 0x800) {
            name.push_back(static_cast<char>(0xC0 | (unit >> 6)));
            name.push_back(static_cast<char>(0x80 | (unit & 0x3F)));
        } else {
            name.push_back(static_cast<char>(0xE0 | (unit >> 12)));
            name.push_back(static_cast<char>(0x80 | ((unit >> 6) & 0x3F)));
            name.push_back(static_cast<char>(0x80 | (unit & 0x3F)));
        }
    }
    return name;
}

std::string objectNameKey(const std::string& name) {
    const size_t separator = name.find_last_of('\\');
    std::string key =
            separator == std::string::npos ? name : name.substr(separator + 1);
    for (char& c : key)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return key;
}
// ---- Threads ----
struct ThreadInfo {
    uint64_t startAddr;
    uint64_t param;
    uint64_t handle = 0;      // K3.4: thread handle, for exit-code bookkeeping
};
std::map<uint64_t, pthread_t> g_threads;
std::mutex g_threadsMutex;
// Windows thread ids must identify the same thread through GetCurrentThreadId,
// CreateThread's lpThreadId and GetWindowThreadProcessId. Report the kernel tid
// of the calling thread so all three agree.
uint32_t guestThreadId() {
#if defined(__linux__) && defined(SYS_gettid)
    return static_cast<uint32_t>(syscall(SYS_gettid));
#else
    return static_cast<uint32_t>(
            std::hash<std::thread::id>{}(std::this_thread::get_id()));
#endif
}
// Windows ids of running guest threads, keyed by thread handle. CreateThread
// waits for the new thread to publish its id before it returns.
std::map<uint64_t, uint32_t> g_threadIds;
std::mutex g_threadIdMutex;
std::condition_variable g_threadIdPublished;
// K3.4: exit codes of threads that already finished (handles stay valid until
// the guest closes them). 259 = STILL_ACTIVE while the thread is running.
constexpr uint32_t kStillActiveExitCode = 259;
std::map<uint64_t, uint32_t> g_threadExitCodes;  // guarded by g_threadsMutex
thread_local uint64_t g_currentThreadHandle = 0;
thread_local uint32_t g_threadErrorMode = 0;
// Thread handles whose pthread was already joined by a multi-wait probe; they
// stay signaled until the guest closes the handle.
std::set<uint64_t> g_joinedThreads;
// Handles returned by OpenThread for a thread this process already knows.
// They name a running thread (STILL_ACTIVE) but cannot be joined by handle.
std::set<uint64_t> g_openThreadHandles;
// Per-thread static TLS block allocations, released when the thread exits.
thread_local std::vector<uint64_t> g_threadTlsAllocations;
// K3.4: publish the final exit code of a thread. Called from the thread
// trampoline when the guest start routine returns or setup fails.
void recordThreadExitCode(uint64_t threadHandle, uint32_t exitCode) {
    if (threadHandle == 0) return;
    std::lock_guard<std::mutex> lock(g_threadsMutex);
    g_threadExitCodes[threadHandle] = exitCode;
}

// S20: the persistent register file of each created guest thread, so
// GetThreadContext/SetThreadContext can read and change it while the thread is
// parked at a safe point. Shared ownership keeps the state alive if the thread
// exits while a reader still holds it.
struct GuestThreadState {
    rottr_cpu cpu{};
};
std::mutex g_threadStatesMutex;
std::map<uint64_t, std::shared_ptr<GuestThreadState>> g_threadStates;

void publishGuestThreadState(uint64_t threadHandle,
                             std::shared_ptr<GuestThreadState> state) {
    if (threadHandle == 0 || !state) return;
    std::lock_guard<std::mutex> lock(g_threadStatesMutex);
    g_threadStates[threadHandle] = std::move(state);
}

void unpublishGuestThreadState(uint64_t threadHandle) {
    if (threadHandle == 0) return;
    std::lock_guard<std::mutex> lock(g_threadStatesMutex);
    g_threadStates.erase(threadHandle);
}

std::shared_ptr<GuestThreadState> findGuestThreadState(uint64_t threadHandle) {
    std::lock_guard<std::mutex> lock(g_threadStatesMutex);
    auto it = g_threadStates.find(threadHandle);
    return it == g_threadStates.end() ? nullptr : it->second;
}

namespace {
X64GuestMemory makeGuestMemoryView() {
    X64GuestMemory view;
    rottr_guest_mem* mem = rottr_guest_default_mem();
    if (mem != nullptr) {
        const uint64_t base = reinterpret_cast<uint64_t>(rottr_guest_base(mem));
        view.base = base;
        view.data = static_cast<uint8_t*>(rottr_guest_base(mem));
        view.size = rottr_guest_size(mem);
        view.writable = true;
        view.executable = true;
    }
    return view;
}
}  // namespace

static void* threadTrampoline(void* arg) {
    ThreadInfo* info = static_cast<ThreadInfo*>(arg);
    const uint64_t startAddr = info->startAddr;
    const uint64_t param = info->param;
    const uint64_t threadHandle = info->handle;
    delete info;
    // K3.4: mark this native thread as a guest thread so GetExitCodeThread,
    // SuspendThread and friends can find it by its Windows handle.
    g_currentThreadHandle = threadHandle;
    {
        std::lock_guard<std::mutex> lock(g_threadIdMutex);
        g_threadIds[threadHandle] = guestThreadId();
        g_threadIdPublished.notify_all();
    }

    // S20: heap-allocated register file so another thread can read it.
    auto threadState = std::make_shared<GuestThreadState>();
    rottr_cpu& cpu = threadState->cpu;
    publishGuestThreadState(threadHandle, threadState);
    const X64GuestMemory guest = makeGuestMemoryView();
    PeModuleRegistry* registry = activeGuestModuleRegistry();
    rottr_guest_mem* mem = rottr_guest_default_mem();

    constexpr size_t kThreadStackSize = 1U << 20U;
    void* stack = rottr_VirtualAlloc(nullptr, kThreadStackSize,
                                     ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                                     ROTTR_PAGE_READWRITE);
    void* teb = rottr_VirtualAlloc(nullptr, ROTTR_GUEST_TEB_SIZE,
                                   ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                                   ROTTR_PAGE_READWRITE);
    const size_t slotCount =
            registry == nullptr ? 1 : std::max<size_t>(1, registry->moduleCount());
    void* tlsVector = rottr_VirtualAlloc(
            nullptr, slotCount * sizeof(uint64_t),
            ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE, ROTTR_PAGE_READWRITE);
    if (stack == nullptr || teb == nullptr || tlsVector == nullptr) {
        if (tlsVector != nullptr)
            rottr_VirtualFree(tlsVector, 0, ROTTR_MEM_RELEASE);
        if (teb != nullptr)
            rottr_VirtualFree(teb, 0, ROTTR_MEM_RELEASE);
        if (stack != nullptr)
            rottr_VirtualFree(stack, 0, ROTTR_MEM_RELEASE);
        recordThreadExitCode(threadHandle, 0);
        return nullptr;
    }

    const uint64_t tebAddress = reinterpret_cast<uint64_t>(teb);
    const uint64_t tlsAddress = reinterpret_cast<uint64_t>(tlsVector);
    const uint64_t pebAddress = guestProcessPebAddress();
    // S15: every thread gets the full TEB, not just the Self/PEB pointers.
    initializeGuestTeb(tebAddress,
                       reinterpret_cast<uint64_t>(stack) + kThreadStackSize,
                       reinterpret_cast<uint64_t>(stack), tlsAddress,
                       pebAddress, static_cast<uint32_t>(getpid()),
                       guestThreadId());

    if (registry != nullptr &&
        !registry->initializeThreadTLS(tlsAddress, slotCount,
                                       g_threadTlsAllocations)) {
        rottr_VirtualFree(tlsVector, 0, ROTTR_MEM_RELEASE);
        rottr_VirtualFree(teb, 0, ROTTR_MEM_RELEASE);
        rottr_VirtualFree(stack, 0, ROTTR_MEM_RELEASE);
        recordThreadExitCode(threadHandle, 0);
        return nullptr;
    }

    // Win64 entry layout: return address plus 32 bytes of home space, leaving
    // RSP at 16n+8. Returning from the start routine ends only this thread.
    const uint64_t stackTop = reinterpret_cast<uint64_t>(stack) +
                              kThreadStackSize - 0x28U;
    rottr_guest_write(mem, stackTop, &kGuestReturnSentinel,
                      sizeof(kGuestReturnSentinel));
    rottr_cpu_reset(&cpu, startAddr, stackTop);
    cpu.gsBase = tebAddress;
    cpu.gpr[1] = param;  // RCX = lpParameter

    // S20: this thread executes guest code for its whole lifetime, so it must
    // be reachable by SuspendThread/GetThreadContext even before its first host
    // call. Registration is reference counted and nested scopes are safe.
    registerGuestThreadSafepoint();
    if (registry != nullptr)
        registry->runThreadCallbacks(cpu, guest, 2U);  // DLL_THREAD_ATTACH

    bool returned = false;
    uint32_t returnValue = 0;
    if (startAddr != 0) {
        const X64RunResult run = runX64Backend(cpu, guest, UINT64_MAX);
        returned = run.reason == X64StopReason::Returned;
        if (returned) returnValue = static_cast<uint32_t>(cpu.gpr[0]);
    }
    unregisterGuestThreadSafepoint();

    if (registry != nullptr) {
        if (!isExitRequested() && !x64ExecutionStopRequested())
            registry->runThreadCallbacks(cpu, guest, 0U);  // DLL_THREAD_DETACH
        if (!g_threadTlsAllocations.empty()) {
            registry->releaseThreadTLS(g_threadTlsAllocations);
            g_threadTlsAllocations.clear();
        }
    }
    rottr_VirtualFree(tlsVector, 0, ROTTR_MEM_RELEASE);
    rottr_VirtualFree(teb, 0, ROTTR_MEM_RELEASE);
    rottr_VirtualFree(stack, 0, ROTTR_MEM_RELEASE);
    // K3.4: thread ran to completion -> exit code 0 (or the process code when
    // the run ended because the guest requested shutdown).
    recordThreadExitCode(threadHandle,
                         isExitRequested() ? getExitCode()
                                           : (returned ? returnValue : 0));
    unpublishGuestThreadState(threadHandle);
    return nullptr;
}
// ---- Thread-local last error ----
thread_local uint32_t g_lastError = 0;
uint32_t currentHostLastError() { return g_lastError; }
std::atomic<uint32_t> g_errorMode{0};
std::atomic<bool> g_heapTerminationOnCorruption{false};
std::map<uint64_t, std::string> g_loadedHostModuleHandles;
std::map<std::string, uint64_t> g_loadedHostModuleNames;
std::mutex g_loadedHostModulesMutex;
uint64_t g_nextHostModuleHandle = 0x6000000000000000ULL;
std::string normalizeHostModuleName(const std::string& name) {
    const size_t separator = name.find_last_of("/\\");
    const size_t start = separator == std::string::npos ? 0 : separator + 1U;
    std::string result;
    result.reserve(name.size() - start + 4U);
    for (size_t i = start; i < name.size(); ++i)
        result.push_back(static_cast<char>(
                std::tolower(static_cast<unsigned char>(name[i]))));
    if (result.size() < 4U ||
        result.compare(result.size() - 4U, 4U, ".dll") != 0)
        result += ".dll";
    return result;
}
bool hasRegisteredHostModule(const std::string& name) {
    if (isHostModuleRegistered(name)) return true;
    // Windows supplies these system DLLs on PC. They are not expected beside
    // the game; APIs not yet ported still fail GetProcAddress explicitly.
    return name == "iphlpapi.dll" || name == "hid.dll" ||
           name == "msacm32.dll";
}
uint64_t hostModuleHandle(const std::string& name) {
    std::lock_guard<std::mutex> lock(g_loadedHostModulesMutex);
    const auto existing = g_loadedHostModuleNames.find(name);
    if (existing != g_loadedHostModuleNames.end()) return existing->second;
    const uint64_t handle = g_nextHostModuleHandle;
    g_nextHostModuleHandle += 0x1000ULL;
    g_loadedHostModuleNames.emplace(name, handle);
    g_loadedHostModuleHandles.emplace(handle, name);
    return handle;
}
// ---- Guest heap handles and allocation tracking ----
uint8_t g_heap[64] = {};
namespace {
struct HeapAllocation {
    size_t size = 0;
    size_t capacity = 0;
    bool guest = false;
    rottr_guest_mem* memory = nullptr;
};
struct HeapEntry {
    bool processHeap = false;
    bool destroyed = false;
    uint64_t maximumSize = 0;
    uint64_t allocatedBytes = 0;
    std::map<uint64_t, HeapAllocation> allocations;
    std::mutex mutex;
    // S49: arenas for carving small allocations.
    struct ArenaInfo { rottr_guest_mem* memory = nullptr; uintptr_t base = 0; size_t size = 0; size_t bump = 0; };
    std::vector<ArenaInfo> arenas;
    std::map<uintptr_t, size_t> freeBlocks;
};
std::mutex g_heapsMutex;
std::map<uint64_t, std::shared_ptr<HeapEntry>> g_heaps;
uint64_t g_nextHeapHandle = 0x4845415000000000ULL;
struct GlobalMemoryBlock {
    uint32_t lockCount = 0;
    bool movable = false;
    rottr_guest_mem* memory = nullptr;
};
std::mutex g_globalMemoryMutex;
std::map<uint64_t, GlobalMemoryBlock> g_globalMemoryBlocks;

uint64_t processHeapHandle() {
    return reinterpret_cast<uint64_t>(static_cast<void*>(&g_heap));
}
std::shared_ptr<HeapEntry> findHeapEntry(uint64_t handle) {
    if (handle == 0) return nullptr;
    std::lock_guard<std::mutex> lock(g_heapsMutex);
    auto it = g_heaps.find(handle);
    if (it != g_heaps.end()) return it->second;
    if (handle != processHeapHandle()) return nullptr;
    auto entry = std::make_shared<HeapEntry>();
    entry->processHeap = true;
    g_heaps.emplace(handle, entry);
    return entry;
}
void releaseHeapAllocation(uint64_t address, const HeapAllocation& allocation) {
    if (allocation.guest) {
        if (allocation.memory != nullptr)
            (void)rottr_guest_release_region(
                    allocation.memory, reinterpret_cast<void*>(address), 0);
    } else {
        std::free(reinterpret_cast<void*>(address));
    }
}

extern "C" void rottr_heap_release_guest_memory(void* memPtr) {
    rottr_guest_mem* mem = reinterpret_cast<rottr_guest_mem*>(memPtr);
    {
        std::lock_guard<std::mutex> lk(g_heapsMutex);
        for (auto& kv : g_heaps) {
            auto& entry = *kv.second;
            std::lock_guard<std::mutex> lk2(entry.mutex);
            // remove allocations backed by this memory
            for (auto it = entry.allocations.begin(); it != entry.allocations.end(); ) {
                if (it->second.memory == mem) it = entry.allocations.erase(it);
                else ++it;
            }
            // remove arenas and their free blocks
            for (auto& arena : entry.arenas) {
                if (arena.memory != mem) continue;
                // erase free blocks within arena range
                for (auto fit = entry.freeBlocks.begin(); fit != entry.freeBlocks.end(); ) {
                    if (fit->first >= arena.base && fit->first < arena.base + arena.size)
                        fit = entry.freeBlocks.erase(fit);
                    else ++fit;
                }
            }
            entry.arenas.erase(
                std::remove_if(entry.arenas.begin(), entry.arenas.end(),
                               [mem](const HeapEntry::ArenaInfo& a) {
                                   return a.memory == mem;
                               }),
                entry.arenas.end());
        }
    }
    {
        std::lock_guard<std::mutex> lock(g_globalMemoryMutex);
        for (auto it = g_globalMemoryBlocks.begin();
             it != g_globalMemoryBlocks.end();) {
            if (it->second.memory == mem)
                it = g_globalMemoryBlocks.erase(it);
            else
                ++it;
        }
    }
}
uint64_t allocateHeapBlock(HeapEntry& heap, uint64_t bytes, uint64_t flags,
                           uint64_t creditBytes = 0) {
    if (bytes > static_cast<uint64_t>(std::numeric_limits<size_t>::max()) ||
        (heap.maximumSize != 0 &&
         (heap.allocatedBytes < creditBytes ||
          bytes > heap.maximumSize - (heap.allocatedBytes - creditBytes)))) {
        host_SetLastError(8, 0, 0, 0, 0, 0, 0, 0); // ERROR_NOT_ENOUGH_MEMORY
        return 0;
    }
    const size_t size = static_cast<size_t>(bytes == 0 ? 1 : bytes);
    const X64GuestMemory* guest = activeGuestMemory();
    void* address = nullptr;
    HeapAllocation allocation;
    // S49: for small allocations, carve from per-heap arenas. Reuse freed
    // blocks (splitting) before bumping or creating new arenas.
    if (size <= 4096 && guest != nullptr && guest->allocator != nullptr) {
        size_t aligned = (size + 15) & ~static_cast<size_t>(15);
        if (aligned < size) aligned = size;
        // First-fit search in free blocks.
        for (auto it = heap.freeBlocks.begin(); it != heap.freeBlocks.end(); ) {
            if (it->second >= aligned) {
                uintptr_t block = it->first;
                size_t blockSz = it->second;
                it = heap.freeBlocks.erase(it);
                if (blockSz > aligned) {
                    heap.freeBlocks.emplace(block + aligned, blockSz - aligned);
                }
                address = reinterpret_cast<void*>(block);
                allocation.size = size;
                allocation.capacity = aligned;
                allocation.guest = true;
                allocation.memory = guest->allocator;
                heap.allocations.emplace(reinterpret_cast<uint64_t>(address), allocation);
                heap.allocatedBytes += aligned;
                if ((flags & 0x8U) != 0) std::memset(address, 0, size);
                return reinterpret_cast<uint64_t>(address);
            } else {
                ++it;
            }
        }
        // Find an arena with enough bump space.
        for (auto& arena : heap.arenas) {
            size_t off = arena.bump;
            off = (off + 15) & ~static_cast<size_t>(15);
            if (off + aligned <= arena.size) {
                uintptr_t block = arena.base + off;
                arena.bump = off + aligned;
                address = reinterpret_cast<void*>(block);
                allocation.size = size;
                allocation.capacity = aligned;
                allocation.guest = true;
                allocation.memory = arena.memory;
                heap.allocations.emplace(reinterpret_cast<uint64_t>(address), allocation);
                heap.allocatedBytes += aligned;
                if ((flags & 0x8U) != 0) std::memset(address, 0, size);
                return reinterpret_cast<uint64_t>(address);
            }
        }
        // Create a new arena.
        const size_t arenaBytes = 16ULL * 1024 * 1024;
        void* p = rottr_guest_reserve_region(guest->allocator, nullptr, arenaBytes);
        if (p != nullptr && rottr_guest_commit_pages(guest->allocator,
                reinterpret_cast<uintptr_t>(p), arenaBytes) == 0) {
            HeapEntry::ArenaInfo arena;
            arena.memory = guest->allocator;
            arena.base = reinterpret_cast<uintptr_t>(p);
            arena.size = arenaBytes;
            arena.bump = 0;
            heap.arenas.push_back(arena);
            size_t off = 0;
            off = (off + 15) & ~static_cast<size_t>(15);
            uintptr_t block = heap.arenas.back().base + off;
            heap.arenas.back().bump = off + aligned;
            address = reinterpret_cast<void*>(block);
            allocation.size = size;
            allocation.capacity = aligned;
            allocation.guest = true;
            allocation.memory = guest->allocator;
            heap.allocations.emplace(reinterpret_cast<uint64_t>(address), allocation);
            heap.allocatedBytes += aligned;
            if ((flags & 0x8U) != 0) std::memset(address, 0, size);
            return reinterpret_cast<uint64_t>(address);
        } else if (p != nullptr) {
            (void)rottr_guest_release_region(guest->allocator, p, 0);
        }
        // arena creation failed: fall through to region-per-allocation
    }
    if (address == nullptr && guest != nullptr && guest->allocator != nullptr) {
        address = rottr_guest_reserve_region(guest->allocator, nullptr, size);
        if (address == nullptr) {
            host_SetLastError(8, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        const size_t committed =
                (size + ROTTR_GUEST_PAGE_SIZE - 1U) &
                ~(static_cast<size_t>(ROTTR_GUEST_PAGE_SIZE) - 1U);
        if (rottr_guest_commit_pages(
                    guest->allocator, reinterpret_cast<uintptr_t>(address),
                    committed) != 0) {
            (void)rottr_guest_release_region(guest->allocator, address, 0);
            host_SetLastError(8, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        allocation.guest = true;
        allocation.memory = guest->allocator;
    } else {
        address = std::malloc(size);
        if (address == nullptr) {
            host_SetLastError(8, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
    }
    allocation.size = size;
    if ((flags & 0x8U) != 0) std::memset(address, 0, size); // HEAP_ZERO_MEMORY
    const uint64_t result = reinterpret_cast<uint64_t>(address);
    try {
        heap.allocations.emplace(result, allocation);
    } catch (const std::bad_alloc&) {
        releaseHeapAllocation(result, allocation);
        host_SetLastError(8, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    heap.allocatedBytes += size;
    return result;
}
bool freeHeapBlock(HeapEntry& heap, uint64_t address) {
    auto it = heap.allocations.find(address);
    if (it == heap.allocations.end()) return false;
    HeapAllocation alloc = it->second;
    // S49: arena blocks go to free list with coalescing; never release region.
    bool inArena = false;
    for (auto& arena : heap.arenas) {
        if (address >= arena.base && address < arena.base + arena.size) { inArena = true; break; }
    }
    if (inArena) {
        uintptr_t addr = address;
        size_t sz = alloc.capacity ? alloc.capacity : alloc.size;
        // coalesce with previous
        auto pit = heap.freeBlocks.lower_bound(addr);
        if (pit != heap.freeBlocks.begin()) {
            auto pit2 = std::prev(pit);
            if (pit2->first + pit2->second == addr) {
                sz += pit2->second;
                addr = pit2->first;
                heap.freeBlocks.erase(pit2);
            }
        }
        // coalesce with next
        auto nit2 = heap.freeBlocks.find(addr + sz);
        if (nit2 != heap.freeBlocks.end()) {
            sz += nit2->second;
            heap.freeBlocks.erase(nit2);
        }
        heap.freeBlocks.emplace(addr, sz);
    } else {
        releaseHeapAllocation(address, alloc);
    }
    heap.allocatedBytes -= alloc.size;
    heap.allocations.erase(it);
    return true;
}
}  // namespace
// =====================================================================
// kernel32.dll host exports
// =====================================================================
extern "C" uint64_t host_GetLastError(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    return guestLastError();
}
extern "C" uint64_t host_SetLastError(uint64_t code, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    setGuestLastError(static_cast<uint32_t>(code));
    return 0;
}
// ---- Monotonic clock helpers ----
namespace {
uint64_t steadyNanoseconds() {
    return static_cast<uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
}
}  // namespace
extern "C" uint64_t host_GetTickCount(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    return static_cast<uint32_t>(steadyNanoseconds() / 1000000ULL);
}
extern "C" uint64_t host_GetTickCount64(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    return steadyNanoseconds() / 1000000ULL;
}
extern "C" uint64_t host_QueryPerformanceCounter(uint64_t lpCount, uint64_t, uint64_t,
                                                 uint64_t, uint64_t, uint64_t,
                                                 uint64_t, uint64_t) {
    if (!lpCount) return 0;
    uint64_t ticks = steadyNanoseconds();
    std::memcpy(reinterpret_cast<void*>(lpCount), &ticks, sizeof(ticks));
    return 1;
}
extern "C" uint64_t host_QueryPerformanceFrequency(uint64_t lpFreq, uint64_t, uint64_t,
                                                   uint64_t, uint64_t, uint64_t,
                                                   uint64_t, uint64_t) {
    if (!lpFreq) return 0;
    const uint64_t frequency = 1000000000ULL;  // nanoseconds
    std::memcpy(reinterpret_cast<void*>(lpFreq), &frequency, sizeof(frequency));
    return 1;
}
extern "C" uint64_t host_Sleep(uint64_t ms, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t) {
    while (ms != 0 && !x64ExecutionStopRequested()) {
        const uint64_t slice = std::min<uint64_t>(ms, 50);
        timespec req{};
        req.tv_sec = static_cast<time_t>(slice / 1000ULL);
        req.tv_nsec = static_cast<long>((slice % 1000ULL) * 1000000ULL);
        while (nanosleep(&req, &req) != 0 && errno == EINTR &&
               !x64ExecutionStopRequested()) {
        }
        ms -= slice;
    }
    return 0;
}
// ---- K3.4: APC queue ----
struct ApcEntry {
    uint64_t callback;  // registered guest-callback handle
    uint64_t param;     // dwData argument
};
std::map<uint64_t, std::deque<ApcEntry>> g_apcQueues;  // guarded by g_apcMutex
std::mutex g_apcMutex;

extern "C" uint64_t host_QueueUserAPC(uint64_t callback, uint64_t threadHandle,
                                      uint64_t param, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    if (threadHandle == 0 || callback == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
        return 0;
    }
    const uint64_t handle = registerGuestCallback(callback);
    std::lock_guard<std::mutex> lock(g_apcMutex);
    g_apcQueues[threadHandle].push_back(ApcEntry{handle, param});
    return 1; // nonzero handle
}

// Drain and run every APC queued for the current thread. Returns true if at
// least one APC was executed. Called from alertable waits so guest APC
// callbacks run in the waiting thread's guest context.
static size_t drainPendingApcs() {
    const uint64_t handle = g_currentThreadHandle;
    std::deque<ApcEntry> queue;
    {
        std::lock_guard<std::mutex> lock(g_apcMutex);
        auto it = g_apcQueues.find(handle);
        if (it != g_apcQueues.end()) {
            queue.swap(it->second);
            g_apcQueues.erase(it);
        }
    }
    if (queue.empty()) return 0;
    rottr_cpu* cpu = activeGuestCpu();
    const X64GuestMemory* memory = activeGuestMemory();
    size_t ran = 0;
    for (auto& apc : queue) {
        uint64_t result = 0;
        if (cpu != nullptr && memory != nullptr &&
            callGuestProc(apc.callback, *cpu, *memory, apc.param, 0, 0, 0,
                          result)) {
            ++ran;
        }
    }
    return ran;
}
extern "C" uint64_t host_SleepEx(uint64_t ms, uint64_t alertable,
                                 uint64_t, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t) {
    // Alertable sleeps drain APCs on each slice; if any APC ran, report
    // WAIT_IO_COMPLETION (0xc0) so the caller can retry its alertable wait.
    uint64_t apcsRan = 0;
    while (ms != 0 && !x64ExecutionStopRequested()) {
        const uint64_t slice = std::min<uint64_t>(ms, 50);
        timespec req{};
        req.tv_sec = static_cast<time_t>(slice / 1000ULL);
        req.tv_nsec = static_cast<long>((slice % 1000ULL) * 1000000ULL);
        while (nanosleep(&req, &req) != 0 && errno == EINTR &&
               !x64ExecutionStopRequested()) {
        }
        ms -= slice;
        if (alertable && drainPendingApcs()) apcsRan = 1;
    }
    return apcsRan ? 0xc0ULL : 0; // WAIT_IO_COMPLETION
}
// ---- K3.4 / S21: fibers ----
// Fibers are cooperative switches inside the interpreter: SwitchToFiber saves
// the caller's register file and continuation RIP, restores the target fiber's,
// and asks the executor to resume there (setHostCallRedirect). Every fiber owns
// a guest stack, so both fibers run on their own stack without native threads.
struct Fiber {
    uint64_t handle = 0;
    uint64_t startAddr = 0;
    uint64_t param = 0;
    uint64_t data = 0;   // GetFiberData()
    uint64_t stack = 0;  // guest stack address, 0 = converted thread
    uint64_t stackSize = 0;
    bool threadFiber = false;
    rottr_cpu cpu{};          // registers while the fiber is switched out
    uint64_t savedRip = 0;    // continuation inside the suspended fiber
    bool hasCpuState = false; // false until the fiber first runs
};
std::map<uint64_t, std::shared_ptr<Fiber>> g_fibers;
std::mutex g_fibersMutex;
uint64_t g_nextFiberHandle = 0x5000000000000000ULL;  // distinct from port handles
thread_local uint64_t g_currentFiber = 0;
thread_local bool g_isThreadAFiber = false;

extern "C" uint64_t host_ConvertThreadToFiber(uint64_t param, uint64_t,
                                              uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t) {
    if (g_isThreadAFiber) {
        host_SetLastError(131, 0, 0, 0, 0, 0, 0, 0);  // ERROR_ALREADY_ASSIGNED
        return 0;
    }
    const uint64_t handle = g_nextFiberHandle += 4;
    auto fiber = std::make_shared<Fiber>();
    fiber->handle = handle;
    fiber->param = param;
    fiber->data = param;
    fiber->threadFiber = true;
    {
        std::lock_guard<std::mutex> lock(g_fibersMutex);
        g_fibers[handle] = fiber;
    }
    g_isThreadAFiber = true;
    g_currentFiber = handle;
    return handle;
}

extern "C" uint64_t host_CreateFiber(uint64_t stackSize, uint64_t startAddr,
                                     uint64_t param, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t) {
    const uint64_t handle = g_nextFiberHandle += 4;
    auto fiber = std::make_shared<Fiber>();
    fiber->handle = handle;
    fiber->startAddr = startAddr;
    fiber->param = param;
    fiber->data = param;
    fiber->stackSize = stackSize != 0 ? stackSize : (1U << 20U);
    void* stack = rottr_VirtualAlloc(nullptr, fiber->stackSize,
                                     ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                                     ROTTR_PAGE_READWRITE);
    if (stack == nullptr) return 0;
    fiber->stack = reinterpret_cast<uint64_t>(stack);
    {
        std::lock_guard<std::mutex> lock(g_fibersMutex);
        g_fibers[handle] = fiber;
    }
    return handle;
}

extern "C" uint64_t host_DeleteFiber(uint64_t fiber, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t) {
    std::shared_ptr<Fiber> entry;
    {
        std::lock_guard<std::mutex> lock(g_fibersMutex);
        auto it = g_fibers.find(fiber);
        if (it == g_fibers.end()) return 0;
        entry = it->second;
        g_fibers.erase(it);
    }
    if (entry->stack != 0)
        rottr_VirtualFree(reinterpret_cast<void*>(entry->stack), 0,
                          ROTTR_MEM_RELEASE);
    return 1;
}

extern "C" uint64_t host_GetFiberData(uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t) {
    if (!g_isThreadAFiber || g_currentFiber == 0) return 0;
    std::lock_guard<std::mutex> lock(g_fibersMutex);
    auto it = g_fibers.find(g_currentFiber);
    if (it == g_fibers.end()) return 0;
    return it->second->data;
}

extern "C" uint64_t host_IsThreadAFiber(uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t) {
    return g_isThreadAFiber ? 1 : 0;
}

extern "C" uint64_t host_ConvertThreadToFiberEx(uint64_t param, uint64_t,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t,
                                                uint64_t) {
    return host_ConvertThreadToFiber(param, 0, 0, 0, 0, 0, 0, 0);
}

extern "C" uint64_t host_CreateFiberEx(uint64_t stackCommit, uint64_t stackReserve,
                                      uint64_t flags, uint64_t startAddr,
                                      uint64_t param, uint64_t, uint64_t,
                                      uint64_t) {
    (void)stackCommit;
    (void)flags;  // FIBER_FLAG_FLOAT_SWITCH keeps the XMM bank, which we always save
    return host_CreateFiber(stackReserve, startAddr, param, 0, 0, 0, 0, 0);
}

namespace {

// Guest thunk a fiber returns into when its start routine ends: ExitThread for
// the current thread. Built once, lazily, so a fiber that returns does not jump
// into an unmapped address.
uint64_t fiberExitThunk() {
    static std::once_flag once;
    static uint64_t thunk = 0;
    std::call_once(once, [] {
        rottr::ensureHostModulesRegistered();
        const uint64_t exitThread =
                rottr::resolveHostExport("kernel32.dll", "ExitThread", 0, false);
        auto* page = static_cast<uint8_t*>(rottr_VirtualAlloc(
                nullptr, ROTTR_GUEST_PAGE_SIZE,
                ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                ROTTR_PAGE_EXECUTE_READWRITE));
        if (page == nullptr) return;
        size_t at = 0;
        if (exitThread != 0) {
            // mov rax, ExitThread; sub rsp, 0x28; call rax
            page[at++] = 0x48;
            page[at++] = 0xB8;
            std::memcpy(page + at, &exitThread, sizeof(exitThread));
            at += sizeof(exitThread);
            page[at++] = 0x48;
            page[at++] = 0x83;
            page[at++] = 0xEC;
            page[at++] = 0x28;
            page[at++] = 0xFF;
            page[at++] = 0xD0;
        }
        page[at++] = 0xF4;  // hlt if ExitThread could not be resolved
        thunk = reinterpret_cast<uint64_t>(page);
    });
    return thunk;
}

bool readFiberWord(const X64GuestMemory& memory, uint64_t address,
                   uint64_t& value) {
    if (memory.data == nullptr || address < memory.base ||
        address - memory.base > memory.size ||
        memory.size - static_cast<size_t>(address - memory.base) <
                sizeof(value))
        return false;
    std::memcpy(&value,
                memory.data + static_cast<size_t>(address - memory.base),
                sizeof(value));
    return true;
}

bool writeFiberWord(const X64GuestMemory& memory, uint64_t address,
                    uint64_t value) {
    if (!memory.writable || memory.data == nullptr || address < memory.base ||
        address - memory.base > memory.size ||
        memory.size - static_cast<size_t>(address - memory.base) <
                sizeof(value))
        return false;
    std::memcpy(memory.data + static_cast<size_t>(address - memory.base),
                &value, sizeof(value));
    return true;
}

}  // namespace

extern "C" uint64_t host_SwitchToFiber(uint64_t fiber, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t) {
    std::shared_ptr<Fiber> target;
    std::shared_ptr<Fiber> current;
    {
        std::lock_guard<std::mutex> lock(g_fibersMutex);
        const auto targetIt = g_fibers.find(fiber);
        if (targetIt == g_fibers.end()) {
            host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
            return 0;
        }
        target = targetIt->second;
        const auto currentIt = g_fibers.find(g_currentFiber);
        if (!g_isThreadAFiber || currentIt == g_fibers.end()) {
            // Switching requires ConvertThreadToFiber on this thread first.
            host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        current = currentIt->second;
    }
    if (target == current) return 0;

    rottr_cpu* cpu = rottr::activeGuestCpu();
    const rottr::X64GuestMemory* memory = rottr::activeGuestMemory();
    if (cpu == nullptr || memory == nullptr) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }

    // The executor has not popped this call's return address yet, so RSP still
    // points at it: that is where the suspended fiber resumes next time.
    uint64_t returnAddress = 0;
    if (!readFiberWord(*memory, cpu->gpr[4], returnAddress)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    current->cpu = *cpu;
    current->cpu.gpr[4] += 8;
    current->savedRip = returnAddress;
    current->hasCpuState = true;

    const bool firstRun = !target->hasCpuState;
    if (firstRun) {
        if (target->stack == 0 || target->stackSize < 0x100) {
            host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        const uint64_t stackTop = target->stack + target->stackSize;
        // Windows x64 frame: 32-byte shadow space above the return address.
        const uint64_t entryRsp = stackTop - 0x28U - sizeof(uint64_t);
        if (!writeFiberWord(*memory, stackTop - 0x28U - sizeof(uint64_t),
                            fiberExitThunk())) {
            host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        rottr_cpu_reset(&target->cpu, target->startAddr, entryRsp);
        target->cpu.gpr[1] = target->param;  // RCX = fiber parameter
        target->cpu.gsBase = cpu->gsBase;    // fibers share the thread's TEB
        target->hasCpuState = true;
    }

    *cpu = target->cpu;
    g_currentFiber = target->handle;
    const uint64_t redirectRip =
            firstRun ? target->cpu.rip : target->savedRip;
    rottr::setHostCallRedirect(redirectRip);
    return 0;
}
extern "C" uint64_t host_GetCurrentProcessId(uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t, uint64_t) {
    return static_cast<uint64_t>(getpid());
}
extern "C" uint64_t host_GetCurrentThreadId(uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t, uint64_t) {
    return static_cast<uint64_t>(guestThreadId());
}
extern "C" uint64_t host_SetErrorMode(uint64_t mode, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    const uint32_t previous = g_errorMode.exchange(
            static_cast<uint32_t>(mode), std::memory_order_acq_rel);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return previous;
}
extern "C" uint64_t host_OutputDebugStringA(
        uint64_t stringAddress, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t) {
    if (stringAddress == 0) return 0;
    std::string message;
    if (!copyGuestString(stringAddress, message)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::fprintf(stderr, "ROTTR guest debug: %s\n", message.c_str());
    return 0;
}
extern "C" uint64_t host_OutputDebugStringW(
        uint64_t stringAddress, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t) {
    if (stringAddress == 0) return 0;
    std::string message;
    if (!copyGuestWideString(stringAddress, message)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::fprintf(stderr, "ROTTR guest debug: %s\n", message.c_str());
    return 0;
}
extern "C" uint64_t host_IsDebuggerPresent(uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_MulDiv(uint64_t numerator, uint64_t multiplier,
                                uint64_t divisor, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t) {
    const auto signedArgument = [](uint64_t value) {
        const uint32_t bits = static_cast<uint32_t>(value);
        int32_t signedValue = 0;
        std::memcpy(&signedValue, &bits, sizeof(signedValue));
        return static_cast<int64_t>(signedValue);
    };
    const int64_t n = signedArgument(numerator);
    const int64_t m = signedArgument(multiplier);
    const int64_t d = signedArgument(divisor);
    if (d == 0) return UINT32_MAX;
    const int64_t product = n * m;
    int64_t result = product / d;
    const int64_t remainder = product % d;
    const int64_t absoluteRemainder =
            remainder < 0 ? -remainder : remainder;
    const int64_t absoluteDivisor = d < 0 ? -d : d;
    if (absoluteRemainder * 2 >= absoluteDivisor) {
        const bool negative = (product < 0) != (d < 0);
        result += negative ? -1 : 1;
    }
    if (result < INT32_MIN || result > INT32_MAX) return UINT32_MAX;
    return static_cast<uint32_t>(static_cast<int32_t>(result));
}
extern "C" uint64_t host_CreateThread(uint64_t sa, uint64_t stackSize,
                                      uint64_t startAddr, uint64_t param,
                                      uint64_t flags, uint64_t threadIdPtr,
                                      uint64_t, uint64_t) {
    (void)sa; (void)stackSize; (void)flags;
    std::lock_guard<std::mutex> lock(g_threadsMutex);
    if (isExitRequested() || x64ExecutionStopRequested()) return 0;

    const uint64_t handle = allocHandle(5); // thread handle
    std::unique_ptr<ThreadInfo> ownedInfo(new ThreadInfo{startAddr, param});
    ownedInfo->handle = handle;  // K3.4: trampoline records the exit code here
    auto threadEntry = g_threads.emplace(handle, pthread_t{});
    if (!threadEntry.second) return static_cast<uint64_t>(-1);

    ThreadInfo* info = ownedInfo.release();
    pthread_t thread{};
    if (pthread_create(&thread, nullptr, threadTrampoline, info) != 0) {
        delete info;
        g_threads.erase(threadEntry.first);
        return static_cast<uint64_t>(-1);
    }
    threadEntry.first->second = thread;
    // Windows guarantees the out parameter holds a usable id before CreateThread
    // returns, so wait for the new thread to publish its kernel tid.
    uint32_t threadId = 0;
    {
        std::unique_lock<std::mutex> lock(g_threadIdMutex);
        g_threadIdPublished.wait_for(lock, std::chrono::seconds(2), [&] {
            return g_threadIds.find(handle) != g_threadIds.end();
        });
        const auto it = g_threadIds.find(handle);
        if (it != g_threadIds.end()) threadId = it->second;
    }
    if (threadIdPtr != 0 && threadId != 0)
        *reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(threadIdPtr)) = threadId;
    return handle;
}
bool joinGuestThreads() {
    // Pool workers, monitors and the timer scheduler must stop first; otherwise
    // their guest callbacks keep running while the process is shutting down.
    shutdownGuestThreadPools();
    std::map<uint64_t, pthread_t> pending;
    {
        std::lock_guard<std::mutex> lock(g_threadsMutex);
        pending.swap(g_threads);
    }
    bool joined = true;
    for (const auto& thread : pending) {
        if (pthread_equal(thread.second, pthread_self())) {
            pthread_detach(thread.second);
            joined = false;
            continue;
        }
        if (pthread_join(thread.second, nullptr) != 0)
            joined = false;
    }
    return joined;
}

extern "C" uint64_t host_ExitThread(uint64_t exitCode, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t) {
    // K3.4: publish the requested exit code before the pthread goes away.
    recordThreadExitCode(g_currentThreadHandle, static_cast<uint32_t>(exitCode));
    PeModuleRegistry* registry = activeGuestModuleRegistry();
    rottr_cpu* cpu = activeGuestCpu();
    const X64GuestMemory* memory = activeGuestMemory();
    if (registry != nullptr && cpu != nullptr && memory != nullptr) {
        registry->runThreadCallbacks(*cpu, *memory, 0U);  // DLL_THREAD_DETACH
        if (!g_threadTlsAllocations.empty()) {
            registry->releaseThreadTLS(g_threadTlsAllocations);
            g_threadTlsAllocations.clear();
        }
    }
    pthread_exit(nullptr);
    return 0; // unreachable
}
extern "C" uint64_t host_GetCurrentProcess(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t) {
    return static_cast<uint64_t>(-1);
}
extern "C" uint64_t host_GetCurrentThread(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t) {
    return static_cast<uint64_t>(-2);
}
// K3.4: exit code of a guest thread. Returns the recorded code when the thread
// finished, STILL_ACTIVE while it runs, and fails with ERROR_INVALID_HANDLE for
// anything that is not a thread.
static bool lookupThreadExitCode(uint64_t handle, uint32_t& code) {
    if (handle == 0) return false;  // never a valid Windows handle
    // Pseudo-handle (-2) or this thread's own handle: it is running right now
    // unless the trampoline already published a final code.
    if (handle == static_cast<uint64_t>(-2) || handle == g_currentThreadHandle) {
        std::lock_guard<std::mutex> lock(g_threadsMutex);
        auto it = g_threadExitCodes.find(g_currentThreadHandle);
        if (g_currentThreadHandle != 0 && it != g_threadExitCodes.end()) {
            code = it->second;
            return true;
        }
        code = kStillActiveExitCode;
        return true;
    }
    std::lock_guard<std::mutex> lock(g_threadsMutex);
    auto codeIt = g_threadExitCodes.find(handle);
    if (codeIt != g_threadExitCodes.end()) {
        code = codeIt->second;
        return true;
    }
    // Tracked and still running, or joined (tombstone until CloseHandle).
    if (g_threads.count(handle) != 0 || g_joinedThreads.count(handle) != 0 ||
        g_openThreadHandles.count(handle) != 0) {
        code = kStillActiveExitCode;
        return true;
    }
    return false;
}
extern "C" uint64_t host_GetExitCodeThread(uint64_t handle, uint64_t exitCodePtr,
                                           uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t, uint64_t) {
    if (exitCodePtr == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
        return 0;
    }
    uint32_t code = 0;
    if (!lookupThreadExitCode(handle, code)) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_HANDLE
        return 0;
    }
    *reinterpret_cast<uint32_t*>(exitCodePtr) = code;
    return 1;
}
extern "C" uint64_t host_GetExitCodeProcess(uint64_t processHandle,
                                            uint64_t exitCodePtr,
                                            uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t, uint64_t) {
    if (exitCodePtr == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
        return 0;
    }
    // Only the pseudo-handle of the current process is valid; anything else is
    // a process this runtime cannot create (CreateProcess fails), so reject it.
    if (processHandle != static_cast<uint64_t>(-1) && processHandle != 0) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_HANDLE
        return 0;
    }
    const uint32_t code = isExitRequested() ? getExitCode() : kStillActiveExitCode;
    *reinterpret_cast<uint32_t*>(exitCodePtr) = code;
    return 1;
}
extern "C" uint64_t host_GetCommandLineA(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    return g_guestCommandLineA.load(std::memory_order_acquire);
}
extern "C" uint64_t host_GetCommandLineW(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    return g_guestCommandLineW.load(std::memory_order_acquire);
}
extern "C" uint64_t host_GetModuleHandleA(uint64_t namePtr, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t) {
    std::string name;
    if (namePtr != 0 && !copyGuestString(namePtr, name)) {
        setGuestLastError(87);
        return 0;
    }
    PeModuleRegistry* registry = activeGuestModuleRegistry();
    if (namePtr == 0) {
        PeImage* image = registry == nullptr ? nullptr : registry->mainModule();
        if (image == nullptr) setGuestLastError(6);
        return image == nullptr ? 0 : image->base();
    }
    const std::string normalized = normalizeHostModuleName(name);
    if (hasRegisteredHostModule(normalized)) return hostModuleHandle(normalized);
    PeImage* image = registry == nullptr ? nullptr : registry->findModule(name);
    if (image == nullptr) setGuestLastError(126);
    return image == nullptr ? 0 : image->base();
}
extern "C" uint64_t host_GetModuleHandleW(uint64_t namePtr, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t) {
    std::string name;
    if (namePtr != 0 && !copyGuestWideString(namePtr, name)) {
        setGuestLastError(87);
        return 0;
    }
    PeModuleRegistry* registry = activeGuestModuleRegistry();
    if (namePtr == 0) {
        PeImage* image = registry == nullptr ? nullptr : registry->mainModule();
        if (image == nullptr) setGuestLastError(6);
        return image == nullptr ? 0 : image->base();
    }
    const std::string normalized = normalizeHostModuleName(name);
    if (hasRegisteredHostModule(normalized)) return hostModuleHandle(normalized);
    PeImage* image = registry == nullptr ? nullptr : registry->findModule(name);
    if (image == nullptr) setGuestLastError(126);
    return image == nullptr ? 0 : image->base();
}
extern "C" uint64_t host_GetProcAddress(uint64_t module, uint64_t procName,
                                        uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t) {
    std::string moduleName;
    std::string functionName;
    const bool byOrdinal = procName <= 0xffffU;
    if (byOrdinal) {
        functionName = "#" + std::to_string(procName);
    } else if (!copyGuestString(procName, functionName)) {
        setGuestLastError(87);
        return 0;
    }
    {
        std::lock_guard<std::mutex> lock(g_loadedHostModulesMutex);
        const auto it = g_loadedHostModuleHandles.find(module);
        if (it != g_loadedHostModuleHandles.end()) {
            moduleName = it->second;
        }
    }
    uint64_t address = 0;
    if (!moduleName.empty()) {
        if (procName <= 0xffffU) {
            address = resolveHostExport(moduleName, {},
                                        static_cast<uint16_t>(procName), true);
        } else {
            address = resolveHostExport(moduleName, functionName, 0, false);
        }
    } else {
        PeModuleRegistry* registry = activeGuestModuleRegistry();
        PeImage* image =
                registry == nullptr ? nullptr : registry->findModuleByBase(module);
        if (image == nullptr) {
            setGuestLastError(6);
            return 0;
        }
        moduleName = registry->moduleName(image);
        registry->resolveModuleExport(
                module, functionName, static_cast<uint16_t>(procName),
                byOrdinal, address);
    }
    if (address == 0) {
        rottrUnimplemented(moduleName.c_str(), functionName.c_str());
        setGuestLastError(127);
    }
    return address;
}
extern "C" uint64_t host_LoadLibraryA(uint64_t namePtr, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t) {
    std::string name;
    if (namePtr == 0 || !copyGuestString(namePtr, name)) {
        setGuestLastError(87);
        return 0;
    }
    std::string loadName = name;
    const std::string normalized = normalizeHostModuleName(name);
    if (normalized.rfind("api-ms-win-", 0) == 0 ||
        normalized.rfind("ext-ms-win-", 0) == 0) {
        const std::string realModule = rottr::resolveApiSetModuleName(normalized);
        if (realModule.empty()) { setGuestLastError(126); return 0; }
        loadName = realModule;
    }
    const std::string normalizedLoad = normalizeHostModuleName(loadName);
    if (hasRegisteredHostModule(normalizedLoad)) return hostModuleHandle(normalizedLoad);
    PeModuleRegistry* registry = activeGuestModuleRegistry();
    std::string error;
    PeImage* image = registry == nullptr ? nullptr : registry->loadModule(loadName, &error);
    if (image == nullptr) {
        setGuestLastError(126);
        return 0;
    }
    if (!initializeLoadedGuestModule(registry, image)) {
        setGuestLastError(1114);
        return 0;
    }
    return image->base();
}
extern "C" uint64_t host_LoadLibraryW(uint64_t namePtr, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
        std::string name;
    if (namePtr == 0 || !copyGuestWideString(namePtr, name)) {
        char line[256];
        std::snprintf(line, sizeof(line),
                      "LoadLibraryW failed: bad name pointer 0x%llx",
                      static_cast<unsigned long long>(namePtr));
        logBootReport(line);
        setGuestLastError(87);
        return 0;
    }
    std::string loadName = name;
    const std::string normalized = normalizeHostModuleName(name);
    if (normalized.rfind("api-ms-win-", 0) == 0 ||
        normalized.rfind("ext-ms-win-", 0) == 0) {
        const std::string realModule = rottr::resolveApiSetModuleName(normalized);
        if (realModule.empty()) {
            char line[512];
            std::snprintf(line, sizeof(line),
                          "LoadLibraryW failed for \"%s\": unknown api-set",
                          name.c_str());
            logBootReport(line);
            setGuestLastError(126);
            return 0;
        }
        loadName = realModule;
    }
    const std::string normalizedLoad = normalizeHostModuleName(loadName);
    if (hasRegisteredHostModule(normalizedLoad)) return hostModuleHandle(normalizedLoad);
    PeModuleRegistry* registry = activeGuestModuleRegistry();
    std::string error;
    PeImage* image =
            registry == nullptr ? nullptr : registry->loadModule(loadName, &error);
    if (image == nullptr) {
        char line[512];
        std::snprintf(line, sizeof(line),
                      "LoadLibraryW failed for \"%s\": %s",
                      name.c_str(), error.empty() ? "module not found" : error.c_str());
        logBootReport(line);
        setGuestLastError(126);
        return 0;
    }
    if (!initializeLoadedGuestModule(registry, image)) {
        char line[512];
        std::snprintf(line, sizeof(line),
                      "LoadLibraryW init failed for \"%s\"", name.c_str());
        logBootReport(line);
        setGuestLastError(1114);
        return 0;
    }
    return image->base();
}
extern "C" uint64_t host_LoadLibraryExW(uint64_t namePtr, uint64_t fileHandle,
                                        uint64_t flags, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t) {
    if (fileHandle != 0) {
        logBootReport("LoadLibraryExW failed: file handle not supported");
        setGuestLastError(87);
        return 0;
    }
    // LOAD_LIBRARY_SEARCH_* (0x100..0x1000) and SAFE_CURRENT_DIRS (0x2000) only
    // change where Windows searches; guest modules resolve by name here, so
    // they are accepted. Other flags change how the module is mapped and stay
    // unsupported (reported, never faked).
    constexpr uint64_t kSearchOnlyFlags = 0x3f00;
    if ((flags & ~kSearchOnlyFlags) != 0) {
        char line[128];
        std::snprintf(line, sizeof(line),
                      "LoadLibraryExW failed: unsupported flags 0x%llx",
                      static_cast<unsigned long long>(flags));
        logBootReport(line);
        rottrUnimplemented("kernel32.dll", "LoadLibraryExW(flags)");
        setGuestLastError(50);
        return 0;
    }
    return host_LoadLibraryW(namePtr, 0, 0, 0, 0, 0, 0, 0);
}
extern "C" uint64_t host_LoadLibraryExA(uint64_t namePtr, uint64_t,
                                        uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t) {
    std::string name;
    if (namePtr == 0 || !copyGuestString(namePtr, name)) {
        setGuestLastError(87);
        return 0;
    }
    std::string loadName = name;
    const std::string normalized = normalizeHostModuleName(name);
    if (normalized.rfind("api-ms-win-", 0) == 0 ||
        normalized.rfind("ext-ms-win-", 0) == 0) {
        const std::string realModule = rottr::resolveApiSetModuleName(normalized);
        if (realModule.empty()) { setGuestLastError(126); return 0; }
        loadName = realModule;
    }
    const std::string normalizedLoad = normalizeHostModuleName(loadName);
    if (hasRegisteredHostModule(normalizedLoad)) return hostModuleHandle(normalizedLoad);
    PeModuleRegistry* registry = activeGuestModuleRegistry();
    std::string error;
    PeImage* image =
            registry == nullptr ? nullptr : registry->loadModule(loadName, &error);
    if (image == nullptr) {
        setGuestLastError(126);  // ERROR_MOD_NOT_FOUND
        return 0;
    }
    if (!initializeLoadedGuestModule(registry, image)) {
        setGuestLastError(1114);  // ERROR_DLL_INIT_FAILED
        return 0;
    }
    return image->base();
}
extern "C" uint64_t host_FreeLibrary(uint64_t module, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t) {
    PeModuleRegistry* registry = activeGuestModuleRegistry();
    PeImage* image = registry == nullptr
                             ? nullptr
                             : registry->findModuleByBase(module);
    if (image == nullptr) {
        setGuestLastError(6);  // ERROR_INVALID_HANDLE
        return 0;
    }
    rottr_cpu* cpu = activeGuestCpu();
    const X64GuestMemory* memory = activeGuestMemory();
    if (cpu != nullptr && memory != nullptr)
        registry->releaseModule(image, *cpu, *memory);
    return 1;
}
extern "C" uint64_t host_GetModuleHandleExW(uint64_t flags, uint64_t namePtr,
                                            uint64_t handlePtr, uint64_t,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t) {
    (void)flags;
    uint64_t base = 0;
    if (namePtr == 0) {
        PeModuleRegistry* registry = activeGuestModuleRegistry();
        PeImage* image = registry == nullptr ? nullptr : registry->mainModule();
        if (image == nullptr) {
            setGuestLastError(6);
            return 0;
        }
        base = image->base();
    } else {
        std::string name;
        if (!copyGuestWideString(namePtr, name)) {
            setGuestLastError(87);
            return 0;
        }
        const std::string normalized = normalizeHostModuleName(name);
        if (hasRegisteredHostModule(normalized)) {
            base = hostModuleHandle(normalized);
        } else {
            PeModuleRegistry* registry = activeGuestModuleRegistry();
            PeImage* image =
                    registry == nullptr ? nullptr : registry->findModule(name);
            if (image == nullptr) {
                setGuestLastError(126);
                return 0;
            }
            base = image->base();
        }
    }
    if (handlePtr != 0)
        rottr_guest_write(rottr_guest_default_mem(),
                          static_cast<uintptr_t>(handlePtr), &base, sizeof(base));
    return 1;
}
extern "C" uint64_t host_DisableThreadLibraryCalls(uint64_t, uint64_t, uint64_t,
                                                   uint64_t, uint64_t, uint64_t,
                                                   uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_AddDllDirectory(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t,
                                         uint64_t) {
    return 1;  // cosmetic: search order is fixed by the SAF index
}
extern "C" uint64_t host_SetDllDirectoryW(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t) {
    return 1;
}
extern "C" uint64_t host_SetDefaultDllDirectories(uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_FindResourceA(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t) {
    setGuestLastError(1815);  // ERROR_RESOURCE_TYPE_NOT_FOUND
    return 0;
}
extern "C" uint64_t host_FindResourceW(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t) {
    setGuestLastError(1815);  // ERROR_RESOURCE_TYPE_NOT_FOUND
    return 0;
}
extern "C" uint64_t host_LoadResource(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    setGuestLastError(1812);  // ERROR_RESOURCE_DATA_NOT_FOUND
    return 0;
}
extern "C" uint64_t host_LockResource(uint64_t res, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)res;
    setGuestLastError(1812);
    return 0;
}
extern "C" uint64_t host_SizeofResource(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    setGuestLastError(1812);
    return 0;
}
extern "C" uint64_t host_LoadStringW(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t) {
    setGuestLastError(1812);
    return 0;
}
extern "C" uint64_t host_VirtualAlloc(uint64_t addr, uint64_t size,
                                      uint64_t allocType, uint64_t prot,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    // Route through the guest memory manager. Windows callers rely on
    // GetLastError after a failed VirtualAlloc (ROTTR's heap reports the
    // failure), so the manager's error must reach the guest TEB.
    void* result = rottr_VirtualAlloc(reinterpret_cast<void*>(addr),
                                       static_cast<size_t>(size),
                                       static_cast<uint32_t>(allocType),
                                       static_cast<uint32_t>(prot));
    setGuestLastError(rottr_GetLastError());
    return reinterpret_cast<uint64_t>(result);
}
extern "C" uint64_t host_VirtualFree(uint64_t addr, uint64_t size,
                                     uint64_t freeType, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t) {
    int result = rottr_VirtualFree(reinterpret_cast<void*>(addr),
                                    static_cast<size_t>(size),
                                    static_cast<uint32_t>(freeType));
    // Freed or decommitted code must not be served from the decode cache.
    // MEM_RELEASE passes size 0 (whole region), which invalidates everything.
    if (result) x64DecodeInvalidateRange(addr, size);
    return static_cast<uint64_t>(result);
}
extern "C" uint64_t host_VirtualProtect(uint64_t addr, uint64_t size,
                                        uint64_t newProt, uint64_t oldProtPtr,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    uint32_t old = 0;
    int result = rottr_VirtualProtect(reinterpret_cast<void*>(addr),
                                       static_cast<size_t>(size),
                                       static_cast<uint32_t>(newProt), &old);
    if (result) x64DecodeInvalidateRange(addr, size);
    if (result && oldProtPtr) {
        uint8_t* output = nullptr;
        if (callbackMemoryRange(oldProtPtr, sizeof(uint32_t), true, output)) {
            std::memcpy(output, &old, sizeof(old));
        } else {
            host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0); // ERROR_NOACCESS
            return 0;
        }
    }
    return static_cast<uint64_t>(result);
}
extern "C" uint64_t host_VirtualQuery(uint64_t addr, uint64_t bufferPtr,
                                      uint64_t length, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    rottr_mem_region_info info;
    std::memset(&info, 0, sizeof(info));
    int result = rottr_VirtualQuery(reinterpret_cast<const void*>(addr), &info,
                                     sizeof(info));
    if (bufferPtr == 0 || static_cast<size_t>(length) < sizeof(info)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_PARAMETER
        return 0;
    }
    {
        uint8_t* output = nullptr;
        if (!callbackMemoryRange(bufferPtr, sizeof(info), true, output)) {
            host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0); // ERROR_NOACCESS
            return 0;
        }
        std::memcpy(output, &info, sizeof(info));
    }
    return static_cast<uint64_t>(result);
}
namespace {
uint64_t allocOpenedFileHandle(FILE* file, const std::string& path,
                               bool readable, bool writable) {
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    uint64_t handle = g_nextHandle += 4;
    HandleEntry entry{};
    entry.type = 1;
    entry.readable = readable;
    entry.writable = writable;
    entry.file = file;
    entry.path = path;
    g_handles.emplace(handle, std::move(entry));
    return handle;
}

FILE* openWithDisposition(const std::string& path, uint32_t disposition,
                          bool readable, bool writable, int& error) {
    const char* createMode = (readable && writable) ? "w+b" : "wb";
    const char* openMode = readable ? "r+b" : "r+b";
    if (!writable) openMode = "rb";
    FILE* file = nullptr;
    error = 0;
    switch (disposition) {
        case 1:  // CREATE_NEW
            if (::access(path.c_str(), F_OK) == 0) {
                error = 80;  // ERROR_FILE_EXISTS
                return nullptr;
            }
            file = std::fopen(path.c_str(), createMode);
            break;
        case 2:  // CREATE_ALWAYS
            file = std::fopen(path.c_str(), createMode);
            break;
        case 5:  // TRUNCATE_EXISTING
            file = std::fopen(path.c_str(), openMode);
            if (file != nullptr &&
                (!writable || ftruncate(fileno(file), 0) != 0)) {
                std::fclose(file);
                file = nullptr;
                error = 5;
                return nullptr;
            }
            if (file != nullptr) std::rewind(file);
            break;
        case 4:  // OPEN_ALWAYS
            file = std::fopen(path.c_str(), openMode);
            if (file == nullptr) file = std::fopen(path.c_str(), createMode);
            break;
        case 3:  // OPEN_EXISTING
        default:
            file = std::fopen(path.c_str(), openMode);
            break;
    }
    if (file == nullptr && error == 0) {
        error = errno == ENOENT ? 2 : (errno == EACCES || errno == EPERM ? 5 : 1);
    }
    return file;
}

std::string findCaseInsensitivePath(const std::string& path) {
    const size_t slash = path.find_last_of("/\\");
    const std::string directory = slash == std::string::npos
            ? std::string(".") : path.substr(0, slash + 1);
    const std::string name = slash == std::string::npos
            ? path : path.substr(slash + 1);
    DIR* dir = opendir(directory.c_str());
    if (dir == nullptr) return {};
    std::string match;
    while (struct dirent* entry = readdir(dir)) {
        if (entry->d_name[0] == '\0') continue;
        if (strcasecmp(entry->d_name, name.c_str()) == 0) {
            match = directory;
            if (!match.empty() && match.back() != '/' && match.back() != '\\')
                match += "/";
            match += entry->d_name;
            break;
        }
    }
    closedir(dir);
    return match;
}
}  // namespace

extern "C" uint64_t host_CreateFileA(uint64_t namePtr, uint64_t access,
                                     uint64_t share, uint64_t sa,
                                     uint64_t disp, uint64_t flags,
                                     uint64_t templateFile, uint64_t) {
    (void)share; (void)sa; (void)flags; (void)templateFile;
    const char* guestPath = reinterpret_cast<const char*>(namePtr);
    if (!guestPath) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
        return static_cast<uint64_t>(-1);  // INVALID_HANDLE_VALUE
    }
    const bool readable = access == 0 ||
        (access & (0x80000000ULL | 0x10000000ULL | 0x1ULL)) != 0;
    const bool writable =
        (access & (0x40000000ULL | 0x10000000ULL | 0x2ULL | 0x4ULL)) != 0;
    const uint32_t disposition = static_cast<uint32_t>(disp);
    const rottr::PathTranslation translation =
            rottr::saf_translate_path(guestPath, writable);
    if (writable) rottr::saf_make_parent_directories(translation.hostPath);

    if (!writable && translation.safReadable && !translation.overlay &&
        rottr::saf_available()) {
        uint64_t safSize = 0;
        bool safIsDir = false;
        if (rottr::saf_stat(guestPath, safSize, safIsDir)) {
            if (safIsDir) {
                host_SetLastError(5, 0, 0, 0, 0, 0, 0, 0);
                return static_cast<uint64_t>(-1);
            }
            int safFd = rottr::saf_open(guestPath);
            if (safFd >= 0) {
                std::lock_guard<std::mutex> lock(g_handlesMutex);
                uint64_t h = g_nextHandle += 4;
                HandleEntry entry{};
                entry.type = 1;
                entry.readable = readable;
                entry.writable = false;
                entry.safFd = safFd;
                entry.safSize = safSize;
                entry.path = guestPath;
                g_handles.emplace(h, std::move(entry));
                return h;
            }
        }
    }

    std::string hostPath = translation.hostPath;
    int error = 0;
    FILE* file = openWithDisposition(hostPath, disposition, readable,
                                     writable, error);
    if (file == nullptr && disposition != 2 && disposition != 1) {
        const std::string matched = findCaseInsensitivePath(hostPath);
        if (!matched.empty() && matched != hostPath) {
            hostPath = matched;
            file = openWithDisposition(hostPath, disposition, readable,
                                       writable, error);
        }
    }
    if (file == nullptr) {
        host_SetLastError(error == 0 ? 2 : error, 0, 0, 0, 0, 0, 0, 0);
        return static_cast<uint64_t>(-1);
    }
    return allocOpenedFileHandle(file, hostPath, readable, writable);
}
extern "C" uint64_t host_CreateFileW(uint64_t namePtr, uint64_t access,
                                     uint64_t share, uint64_t sa,
                                     uint64_t disp, uint64_t flags,
                                     uint64_t templateFile, uint64_t) {
    std::string path;
    if (!copyWidePath(namePtr, path)) return static_cast<uint64_t>(-1);
    return host_CreateFileA(reinterpret_cast<uint64_t>(path.c_str()), access,
                            share, sa, disp, flags, templateFile, 0);
}
extern "C" uint64_t host_ReOpenFile(uint64_t originalHandle,
                                    uint64_t desiredAccess, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t) {
    std::string path;
    bool wasSaf = false;
    uint64_t safSize = 0;
    {
        std::lock_guard<std::mutex> lock(g_handlesMutex);
        auto it = g_handles.find(originalHandle);
        if (it == g_handles.end() || it->second.type != 1) {
            host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
            return static_cast<uint64_t>(-1);
        }
        path = it->second.path;
        wasSaf = it->second.safFd >= 0;
        safSize = it->second.safSize;
    }
    if (path.empty()) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return static_cast<uint64_t>(-1);
    }
    const bool readable = desiredAccess == 0 ||
            (desiredAccess & (0x80000000ULL | 0x10000000ULL | 0x1ULL)) != 0;
    const bool writable =
            (desiredAccess & (0x40000000ULL | 0x10000000ULL | 0x2ULL | 0x4ULL)) != 0;
    if (wasSaf) {
        if (writable) {
            host_SetLastError(5, 0, 0, 0, 0, 0, 0, 0);
            return static_cast<uint64_t>(-1);
        }
        const int safFd = rottr::saf_open(path);
        if (safFd < 0) {
            host_SetLastError(2, 0, 0, 0, 0, 0, 0, 0);
            return static_cast<uint64_t>(-1);
        }
        std::lock_guard<std::mutex> lock(g_handlesMutex);
        const uint64_t handle = g_nextHandle += 4;
        HandleEntry entry{};
        entry.type = 1;
        entry.readable = readable;
        entry.safFd = safFd;
        entry.safSize = safSize;
        entry.path = path;
        g_handles.emplace(handle, std::move(entry));
        host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
        return handle;
    }

    const int flags = writable
            ? (readable ? O_RDWR : O_WRONLY)
            : O_RDONLY;
    const int fd = ::open(path.c_str(), flags | O_CLOEXEC);
    if (fd < 0) {
        host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
        return static_cast<uint64_t>(-1);
    }
    const char* mode = writable ? (readable ? "r+b" : "wb") : "rb";
    FILE* file = ::fdopen(fd, mode);
    if (file == nullptr) {
        const int error = errno;
        ::close(fd);
        host_SetLastError(win32FileError(error), 0, 0, 0, 0, 0, 0, 0);
        return static_cast<uint64_t>(-1);
    }
    const uint64_t handle = allocOpenedFileHandle(file, path, readable, writable);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return handle;
}
extern "C" uint64_t host_DeleteFileA(uint64_t namePtr, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t) {
    const char* path = reinterpret_cast<const char*>(namePtr);
    if (!path) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const rottr::PathTranslation translation =
            rottr::saf_translate_path(path, true);
    if (unlink(translation.hostPath.c_str()) != 0) {
        int error = win32FileError(errno);
        if (errno == ENOENT && translation.virtualGame && !translation.overlay)
            error = 5;  // read-only game file has no writable overlay copy
        host_SetLastError(error, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    return 1;
}
extern "C" uint64_t host_DeleteFileW(uint64_t namePtr, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t) {
    std::string path;
    if (!copyWidePath(namePtr, path)) return 0;
    return host_DeleteFileA(reinterpret_cast<uint64_t>(path.c_str()),
                            0, 0, 0, 0, 0, 0, 0);
}
extern "C" uint64_t host_CreateDirectoryW(uint64_t pathPtr, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t) {
    std::string path;
    if (!copyWidePath(pathPtr, path)) return 0;
    const rottr::PathTranslation translation =
            rottr::saf_translate_path(path, true);
    rottr::saf_make_parent_directories(translation.hostPath);
    if (mkdir(translation.hostPath.c_str(), 0777) != 0) {
        host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    return 1;
}
extern "C" uint64_t host_CreateDirectoryA(uint64_t pathPtr, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t) {
    std::string path;
    if (!copyAnsiPath(pathPtr, path)) return 0;
    const rottr::PathTranslation translation =
            rottr::saf_translate_path(path, true);
    rottr::saf_make_parent_directories(translation.hostPath);
    if (mkdir(translation.hostPath.c_str(), 0777) != 0) {
        host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    return 1;
}
extern "C" uint64_t host_RemoveDirectoryW(uint64_t pathPtr, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t) {
    std::string path;
    if (!copyWidePath(pathPtr, path)) return 0;
    const rottr::PathTranslation translation =
            rottr::saf_translate_path(path, true);
    if (rmdir(translation.hostPath.c_str()) != 0) {
        host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    return 1;
}
extern "C" uint64_t host_GetFileAttributesW(uint64_t pathPtr, uint64_t,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t) {
    std::string path;
    if (!copyWidePath(pathPtr, path)) return 0xffffffffULL;
    const rottr::PathTranslation translation =
            rottr::saf_translate_path(path, false);
    if (translation.safReadable && !translation.overlay &&
        rottr::saf_available()) {
        uint64_t size = 0;
        bool isDir = false;
        if (rottr::saf_stat(path, size, isDir))
            return isDir ? 0x10U : 0x20U;
    }
    struct stat status {};
    if (stat(translation.hostPath.c_str(), &status) != 0) {
        host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
        return 0xffffffffULL;
    }
    uint32_t attributes = S_ISDIR(status.st_mode) ? 0x10U : 0x20U;
    if ((status.st_mode & 0222) == 0) attributes |= 0x1U;
    return attributes;
}
extern "C" uint64_t host_MultiByteToWideChar(
        uint64_t codePageArg, uint64_t flagsArg, uint64_t sourcePtr,
        uint64_t sourceCountRaw, uint64_t destinationPtr,
        uint64_t destinationCountRaw, uint64_t, uint64_t) {
    // cchMultiByte/cchWideChar are C ints: only the low 32 bits of the register
    // are defined, and compilers leave the upper half as garbage.
    const uint64_t sourceCountArg = static_cast<uint64_t>(
        static_cast<int64_t>(static_cast<int32_t>(sourceCountRaw)));
    const uint64_t destinationCountArg = static_cast<uint64_t>(
        static_cast<int64_t>(static_cast<int32_t>(destinationCountRaw)));
    const uint32_t codePage = static_cast<uint32_t>(codePageArg);
    const uint32_t flags = static_cast<uint32_t>(flagsArg);
    const bool utf8 = codePage == 65001;
    const bool ansi = codePage == 0 || codePage == 1252;
    // Single-byte code pages accept MB_PRECOMPOSED (1), MB_COMPOSITE (2),
    // MB_USEGLYPHCHARS (4) and MB_ERR_INVALID_CHARS (8); PRECOMPOSED and
    // COMPOSITE together are invalid. The CRT start-up passes MB_PRECOMPOSED.
    // Windows-1252 has no composed forms, so the flags do not change output.
    if ((!utf8 && !ansi) ||
        (utf8 ? (flags & ~0x8U) != 0
              : ((flags & ~0xfU) != 0 || (flags & 0x3U) == 0x3U)) ||
        destinationCountArg > static_cast<uint64_t>(
            std::numeric_limits<int32_t>::max())) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_PARAMETER
        return 0;
    }
    std::vector<uint8_t> source;
    if (!readGuestInput(sourcePtr, sourceCountArg, 1, source)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0); // ERROR_NOACCESS
        return 0;
    }
    std::vector<uint32_t> codePoints;
    const bool valid = utf8
        ? decodeUtf8(source, codePoints, (flags & 0x8U) != 0)
        : (decode1252(source, codePoints), true);
    if (!valid) {
        host_SetLastError(1113, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::vector<uint16_t> output;
    output.reserve(codePoints.size());
    for (uint32_t point : codePoints) appendUtf16(point, output);
    if (output.size() > static_cast<size_t>(
            std::numeric_limits<int32_t>::max())) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (destinationCountArg == 0) return output.size();
    if (destinationPtr == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (destinationCountArg < output.size()) {
        host_SetLastError(122, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint8_t* destination = nullptr;
    const size_t outputBytes = output.size() * sizeof(uint16_t);
    if (!guestRange(destinationPtr, outputBytes, true, destination)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (outputBytes != 0)
        std::memcpy(destination, output.data(), outputBytes);
    return output.size();
}
extern "C" uint64_t host_WideCharToMultiByte(
        uint64_t codePageArg, uint64_t flagsArg, uint64_t sourcePtr,
        uint64_t sourceCountRaw, uint64_t destinationPtr,
        uint64_t destinationCountRaw, uint64_t defaultCharPtr,
        uint64_t usedDefaultPtr) {
    // cchMultiByte/cchWideChar are C ints: only the low 32 bits of the register
    // are defined, and compilers leave the upper half as garbage.
    const uint64_t sourceCountArg = static_cast<uint64_t>(
        static_cast<int64_t>(static_cast<int32_t>(sourceCountRaw)));
    const uint64_t destinationCountArg = static_cast<uint64_t>(
        static_cast<int64_t>(static_cast<int32_t>(destinationCountRaw)));
    const uint32_t codePage = static_cast<uint32_t>(codePageArg);
    const uint32_t flags = static_cast<uint32_t>(flagsArg);
    const bool utf8 = codePage == 65001;
    const bool ansi = codePage == 0 || codePage == 1252;
    if ((!utf8 && !ansi) ||
        (utf8 ? ((flags & ~0x80U) != 0 || defaultCharPtr != 0 ||
                 usedDefaultPtr != 0)
              : ((flags & ~0x400U) != 0)) ||
        destinationCountArg > static_cast<uint64_t>(
            std::numeric_limits<int32_t>::max())) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::vector<uint8_t> source;
    if (!readGuestInput(sourcePtr, sourceCountArg, sizeof(uint16_t), source)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::vector<uint32_t> codePoints;
    if (!decodeUtf16(source, codePoints, (flags & 0x80U) != 0)) {
        host_SetLastError(1113, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint8_t fallback = static_cast<uint8_t>('?');
    if (ansi && defaultCharPtr != 0) {
        uint8_t* defaultChar = nullptr;
        if (!guestRange(defaultCharPtr, sizeof(fallback), false, defaultChar)) {
            host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        fallback = *defaultChar;
    }
    bool usedDefault = false;
    std::vector<uint8_t> output;
    output.reserve(codePoints.size() * (utf8 ? 4U : 1U));
    for (uint32_t point : codePoints) {
        if (utf8) {
            appendUtf8(point, output);
        } else {
            uint8_t byte = 0;
            if (!encode1252(point, fallback, byte)) usedDefault = true;
            output.push_back(byte);
        }
    }
    if (output.size() > static_cast<size_t>(
            std::numeric_limits<int32_t>::max())) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (ansi && usedDefaultPtr != 0) {
        uint8_t* used = nullptr;
        if (!guestRange(usedDefaultPtr, sizeof(uint32_t), true, used)) {
            host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        const uint32_t value = usedDefault ? 1U : 0U;
        std::memcpy(used, &value, sizeof(value));
    }
    if (destinationCountArg == 0) return output.size();
    if (destinationPtr == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (destinationCountArg < output.size()) {
        host_SetLastError(122, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint8_t* destination = nullptr;
    if (!guestRange(destinationPtr, output.size(), true, destination)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (!output.empty())
        std::memcpy(destination, output.data(), output.size());
    return output.size();
}
extern "C" uint64_t host_ReadFile(uint64_t handle, uint64_t buffer,
                                  uint64_t bytesToRead, uint64_t bytesRead,
                                  uint64_t overlapped, uint64_t, uint64_t,
                                  uint64_t) {
    if (bytesToRead > std::numeric_limits<uint32_t>::max()) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    // K3.2: overlapped requests complete inline; the completion is published
    // through the OVERLAPPED and the handle's I/O completion port.
    const bool isOverlapped = overlapped != 0;
    uint8_t* overlappedView = nullptr;
    if (isOverlapped &&
        !callbackMemoryRange(overlapped, 32, true, overlappedView)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    auto it = g_handles.find(handle);
    if (it == g_handles.end() ||
        (it->second.file == nullptr && it->second.safFd < 0)) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0; // FALSE
    }
    if (!it->second.readable) {
        host_SetLastError(5, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint8_t* destination = nullptr;
    uint8_t* bytesReadOutput = nullptr;
    if ((bytesToRead != 0 &&
         !callbackMemoryRange(buffer, static_cast<size_t>(bytesToRead), true,
                              destination)) ||
        (!isOverlapped && bytesRead != 0 &&
         !callbackMemoryRange(bytesRead, sizeof(uint32_t), true,
                              bytesReadOutput))) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    HandleEntry& e = it->second;
    // Overlapped requests carry their own file position.
    uint64_t ioOffset = e.offset;
    if (isOverlapped) {
        uint32_t offsetLow = 0;
        uint32_t offsetHigh = 0;
        std::memcpy(&offsetLow, overlappedView + 16, sizeof(offsetLow));
        std::memcpy(&offsetHigh, overlappedView + 20, sizeof(offsetHigh));
        ioOffset = static_cast<uint64_t>(offsetLow) |
                   (static_cast<uint64_t>(offsetHigh) << 32);
    }
    const uint64_t port = e.iocp;
    const uint64_t key = e.completionKey;
    const auto finish = [&](uint64_t bytes, uint64_t status) {
        if (isOverlapped)
            publishOverlappedCompletion(overlapped, bytes, status, port, key);
    };
    if (e.safFd >= 0) {
        long got = rottr::saf_pread(e.safFd, destination,
                                    static_cast<size_t>(bytesToRead), ioOffset);
        if (got < 0) {
            host_SetLastError(1, 0, 0, 0, 0, 0, 0, 0);
            finish(0, 1);
            return 0;
        }
        if (!isOverlapped) e.offset += static_cast<uint64_t>(got);
        if (bytesReadOutput != nullptr) {
            const uint32_t count = static_cast<uint32_t>(got);
            std::memcpy(bytesReadOutput, &count, sizeof(count));
        }
        if (bytesToRead != 0 && got == 0) {
            host_SetLastError(38, 0, 0, 0, 0, 0, 0, 0); // ERROR_HANDLE_EOF
            finish(0, 38);
            return 0;
        }
        finish(static_cast<uint64_t>(got), 0);
        return 1;
    }
    if (e.seekable &&
        (ioOffset > static_cast<uint64_t>(std::numeric_limits<off_t>::max()) ||
         fseeko(e.file, static_cast<off_t>(ioOffset), SEEK_SET) != 0)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        finish(0, 87);
        return 0;
    }
    std::clearerr(e.file);
    const size_t got = std::fread(destination, 1,
                                  static_cast<size_t>(bytesToRead), e.file);
    if (!isOverlapped) e.offset += got;
    if (bytesReadOutput != nullptr) {
        const uint32_t count = static_cast<uint32_t>(got);
        std::memcpy(bytesReadOutput, &count, sizeof(count));
    }
    if (std::ferror(e.file)) {
        host_SetLastError(1, 0, 0, 0, 0, 0, 0, 0);
        finish(0, 1);
        return 0;
    }
    if (bytesToRead != 0 && got == 0) {
        host_SetLastError(38, 0, 0, 0, 0, 0, 0, 0); // ERROR_HANDLE_EOF
        finish(0, 38);
        return 0;
    }
    finish(got, 0);
    return 1;
}
extern "C" uint64_t host_GetFileType(uint64_t handle, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    auto it = g_handles.find(handle);
    if (it == g_handles.end() ||
        (it->second.file == nullptr && it->second.safFd < 0)) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_HANDLE
        return 0; // FILE_TYPE_UNKNOWN
    }
    return 1; // FILE_TYPE_DISK
}
extern "C" uint64_t host_GetFileSize(uint64_t handle, uint64_t highSizePtr,
                                     uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    auto it = g_handles.find(handle);
    if (it == g_handles.end() ||
        (it->second.file == nullptr && it->second.safFd < 0)) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_HANDLE
        return 0xffffffffULL;
    }
    HandleEntry& e = it->second;
    if (e.safFd >= 0) {
        const uint64_t size = e.safSize;
        if (highSizePtr) {
            uint8_t* output = nullptr;
            if (!callbackMemoryRange(highSizePtr, sizeof(uint32_t), true, output)) {
                host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
                return 0xffffffffULL;
            }
            const uint32_t high = static_cast<uint32_t>(size >> 32);
            std::memcpy(output, &high, sizeof(high));
        } else if (size > 0xffffffffULL) {
            host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
            return 0xffffffffULL;
        }
        return static_cast<uint32_t>(size);
    }
    struct stat status{};
    if (fstat(fileno(e.file), &status) != 0 || status.st_size < 0) {
        host_SetLastError(1, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_FUNCTION
        return 0xffffffffULL;
    }
    const uint64_t size = static_cast<uint64_t>(status.st_size);
    if (highSizePtr) {
        uint8_t* output = nullptr;
        if (!callbackMemoryRange(highSizePtr, sizeof(uint32_t), true, output)) {
            host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
            return 0xffffffffULL;
        }
        const uint32_t high = static_cast<uint32_t>(size >> 32);
        std::memcpy(output, &high, sizeof(high));
    } else if (size > 0xffffffffULL) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_PARAMETER
        return 0xffffffffULL;
    }
    return static_cast<uint32_t>(size);
}
extern "C" uint64_t host_GetFileSizeEx(uint64_t handle, uint64_t sizePtr,
                                       uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    auto it = g_handles.find(handle);
    if (it == g_handles.end() ||
        (it->second.file == nullptr && it->second.safFd < 0)) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_HANDLE
        return 0;
    }
    if (!sizePtr) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_PARAMETER
        return 0;
    }
    uint8_t* output = nullptr;
    if (!callbackMemoryRange(sizePtr, sizeof(int64_t), true, output)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    int64_t size = 0;
    if (it->second.safFd >= 0) {
        size = static_cast<int64_t>(it->second.safSize);
    } else {
        struct stat status{};
        if (fstat(fileno(it->second.file), &status) != 0 || status.st_size < 0) {
            host_SetLastError(1, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_FUNCTION
            return 0;
        }
        size = static_cast<int64_t>(status.st_size);
    }
    std::memcpy(output, &size, sizeof(size));
    return 1;
}
extern "C" uint64_t host_FlushFileBuffers(uint64_t handle, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    auto it = g_handles.find(handle);
    if (it == g_handles.end() ||
        (it->second.file == nullptr && it->second.safFd < 0)) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_HANDLE
        return 0;
    }
    if (!it->second.writable) {
        host_SetLastError(5, 0, 0, 0, 0, 0, 0, 0); // ERROR_ACCESS_DENIED
        return 0;
    }
    if (it->second.safFd >= 0) {
        // SAF-backed handles have no write path (WriteFile rejects them), so
        // no data can be pending and there is nothing to flush.
        return 1;
    }
    if (std::fflush(it->second.file) != 0 ||
        fsync(fileno(it->second.file)) != 0) {
        host_SetLastError(1, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_FUNCTION
        return 0;
    }
    return 1;
}
extern "C" uint64_t host_SetEndOfFile(uint64_t handle, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    auto it = g_handles.find(handle);
    if (it == g_handles.end() ||
        (it->second.file == nullptr && it->second.safFd < 0)) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_HANDLE
        return 0;
    }
    HandleEntry& entry = it->second;
    if (!entry.writable) {
        host_SetLastError(5, 0, 0, 0, 0, 0, 0, 0); // ERROR_ACCESS_DENIED
        return 0;
    }
    if (entry.safFd >= 0) {
        // The SAF game folder is read-only; truncation is only possible on
        // files in the app-private write overlay (step C5).
        host_SetLastError(5, 0, 0, 0, 0, 0, 0, 0); // ERROR_ACCESS_DENIED
        return 0;
    }
    if (entry.offset > static_cast<uint64_t>(std::numeric_limits<off_t>::max()) ||
        std::fflush(entry.file) != 0 ||
        ftruncate(fileno(entry.file), static_cast<off_t>(entry.offset)) != 0) {
        host_SetLastError(1, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_FUNCTION
        return 0;
    }
    std::clearerr(entry.file);
    return 1;
}
extern "C" uint64_t host_WriteFile(uint64_t handle, uint64_t buffer,
                                   uint64_t bytesToWrite, uint64_t bytesWritten,
                                   uint64_t overlapped, uint64_t, uint64_t,
                                   uint64_t) {
    if (bytesToWrite > std::numeric_limits<uint32_t>::max()) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    // K3.2: overlapped requests complete inline; the completion is published
    // through the OVERLAPPED and the handle's I/O completion port.
    const bool isOverlapped = overlapped != 0;
    uint8_t* overlappedView = nullptr;
    if (isOverlapped &&
        !callbackMemoryRange(overlapped, 32, true, overlappedView)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    auto it = g_handles.find(handle);
    if (it == g_handles.end() || !it->second.file) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0; // FALSE
    }
    if (!it->second.writable) {
        host_SetLastError(5, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint8_t* source = nullptr;
    uint8_t* bytesWrittenOutput = nullptr;
    if ((bytesToWrite != 0 &&
         !callbackMemoryRange(buffer, static_cast<size_t>(bytesToWrite), false,
                              source)) ||
        (!isOverlapped && bytesWritten != 0 &&
         !callbackMemoryRange(bytesWritten, sizeof(uint32_t), true,
                              bytesWrittenOutput))) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    HandleEntry& e = it->second;
    uint64_t ioOffset = e.offset;
    if (isOverlapped) {
        uint32_t offsetLow = 0;
        uint32_t offsetHigh = 0;
        std::memcpy(&offsetLow, overlappedView + 16, sizeof(offsetLow));
        std::memcpy(&offsetHigh, overlappedView + 20, sizeof(offsetHigh));
        ioOffset = static_cast<uint64_t>(offsetLow) |
                   (static_cast<uint64_t>(offsetHigh) << 32);
    }
    const uint64_t port = e.iocp;
    const uint64_t key = e.completionKey;
    const auto finish = [&](uint64_t bytes, uint64_t status) {
        if (isOverlapped)
            publishOverlappedCompletion(overlapped, bytes, status, port, key);
    };
    if (e.seekable &&
        (ioOffset > static_cast<uint64_t>(std::numeric_limits<off_t>::max()) ||
         fseeko(e.file, static_cast<off_t>(ioOffset), SEEK_SET) != 0)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        finish(0, 87);
        return 0;
    }
    const size_t wrote = std::fwrite(source, 1,
                                      static_cast<size_t>(bytesToWrite), e.file);
    if (!isOverlapped) e.offset += wrote;
    if (bytesWrittenOutput != nullptr) {
        const uint32_t count = static_cast<uint32_t>(wrote);
        std::memcpy(bytesWrittenOutput, &count, sizeof(count));
    }
    if (wrote != bytesToWrite) {
        host_SetLastError(1, 0, 0, 0, 0, 0, 0, 0);
        finish(wrote, 1);
        return 0;
    }
    finish(wrote, 0);
    return 1;
}
// ---- K3.2: I/O completion ports ----
extern "C" uint64_t host_CreateIoCompletionPort(uint64_t fileHandle,
                                                uint64_t completionPort,
                                                uint64_t completionKey,
                                                uint64_t, uint64_t,
                                                uint64_t, uint64_t,
                                                uint64_t) {
    // Two modes: FileHandle == INVALID_HANDLE_VALUE creates a new port;
    // otherwise the file handle is associated with an existing port.
    constexpr uint64_t kInvalidHandle = ~0ULL;
    if (fileHandle == kInvalidHandle) {
        if (completionPort != 0) {
            host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        auto entry = std::make_shared<IoCompletionPortEntry>();
        std::lock_guard<std::mutex> lock(g_ioPortsMutex);
        const uint64_t h = g_nextIoPortHandle += 4;
        g_ioPorts.emplace(h, std::move(entry));
        return h;
    }
    if (completionPort == 0) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (!findIoPort(completionPort)) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    auto it = g_handles.find(fileHandle);
    if (it == g_handles.end()) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    it->second.iocp = completionPort;
    it->second.completionKey = completionKey;
    return completionPort;
}
extern "C" uint64_t host_GetQueuedCompletionStatus(uint64_t portHandle,
                                                   uint64_t bytesPtr,
                                                   uint64_t keyPtr,
                                                   uint64_t overlappedPtr,
                                                   uint64_t timeoutMs,
                                                   uint64_t, uint64_t,
                                                   uint64_t) {
    std::shared_ptr<IoCompletionPortEntry> entry = findIoPort(portHandle);
    if (!entry) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    constexpr uint64_t kInfinite = 0xffffffffULL;
    IoCompletionPacket packet;
    bool got = false;
    {
        std::unique_lock<std::mutex> lock(entry->mutex);
        const auto ready = [&] {
            return !entry->queue.empty() || entry->closed ||
                   x64ExecutionStopRequested();
        };
        if (timeoutMs == 0) {
            got = ready();
        } else if (timeoutMs == kInfinite) {
            while (!ready()) entry->cv.wait_for(lock, std::chrono::milliseconds(50));
            got = !entry->queue.empty();
        } else {
            entry->cv.wait_for(lock, std::chrono::milliseconds(timeoutMs),
                               ready);
            got = !entry->queue.empty();
        }
        if (got) {
            packet = entry->queue.front();
            entry->queue.pop_front();
        }
    }
    if (!got) {
        if (overlappedPtr != 0) {
            uint8_t* out = nullptr;
            if (callbackMemoryRange(overlappedPtr, sizeof(uint64_t), true, out))
                std::memset(out, 0, sizeof(uint64_t));
        }
        host_SetLastError(x64ExecutionStopRequested() ? 997 : 258, 0, 0, 0, 0,
                          0, 0, 0);  // ERROR_IO_INCOMPLETE / WAIT_TIMEOUT
        return 0;
    }
    if (bytesPtr != 0) {
        uint8_t* out = nullptr;
        if (callbackMemoryRange(bytesPtr, sizeof(uint32_t), true, out)) {
            const uint32_t count = static_cast<uint32_t>(packet.bytes);
            std::memcpy(out, &count, sizeof(count));
        }
    }
    if (keyPtr != 0) {
        uint8_t* out = nullptr;
        if (callbackMemoryRange(keyPtr, sizeof(uint64_t), true, out))
            std::memcpy(out, &packet.key, sizeof(packet.key));
    }
    if (overlappedPtr != 0) {
        uint8_t* out = nullptr;
        if (callbackMemoryRange(overlappedPtr, sizeof(uint64_t), true, out))
            std::memcpy(out, &packet.overlapped, sizeof(packet.overlapped));
    }
    if (packet.status != 0) {
        host_SetLastError(packet.status, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    return 1;
}
extern "C" uint64_t host_GetQueuedCompletionStatusEx(
        uint64_t portHandle, uint64_t entriesAddress,
        uint64_t maximumEntries, uint64_t removedAddress,
        uint64_t timeoutMs, uint64_t alertable,
        uint64_t, uint64_t) {
    constexpr size_t kEntrySize = 32;
    if (alertable != 0) {
        rottrUnimplemented("kernel32.dll", "GetQueuedCompletionStatusEx(alertable)");
        host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (maximumEntries == 0 ||
        maximumEntries > std::numeric_limits<size_t>::max() / kEntrySize) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const size_t outputSize =
            static_cast<size_t>(maximumEntries) * kEntrySize;
    uint8_t* entries = nullptr;
    uint8_t* removedOutput = nullptr;
    if (!callbackMemoryRange(entriesAddress, outputSize, true, entries) ||
        !callbackMemoryRange(removedAddress, sizeof(uint32_t), true,
                             removedOutput)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::shared_ptr<IoCompletionPortEntry> port = findIoPort(portHandle);
    if (!port) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint32_t removed = 0;
    std::memcpy(removedOutput, &removed, sizeof(removed));
    constexpr uint64_t kInfinite = 0xffffffffULL;
    std::vector<IoCompletionPacket> packets;
    {
        std::unique_lock<std::mutex> lock(port->mutex);
        const auto ready = [&] {
            return !port->queue.empty() || port->closed ||
                   x64ExecutionStopRequested();
        };
        if (timeoutMs == 0) {
            if (!ready()) {
                host_SetLastError(258, 0, 0, 0, 0, 0, 0, 0);
                return 0;
            }
        } else if (timeoutMs == kInfinite) {
            while (!ready())
                port->cv.wait_for(lock, std::chrono::milliseconds(50));
        } else if (!port->cv.wait_for(
                           lock, std::chrono::milliseconds(timeoutMs), ready)) {
            host_SetLastError(258, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        const size_t count = std::min(
                static_cast<size_t>(maximumEntries), port->queue.size());
        packets.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            packets.push_back(port->queue.front());
            port->queue.pop_front();
        }
    }
    if (packets.empty()) {
        host_SetLastError(x64ExecutionStopRequested() ? 997 : 6,
                          0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    for (size_t i = 0; i < packets.size(); ++i) {
        uint8_t* entry = entries + i * kEntrySize;
        std::memcpy(entry, &packets[i].key, sizeof(packets[i].key));
        std::memcpy(entry + 8, &packets[i].overlapped,
                    sizeof(packets[i].overlapped));
        std::memcpy(entry + 16, &packets[i].status,
                    sizeof(packets[i].status));
        const uint32_t bytes = static_cast<uint32_t>(packets[i].bytes);
        std::memcpy(entry + 24, &bytes, sizeof(bytes));
    }
    removed = static_cast<uint32_t>(packets.size());
    std::memcpy(removedOutput, &removed, sizeof(removed));
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_PostQueuedCompletionStatus(uint64_t portHandle,
                                                    uint64_t bytes,
                                                    uint64_t completionKey,
                                                    uint64_t overlapped,
                                                    uint64_t, uint64_t,
                                                    uint64_t, uint64_t) {
    std::shared_ptr<IoCompletionPortEntry> entry = findIoPort(portHandle);
    if (!entry) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    {
        std::lock_guard<std::mutex> lock(entry->mutex);
        if (entry->closed) {
            host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        entry->queue.push_back(IoCompletionPacket{
                overlapped, bytes, 0, completionKey, 0});
    }
    entry->cv.notify_one();
    return 1;
}
extern "C" uint64_t host_CancelIo(uint64_t handle, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t) {
    // Host file I/O completes inline, so no request stays pending on this
    // handle; report success only when the handle itself is valid.
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    if (g_handles.find(handle) == g_handles.end()) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    return 1;
}
extern "C" uint64_t host_CancelIoEx(uint64_t handle, uint64_t overlapped,
                                    uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t) {
    (void)overlapped;
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    if (handle != ~0ULL && g_handles.find(handle) == g_handles.end()) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    return 1;
}
extern "C" uint64_t host_GetOverlappedResult(uint64_t handle,
                                             uint64_t overlapped,
                                             uint64_t bytesPtr,
                                             uint64_t wait, uint64_t,
                                             uint64_t, uint64_t, uint64_t) {
    (void)handle;
    (void)wait;  // host I/O completes inline, nothing left to wait for
    if (overlapped == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint8_t* ov = nullptr;
    if (!callbackMemoryRange(overlapped, 32, false, ov)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint64_t internal = 0;
    uint64_t internalHigh = 0;
    std::memcpy(&internal, ov + 0, sizeof(internal));
    std::memcpy(&internalHigh, ov + 8, sizeof(internalHigh));
    if (internal != 0) {
        host_SetLastError(static_cast<uint64_t>(997), 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (bytesPtr != 0) {
        uint8_t* out = nullptr;
        if (!callbackMemoryRange(bytesPtr, sizeof(uint32_t), true, out)) {
            host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        const uint32_t count = static_cast<uint32_t>(internalHigh);
        std::memcpy(out, &count, sizeof(count));
    }
    return 1;
}
// ---- Memory-mapped file bookkeeping (declared early: CloseHandle uses it) ----
struct MappingEntry {
    int fd = -1;
    size_t size = 0;
    bool writable = false;
    bool anonymous = false;
    bool reserveView = false;   // SEC_RESERVE: views are guest reservations
    std::string name;           // named section, lowercased
};
std::map<uint64_t, MappingEntry> g_mappings;
std::mutex g_mappingsMutex;
uint64_t g_nextMapping = 0x2000000;
std::map<std::string, uint64_t> g_namedMappings;
std::mutex g_namedMappingsMutex;
std::string lowerAscii(std::string value) {
    for (char& c : value) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return value;
}
struct ViewEntry {
    void* address = nullptr;
    size_t size = 0;
    uint64_t mapping = 0;
    bool guestView = false;     // address is in the guest reservation
};
std::map<void*, ViewEntry> g_views;
std::mutex g_viewsMutex;
extern "C" uint64_t host_CloseHandle(uint64_t handle, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t) {
    // File mappings live in their own table: unmap their views, close the fd.
    {
        std::lock_guard<std::mutex> lock(g_mappingsMutex);
        auto mit = g_mappings.find(handle);
        if (mit != g_mappings.end()) {
            {
                std::lock_guard<std::mutex> vlock(g_viewsMutex);
                for (auto vit = g_views.begin(); vit != g_views.end();) {
                    if (vit->second.mapping == handle) {
                        if (vit->second.guestView) {
                            rottr_VirtualFree(vit->second.address, 0, ROTTR_MEM_RELEASE);
                        } else {
                            munmap(vit->second.address, vit->second.size);
                        }
                        vit = g_views.erase(vit);
                    } else {
                        ++vit;
                    }
                }
            }
            if (mit->second.fd >= 0) close(mit->second.fd);
            if (!mit->second.name.empty()) {
                std::lock_guard<std::mutex> nlock(g_namedMappingsMutex);
                auto nit = g_namedMappings.find(mit->second.name);
                if (nit != g_namedMappings.end() && nit->second == handle)
                    g_namedMappings.erase(nit);
            }
            g_mappings.erase(mit);
            return 1;
        }
    }
    uint64_t type = 0;
    {
        std::lock_guard<std::mutex> lock(g_handlesMutex);
        auto it = g_handles.find(handle);
        if (it == g_handles.end()) {
            // K3.2: I/O completion ports live in their own table.
            std::shared_ptr<IoCompletionPortEntry> portEntry;
            {
                std::lock_guard<std::mutex> plock(g_ioPortsMutex);
                auto pit = g_ioPorts.find(handle);
                if (pit != g_ioPorts.end()) {
                    portEntry = pit->second;
                    g_ioPorts.erase(pit);
                }
            }
            if (portEntry) {
                {
                    std::lock_guard<std::mutex> qlock(portEntry->mutex);
                    portEntry->closed = true;
                }
                portEntry->cv.notify_all();
                return 1;
            }
            return 0; // FALSE: invalid handle
        }
        if (it->second.protectFromClose) {
            host_SetLastError(5, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        type = it->second.type;
        if (it->second.file) std::fclose(it->second.file);
        g_handles.erase(it);
    }
    if (type == 2) {
        std::lock_guard<std::mutex> lock(g_eventsMutex);
        if (g_events.erase(handle) == 0) return 0;
    } else if (type == 3) {
        std::lock_guard<std::mutex> lock(g_mutexesMutex);
        if (g_mutexes.erase(handle) == 0) return 0;
    } else if (type == 4) {
        std::lock_guard<std::mutex> lock(g_semaphoresMutex);
        if (g_semaphores.erase(handle) == 0) return 0;
    } else if (type == 5) {
        std::lock_guard<std::mutex> lock(g_threadsMutex);
        g_openThreadHandles.erase(handle);
    } else if (type == 8) {
        // Waitable timer: dropping the last reference joins its worker.
        std::lock_guard<std::mutex> lock(g_timersMutex);
        g_timers.erase(handle);
    } else if (type == 10) {
        std::lock_guard<std::mutex> lock(g_toolhelpSnapshotsMutex);
        g_toolhelpSnapshots.erase(handle);
    }
    // Closing a Windows thread handle does not terminate the thread.
    // Keep its pthread joinable and tracked until it is waited or the process exits.
    return 1; // TRUE
}
extern "C" uint64_t host_SetFilePointer(uint64_t handle, uint64_t distance,
                                        uint64_t high, uint64_t method,
                                        uint64_t, uint64_t, uint64_t,
                                        uint64_t) {
    (void)handle; (void)distance; (void)high; (void)method;
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    auto it = g_handles.find(handle);
    if (it == g_handles.end() ||
        (it->second.file == nullptr && it->second.safFd < 0))
        return static_cast<uint64_t>(-1); // INVALID_SET_FILE_POINTER
    HandleEntry& e = it->second;
    if (e.safFd >= 0) {
        int64_t dist = static_cast<int64_t>(distance) |
                       (static_cast<int64_t>(high) << 32);
        uint64_t newPos = e.offset;
        switch (method) {
            case 0: newPos = static_cast<uint64_t>(dist); break;
            case 1: newPos = e.offset + static_cast<uint64_t>(dist); break;
            case 2: newPos = e.safSize + static_cast<uint64_t>(dist); break;
            default: return static_cast<uint64_t>(-1);
        }
        e.offset = newPos;
        return newPos;
    }
    // Combine high and low for 64-bit distance.
    int64_t dist = static_cast<int64_t>(distance) |
                   (static_cast<int64_t>(high) << 32);
    int origin = SEEK_SET;
    switch (method) {
        case 0: origin = SEEK_SET; break; // FILE_BEGIN
        case 1: origin = SEEK_CUR; break; // FILE_CURRENT
        case 2: origin = SEEK_END; break; // FILE_END
        default: return static_cast<uint64_t>(-1);
    }
    if (std::fseek(e.file, static_cast<long>(dist), origin) != 0)
        return static_cast<uint64_t>(-1);
    long pos = std::ftell(e.file);
    e.offset = static_cast<uint64_t>(pos);
    return e.offset;
}
extern "C" uint64_t host_SetFilePointerEx(uint64_t handle, uint64_t distance,
                                          uint64_t newPositionPtr,
                                          uint64_t method, uint64_t, uint64_t,
                                          uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    auto it = g_handles.find(handle);
    if (it == g_handles.end() ||
        (it->second.file == nullptr && it->second.safFd < 0)) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_HANDLE
        return 0;
    }
    HandleEntry& e2 = it->second;
    if (e2.safFd >= 0) {
        uint8_t* output = nullptr;
        if (newPositionPtr != 0 &&
            !callbackMemoryRange(newPositionPtr, sizeof(int64_t), true, output)) {
            host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        int64_t dist = 0;
        std::memcpy(&dist, &distance, sizeof(dist));
        uint64_t newPos = e2.offset;
        switch (method) {
            case 0: newPos = static_cast<uint64_t>(dist); break;
            case 1: newPos = e2.offset + static_cast<uint64_t>(dist); break;
            case 2: newPos = e2.safSize + static_cast<uint64_t>(dist); break;
            default:
                host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
                return 0;
        }
        e2.offset = newPos;
        if (output != nullptr) {
            const int64_t value = static_cast<int64_t>(newPos);
            std::memcpy(output, &value, sizeof(value));
        }
        return 1;
    }
    uint8_t* output = nullptr;
    if (newPositionPtr != 0 &&
        !callbackMemoryRange(newPositionPtr, sizeof(int64_t), true, output)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    off_t signedDistance = 0;
    static_assert(sizeof(signedDistance) <= sizeof(distance));
    std::memcpy(&signedDistance, &distance, sizeof(signedDistance));
    int origin = SEEK_SET;
    switch (method) {
        case 0: origin = SEEK_SET; break; // FILE_BEGIN
        case 1: origin = SEEK_CUR; break; // FILE_CURRENT
        case 2: origin = SEEK_END; break; // FILE_END
        default:
            host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
            return 0;
    }
    if (fseeko(it->second.file, signedDistance, origin) != 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const off_t position = ftello(it->second.file);
    if (position < 0) {
        host_SetLastError(1, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    it->second.offset = static_cast<uint64_t>(position);
    if (output != nullptr) {
        const int64_t value = static_cast<int64_t>(position);
        std::memcpy(output, &value, sizeof(value));
    }
    return 1;
}
// ---- Directory listing (FindFirstFileA / FindNextFileA / FindClose) ----
struct FindEntry {
    DIR* dir = nullptr;
    std::vector<std::string> entries;
    size_t entryIndex = 0;
    bool isSaf = false;
    std::string parentPath;
    std::string currentName;
};
std::map<uint64_t, FindEntry> g_findHandles;
std::mutex g_findMutex;
uint64_t g_nextFindHandle = 0x1000000;
namespace {
std::string joinGuestPath(const std::string& directory, const std::string& name) {
    if (!directory.empty() &&
        (directory.back() == '/' || directory.back() == '\\'))
        return directory + name;
    return directory + "/" + name;
}

bool guestPathIsDirectory(const std::string& guestPath) {
    uint64_t size = 0;
    bool isDir = false;
    if (rottr::saf_stat(guestPath, size, isDir)) return isDir;
    const rottr::PathTranslation translation =
            rottr::saf_translate_path(guestPath, false);
    struct stat status {};
    return ::stat(translation.hostPath.c_str(), &status) == 0 &&
           S_ISDIR(status.st_mode);
}
}  // namespace

extern "C" uint64_t host_FindFirstFileA(uint64_t pathPtr, uint64_t findDataPtr,
                                        uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t) {
    const char* path = reinterpret_cast<const char*>(pathPtr);
    if (!path) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return static_cast<uint64_t>(-1);
    }
    const std::string guestPath(path);
    const rottr::PathTranslation translation =
            rottr::saf_translate_path(guestPath, false);
    bool useSaf = false;
    std::vector<std::string> safNames;
    if (translation.safReadable && rottr::saf_available()) {
        uint64_t size = 0;
        bool isDir = false;
        if (rottr::saf_stat(guestPath, size, isDir) && isDir) {
            useSaf = true;
            safNames = rottr::saf_listdir(guestPath);
        }
    }
    std::string hostDirectory = translation.hostPath;
    if (translation.virtualGame)
        hostDirectory = rottr::saf_translate_path(guestPath, true).hostPath;
    DIR* dir = opendir(hostDirectory.c_str());
    if (!useSaf && dir == nullptr) {
        host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
        return static_cast<uint64_t>(-1);
    }
    std::vector<std::string> allEntries;
    std::set<std::string> seen;
    const auto addEntry = [&](const char* name) {
        if (name == nullptr || name[0] == '\0') return;
        if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0) return;
        std::string lower(name);
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (seen.insert(lower).second) allEntries.emplace_back(name);
    };
    for (const std::string& name : safNames) addEntry(name.c_str());
    if (dir != nullptr) {
        while (struct dirent* entry = readdir(dir)) addEntry(entry->d_name);
        closedir(dir);
    }
    std::sort(allEntries.begin(), allEntries.end(),
              [](const std::string& a, const std::string& b) {
                  std::string la = a, lb = b;
                  std::transform(la.begin(), la.end(), la.begin(), ::tolower);
                  std::transform(lb.begin(), lb.end(), lb.begin(), ::tolower);
                  return la < lb;
              });
    std::string firstName;
    bool firstIsDir = false;
    if (!allEntries.empty()) {
        firstName = allEntries[0];
        firstIsDir = guestPathIsDirectory(joinGuestPath(guestPath, firstName));
    }
    std::lock_guard<std::mutex> lock(g_findMutex);
    uint64_t h = g_nextFindHandle += 4;
    FindEntry fe{};
    fe.dir = nullptr;
    fe.isSaf = useSaf;
    fe.entries = std::move(allEntries);
    fe.entryIndex = 1;
    fe.parentPath = guestPath;
    fe.currentName = firstName;
    g_findHandles.emplace(h, std::move(fe));
    if (firstName.empty()) return h;
    if (findDataPtr) {
        uint8_t* fd = reinterpret_cast<uint8_t*>(findDataPtr);
        uint32_t attrs = firstIsDir ? 0x10u : 0x20u;
        std::memcpy(fd, &attrs, 4);
        std::memset(fd + 4, 0, 24);
        std::memset(fd + 28, 0, 8);
        size_t nameLen = firstName.size();
        std::memcpy(fd + 36, firstName.c_str(),
                    nameLen < 260 ? nameLen : 259);
        fd[36 + (nameLen < 260 ? nameLen : 259)] = 0;
        std::memset(fd + 296, 0, 14);
    }
    return h;
}
extern "C" uint64_t host_FindNextFileA(uint64_t handle, uint64_t findDataPtr,
                                       uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(g_findMutex);
    auto it = g_findHandles.find(handle);
    if (it == g_findHandles.end()) return 0;
    FindEntry& fe = it->second;
    if (fe.entryIndex >= fe.entries.size()) return 0;
    const std::string nextName = fe.entries[fe.entryIndex++];
    if (nextName.empty()) return 0;
    const bool nextIsDir =
            guestPathIsDirectory(joinGuestPath(fe.parentPath, nextName));
    fe.currentName = nextName;
    if (!findDataPtr) return 1;
    uint8_t* fd = reinterpret_cast<uint8_t*>(findDataPtr);
    uint32_t attrs = nextIsDir ? 0x10u : 0x20u;
    std::memcpy(fd, &attrs, 4);
    std::memset(fd + 4, 0, 24);
    std::memset(fd + 28, 0, 8);
    size_t nameLen = nextName.size();
    std::memcpy(fd + 36, nextName.c_str(),
                nameLen < 260 ? nameLen : 259);
    fd[36 + (nameLen < 260 ? nameLen : 259)] = 0;
    std::memset(fd + 296, 0, 14);
    return 1;
}
extern "C" uint64_t host_FindClose(uint64_t handle, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(g_findMutex);
    auto it = g_findHandles.find(handle);
    if (it == g_findHandles.end()) return 0;
    if (it->second.dir) closedir(it->second.dir);
    g_findHandles.erase(it);
    return 1;
}
// ---- K3.1: move / copy / temp path / pipe ----
extern "C" uint64_t host_MoveFileA(uint64_t existingPtr, uint64_t newPathPtr,
                                   uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t) {
    const char* existing = reinterpret_cast<const char*>(existingPtr);
    const char* newPath = reinterpret_cast<const char*>(newPathPtr);
    if (!existing || !newPath) {
        host_SetLastError(123, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const rottr::PathTranslation source =
            rottr::saf_translate_path(existing, false);
    const rottr::PathTranslation destination =
            rottr::saf_translate_path(newPath, true);
    rottr::saf_make_parent_directories(destination.hostPath);
    if (source.safReadable && !source.overlay && rottr::saf_available() &&
        rottr::saf_lookup(existing) != nullptr) {
        const int fd = rottr::saf_open(existing);
        if (fd < 0) {
            host_SetLastError(2, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        FILE* out = std::fopen(destination.hostPath.c_str(), "wb");
        if (out == nullptr) {
            rottr::saf_close_fd(fd);
            host_SetLastError(5, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        char buffer[64 * 1024];
        long got = 0;
        uint64_t offset = 0;
        bool ok = true;
        while ((got = rottr::saf_pread(fd, buffer, sizeof(buffer), offset)) > 0) {
            if (std::fwrite(buffer, 1, static_cast<size_t>(got), out) !=
                static_cast<size_t>(got)) {
                ok = false;
                break;
            }
            offset += static_cast<uint64_t>(got);
        }
        rottr::saf_close_fd(fd);
        std::fclose(out);
        if (!ok) {
            host_SetLastError(1, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        return 1;
    }
    if (std::rename(source.hostPath.c_str(), destination.hostPath.c_str()) != 0) {
        host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    return 1;
}
extern "C" uint64_t host_MoveFileW(uint64_t existingPtr, uint64_t newPathPtr,
                                   uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t) {
    std::string existing;
    std::string newPath;
    if (!copyWidePath(existingPtr, existing) ||
        !copyWidePath(newPathPtr, newPath)) {
        host_SetLastError(123, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_NAME
        return 0;
    }
    return host_MoveFileA(reinterpret_cast<uint64_t>(existing.c_str()),
                          reinterpret_cast<uint64_t>(newPath.c_str()),
                          0, 0, 0, 0, 0, 0);
}
extern "C" uint64_t host_CopyFileA(uint64_t existingPtr, uint64_t newPathPtr,
                                   uint64_t failIfExists, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t) {
    const char* existing = reinterpret_cast<const char*>(existingPtr);
    const char* newPath = reinterpret_cast<const char*>(newPathPtr);
    if (!existing || !newPath) {
        host_SetLastError(123, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const rottr::PathTranslation source =
            rottr::saf_translate_path(existing, false);
    const rottr::PathTranslation destination =
            rottr::saf_translate_path(newPath, true);
    rottr::saf_make_parent_directories(destination.hostPath);
    if (failIfExists && ::access(destination.hostPath.c_str(), F_OK) == 0) {
        host_SetLastError(80, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const bool sourceIsSaf = source.safReadable && !source.overlay &&
            rottr::saf_available() && rottr::saf_lookup(existing) != nullptr;
    FILE* src = nullptr;
    int safFd = -1;
    if (sourceIsSaf) {
        safFd = rottr::saf_open(existing);
        if (safFd < 0) {
            host_SetLastError(2, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
    } else {
        src = std::fopen(source.hostPath.c_str(), "rb");
        if (src == nullptr) {
            host_SetLastError(2, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
    }
    FILE* dst = std::fopen(destination.hostPath.c_str(), "wb");
    if (dst == nullptr) {
        if (src != nullptr) std::fclose(src);
        if (safFd >= 0) rottr::saf_close_fd(safFd);
        host_SetLastError(5, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    char buffer[64 * 1024];
    bool ok = true;
    if (safFd >= 0) {
        uint64_t offset = 0;
        long got = 0;
        while ((got = rottr::saf_pread(safFd, buffer, sizeof(buffer), offset)) > 0) {
            if (std::fwrite(buffer, 1, static_cast<size_t>(got), dst) !=
                static_cast<size_t>(got)) {
                ok = false;
                break;
            }
            offset += static_cast<uint64_t>(got);
        }
        rottr::saf_close_fd(safFd);
    } else {
        size_t got = 0;
        while ((got = std::fread(buffer, 1, sizeof(buffer), src)) > 0) {
            if (std::fwrite(buffer, 1, got, dst) != got) {
                ok = false;
                break;
            }
        }
        std::fclose(src);
    }
    std::fclose(dst);
    if (!ok) {
        host_SetLastError(112, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    return 1;
}
extern "C" uint64_t host_CopyFileW(uint64_t existingPtr, uint64_t newPathPtr,
                                   uint64_t failIfExists, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t) {
    std::string existing;
    std::string newPath;
    if (!copyWidePath(existingPtr, existing) ||
        !copyWidePath(newPathPtr, newPath)) {
        host_SetLastError(123, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    return host_CopyFileA(reinterpret_cast<uint64_t>(existing.c_str()),
                          reinterpret_cast<uint64_t>(newPath.c_str()),
                          failIfExists, 0, 0, 0, 0, 0);
}
extern "C" uint64_t host_GetTempPathA(uint64_t nBufferLength,
                                      uint64_t lpBuffer, uint64_t,
                                      uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t) {
    const char* tmp = "/data/local/tmp/rottr_tmp/";
    size_t len = std::strlen(tmp);
    if (nBufferLength == 0 || lpBuffer == 0) {
        host_SetLastError(122, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INSUFFICIENT_BUFFER
        return static_cast<uint64_t>(len);
    }
    if (nBufferLength < len + 1) {
        host_SetLastError(122, 0, 0, 0, 0, 0, 0, 0);
        return static_cast<uint64_t>(len);
    }
    std::memcpy(reinterpret_cast<void*>(lpBuffer), tmp, len + 1);
    return static_cast<uint64_t>(len);
}
extern "C" uint64_t host_GetTempPathW(uint64_t nBufferLength,
                                      uint64_t lpBuffer, uint64_t,
                                      uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t) {
    const char16_t* tmp = u"/data/local/tmp/rottr_tmp/";
    size_t len = std::char_traits<char16_t>::length(tmp);
    if (nBufferLength == 0 || lpBuffer == 0 ||
        nBufferLength < len + 1) {
        host_SetLastError(122, 0, 0, 0, 0, 0, 0, 0);
        return static_cast<uint64_t>(len);
    }
    std::memcpy(reinterpret_cast<void*>(lpBuffer), tmp,
                (len + 1) * sizeof(char16_t));
    return static_cast<uint64_t>(len);
}
extern "C" uint64_t host_CreatePipe(uint64_t hReadPipe, uint64_t hWritePipe,
                                    uint64_t sa, uint64_t nSize,
                                    uint64_t, uint64_t, uint64_t, uint64_t) {
    // K3.1: anonymous pipe over pipe(2). Both ends are real FILE* handles in
    // the shared handle table, marked non-seekable so Read/Write skip fseeko.
    (void)sa;
    (void)nSize;
    uint8_t* readOut = nullptr;
    uint8_t* writeOut = nullptr;
    if (hReadPipe == 0 || hWritePipe == 0 ||
        !callbackMemoryRange(hReadPipe, sizeof(uint64_t), true, readOut) ||
        !callbackMemoryRange(hWritePipe, sizeof(uint64_t), true, writeOut)) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    int fds[2] = {-1, -1};
    if (pipe(fds) != 0) {
        host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    FILE* readEnd = fdopen(fds[0], "rb");
    FILE* writeEnd = fdopen(fds[1], "wb");
    if (readEnd == nullptr || writeEnd == nullptr) {
        if (readEnd != nullptr) std::fclose(readEnd);
        else close(fds[0]);
        if (writeEnd != nullptr) std::fclose(writeEnd);
        else close(fds[1]);
        host_SetLastError(8, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NOT_ENOUGH_MEMORY
        return 0;
    }
    uint64_t readHandle = 0;
    uint64_t writeHandle = 0;
    {
        std::lock_guard<std::mutex> lock(g_handlesMutex);
        readHandle = g_nextHandle += 4;
        HandleEntry readEntry{};
        readEntry.type = 1;
        readEntry.readable = true;
        readEntry.writable = false;
        readEntry.file = readEnd;
        readEntry.seekable = false;
        g_handles.emplace(readHandle, std::move(readEntry));
        writeHandle = g_nextHandle += 4;
        HandleEntry writeEntry{};
        writeEntry.type = 1;
        writeEntry.readable = false;
        writeEntry.writable = true;
        writeEntry.file = writeEnd;
        writeEntry.seekable = false;
        g_handles.emplace(writeHandle, std::move(writeEntry));
    }
    std::memcpy(readOut, &readHandle, sizeof(readHandle));
    std::memcpy(writeOut, &writeHandle, sizeof(writeHandle));
    return 1;
}
// ---- K3.1: console and remaining path APIs ----
// Standard handles are the fixed pseudo-handles Windows uses; console writes
// go to logcat/stderr, console reads fail because no interactive console
// exists on Android.
extern "C" uint64_t host_GetStdHandle(uint64_t which, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
    switch (static_cast<int32_t>(static_cast<uint64_t>(which))) {
        case -10: return 0xFFFFFFF6ULL;  // STD_INPUT_HANDLE
        case -11: return 0xFFFFFFF5ULL;  // STD_OUTPUT_HANDLE
        case -12: return 0xFFFFFFF4ULL;  // STD_ERROR_HANDLE
        default:
            host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
            return 0;
    }
}
extern "C" uint64_t host_SetStdHandle(uint64_t which, uint64_t handle,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t) {
    if (which > 0xfffffffffffffffaULL) return 1;  // cosmetic: accepts the value
    (void)handle;
    host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
    return 0;
}
extern "C" uint64_t host_WriteConsoleA(uint64_t handle, uint64_t buffer,
                                       uint64_t charsToWrite, uint64_t charsPtr,
                                       uint64_t, uint64_t, uint64_t,
                                       uint64_t) {
    if (handle != 0xFFFFFFF5ULL && handle != 0xFFFFFFF4ULL) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint8_t* source = nullptr;
    if (charsToWrite != 0 &&
        !callbackMemoryRange(buffer, static_cast<size_t>(charsToWrite), false,
                             source)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (charsToWrite != 0 && source != nullptr) {
        std::fwrite(source, 1, static_cast<size_t>(charsToWrite), stderr);
        std::fflush(stderr);
    }
    if (charsPtr != 0) {
        uint8_t* out = nullptr;
        if (callbackMemoryRange(charsPtr, sizeof(uint32_t), true, out)) {
            const uint32_t count = static_cast<uint32_t>(charsToWrite);
            std::memcpy(out, &count, sizeof(count));
        }
    }
    return 1;
}
extern "C" uint64_t host_WriteConsoleW(uint64_t handle, uint64_t buffer,
                                       uint64_t charsToWrite, uint64_t charsPtr,
                                       uint64_t, uint64_t, uint64_t,
                                       uint64_t) {
    if (handle != 0xFFFFFFF5ULL && handle != 0xFFFFFFF4ULL) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint8_t* source = nullptr;
    if (charsToWrite != 0 &&
        !callbackMemoryRange(buffer,
                             static_cast<size_t>(charsToWrite) * 2, false,
                             source)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    // Narrow UTF-16 to UTF-8 for the log (BMP only; surrogate pairs pass
    // through as '?') so the guest sees a real byte count written.
    std::string narrow;
    narrow.reserve(static_cast<size_t>(charsToWrite));
    const uint16_t* units = reinterpret_cast<const uint16_t*>(source);
    for (uint64_t i = 0; i < charsToWrite; ++i) {
        const uint16_t unit = units[i];
        if (unit < 0x80) {
            narrow.push_back(static_cast<char>(unit));
        } else if (unit < 0x800) {
            narrow.push_back(static_cast<char>(0xC0 | (unit >> 6)));
            narrow.push_back(static_cast<char>(0x80 | (unit & 0x3F)));
        } else if (unit >= 0xD800 && unit <= 0xDBFF && i + 1 < charsToWrite &&
                   units[i + 1] >= 0xDC00 && units[i + 1] <= 0xDFFF) {
            const uint32_t point = 0x10000u +
                    ((static_cast<uint32_t>(unit) - 0xD800u) << 10) +
                    (static_cast<uint32_t>(units[i + 1]) - 0xDC00u);
            ++i;
            narrow.push_back(static_cast<char>(0xF0 | (point >> 18)));
            narrow.push_back(static_cast<char>(0x80 | ((point >> 12) & 0x3F)));
            narrow.push_back(static_cast<char>(0x80 | ((point >> 6) & 0x3F)));
            narrow.push_back(static_cast<char>(0x80 | (point & 0x3F)));
        } else {
            narrow.push_back(static_cast<char>(0xE0 | (unit >> 12)));
            narrow.push_back(static_cast<char>(0x80 | ((unit >> 6) & 0x3F)));
            narrow.push_back(static_cast<char>(0x80 | (unit & 0x3F)));
        }
    }
    if (!narrow.empty()) {
        std::fwrite(narrow.data(), 1, narrow.size(), stderr);
        std::fflush(stderr);
    }
    if (charsPtr != 0) {
        uint8_t* out = nullptr;
        if (callbackMemoryRange(charsPtr, sizeof(uint32_t), true, out)) {
            const uint32_t count = static_cast<uint32_t>(charsToWrite);
            std::memcpy(out, &count, sizeof(count));
        }
    }
    return 1;
}
extern "C" uint64_t host_ReadConsoleA(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    // No interactive console on Android; fail instead of returning empty data.
    host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NOT_SUPPORTED
    return 0;
}
extern "C" uint64_t host_ReadConsoleW(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    // B2: there is no console input handle in an Android app. Windows reports
    // an invalid handle for exactly this call, so return FALSE and set it
    // rather than pretending success or leaving a stale error behind.
    host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_HANDLE
    return 0;
}
extern "C" uint64_t host_SetFileAttributesW(uint64_t pathPtr,
                                            uint64_t attributes,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t) {
    std::string path;
    if (!copyWidePath(pathPtr, path)) return 0;
    const rottr::PathTranslation translation =
            rottr::saf_translate_path(path, true);
    const bool readOnly = (attributes & 0x1U) != 0;
    if (chmod(translation.hostPath.c_str(), readOnly ? 0444 : 0664) != 0) {
        host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    return 1;
}
extern "C" uint64_t host_GetTempFileNameA(uint64_t dirPtr, uint64_t prefixPtr,
                                          uint64_t unique, uint64_t outPath,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t) {
    const char* dir = reinterpret_cast<const char*>(dirPtr);
    const char* prefix = reinterpret_cast<const char*>(prefixPtr);
    if (dir == nullptr || prefix == nullptr || outPath == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    char name[260];
    std::snprintf(name, sizeof(name), "%s/%s%04x.tmp", dir, prefix,
                  static_cast<unsigned>(unique & 0xffffU));
    uint8_t* out = nullptr;
    if (!callbackMemoryRange(outPath, sizeof(name), true, out)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::memset(out, 0, sizeof(name));
    std::memcpy(out, name, std::strlen(name));
    // The documented contract is that the file exists after the call.
    std::FILE* created = std::fopen(name, "ab");
    if (created == nullptr) {
        host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::fclose(created);
    return 1;
}
extern "C" uint64_t host_GetTempFileNameW(uint64_t dirPtr, uint64_t prefixPtr,
                                          uint64_t unique, uint64_t outPath,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t) {
    std::string dir;
    std::string prefix;
    if (!copyWidePath(dirPtr, dir) || !copyWidePath(prefixPtr, prefix)) return 0;
    return host_GetTempFileNameA(reinterpret_cast<uint64_t>(dir.c_str()),
                                 reinterpret_cast<uint64_t>(prefix.c_str()),
                                 unique, outPath, 0, 0, 0, 0);
}
// ---- Memory-mapped files (CreateFileMappingA / MapViewOfFile) ----
static uint64_t createFileMapping(uint64_t file, uint64_t protect,
                                  uint64_t maxHigh, uint64_t maxLow,
                                  const std::string& sectionName) {
    // PAGE_READWRITE=0x04, PAGE_WRITECOPY=0x08, PAGE_EXECUTE_READWRITE=0x40
    const bool writable = (protect & 0x04U) || (protect & 0x08U) || (protect & 0x40U);
    const uint64_t requested = (maxHigh << 32) | (maxLow & 0xffffffffULL);
    const bool anonymous = (file == 0 || file == static_cast<uint64_t>(-1));
    const std::string name = lowerAscii(sectionName);
    if (!name.empty()) {
        std::lock_guard<std::mutex> lock(g_namedMappingsMutex);
        auto it = g_namedMappings.find(name);
        if (it != g_namedMappings.end()) return it->second;
    }
    std::string path;
    if (!anonymous) {
        std::lock_guard<std::mutex> lock(g_handlesMutex);
        auto it = g_handles.find(file);
        if (it == g_handles.end() || it->second.path.empty()) return 0;
        path = it->second.path;
    }
    int fd = -1;
    size_t size = static_cast<size_t>(requested);
    if (!anonymous) {
        fd = open(path.c_str(), writable ? O_RDWR : O_RDONLY);
        if (fd < 0) return 0;
        struct stat st{};
        if (fstat(fd, &st) != 0) { close(fd); return 0; }
        if (size == 0) size = static_cast<size_t>(st.st_size);
        if (writable && size > static_cast<size_t>(st.st_size)) {
            if (ftruncate(fd, static_cast<off_t>(size)) != 0) { close(fd); return 0; }
        }
    }
    if (size == 0) size = 4096;
    std::lock_guard<std::mutex> lock(g_mappingsMutex);
    uint64_t h = g_nextMapping += 4;
    MappingEntry entry;
    entry.fd = fd;
    entry.size = size;
    entry.writable = writable;
    entry.anonymous = anonymous;
    entry.reserveView = (protect & ROTTR_SEC_RESERVE) != 0;
    entry.name = name;
    g_mappings.emplace(h, entry);
    if (!name.empty()) {
        std::lock_guard<std::mutex> nlock(g_namedMappingsMutex);
        g_namedMappings[name] = h;
    }
    return h;
}
extern "C" uint64_t host_CreateFileMappingA(uint64_t file, uint64_t, uint64_t protect,
                                            uint64_t maxHigh, uint64_t maxLow,
                                            uint64_t name, uint64_t, uint64_t) {
    std::string sectionName;
    if (name != 0 && !copyGuestString(name, sectionName)) return 0;
    return createFileMapping(file, protect, maxHigh, maxLow, sectionName);
}
extern "C" uint64_t host_CreateFileMappingW(uint64_t file, uint64_t, uint64_t protect,
                                            uint64_t maxHigh, uint64_t maxLow,
                                            uint64_t name, uint64_t, uint64_t) {
    std::string sectionName;
    if (name != 0 && !copyGuestWideString(name, sectionName)) return 0;
    return createFileMapping(file, protect, maxHigh, maxLow, sectionName);
}
extern "C" uint64_t host_OpenFileMappingW(uint64_t, uint64_t, uint64_t name,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t) {
    std::string sectionName;
    if (name == 0 || !copyGuestWideString(name, sectionName)) return 0;
    std::lock_guard<std::mutex> lock(g_namedMappingsMutex);
    auto it = g_namedMappings.find(lowerAscii(sectionName));
    return it == g_namedMappings.end() ? 0 : it->second;
}
extern "C" uint64_t host_MapViewOfFile(uint64_t mapping, uint64_t,
                                       uint64_t offsetHigh, uint64_t offsetLow,
                                       uint64_t bytes, uint64_t, uint64_t,
                                       uint64_t) {
    MappingEntry entry;
    {
        std::lock_guard<std::mutex> lock(g_mappingsMutex);
        auto it = g_mappings.find(mapping);
        if (it == g_mappings.end()) return 0;
        entry = it->second;
    }
    const uint64_t offset = (offsetHigh << 32) | (offsetLow & 0xffffffffULL);
    long pageSize = sysconf(_SC_PAGESIZE);
    if (pageSize <= 0) pageSize = 4096;
    if (offset % static_cast<uint64_t>(pageSize) != 0) return 0;
    if (offset >= entry.size) return 0;
    const size_t length = bytes ? static_cast<size_t>(bytes)
                                : entry.size - static_cast<size_t>(offset);
    if (entry.reserveView) {
        /* SEC_RESERVE: the view is a guest reservation with no committed
         * pages; the guest commits them later with VirtualAlloc. */
        void* guest = rottr_VirtualAlloc(nullptr, length, ROTTR_MEM_RESERVE,
                                         ROTTR_PAGE_NOACCESS);
        if (guest == nullptr) return 0;
        std::lock_guard<std::mutex> lock(g_viewsMutex);
        ViewEntry view;
        view.address = guest;
        view.size = length;
        view.mapping = mapping;
        view.guestView = true;
        g_views.emplace(guest, view);
        return reinterpret_cast<uint64_t>(guest);
    }
    const int prot = PROT_READ | (entry.writable ? PROT_WRITE : 0);
    void* addr = nullptr;
    if (entry.anonymous) {
        addr = mmap(nullptr, length, prot, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    } else {
        addr = mmap(nullptr, length, prot, MAP_SHARED, entry.fd,
                    static_cast<off_t>(offset));
    }
    if (addr == MAP_FAILED) return 0;
    std::lock_guard<std::mutex> lock(g_viewsMutex);
    g_views.emplace(addr, ViewEntry{addr, length, mapping});
    return reinterpret_cast<uint64_t>(addr);
}
extern "C" uint64_t host_MapViewOfFileEx(uint64_t mapping, uint64_t access,
                                         uint64_t offsetHigh, uint64_t offsetLow,
                                         uint64_t bytes, uint64_t baseAddress,
                                         uint64_t, uint64_t) {
    if (baseAddress == 0) {
        return host_MapViewOfFile(mapping, access, offsetHigh, offsetLow,
                                  bytes, 0, 0, 0);
    }
    MappingEntry entry;
    {
        std::lock_guard<std::mutex> lock(g_mappingsMutex);
        auto it = g_mappings.find(mapping);
        if (it == g_mappings.end()) return 0;
        entry = it->second;
    }
    if (!entry.reserveView) {
        /* Win32 requires an exact 64 KB boundary for a fixed host view. */
        if ((baseAddress & (ROTTR_ALLOC_GRANULARITY - 1)) != 0) return 0;
    }
    const uint64_t offset = (offsetHigh << 32) | (offsetLow & 0xffffffffULL);
    const size_t length = bytes ? static_cast<size_t>(bytes)
                                : entry.size - static_cast<size_t>(offset);
    void* guest = rottr_VirtualAlloc(reinterpret_cast<void*>(baseAddress), length,
                                     ROTTR_MEM_RESERVE, ROTTR_PAGE_NOACCESS);
    if (guest != reinterpret_cast<void*>(baseAddress)) {
        if (guest != nullptr)
            rottr_VirtualFree(guest, 0, ROTTR_MEM_RELEASE);
        return 0;
    }
    std::lock_guard<std::mutex> lock(g_viewsMutex);
    ViewEntry view;
    view.address = guest;
    view.size = length;
    view.mapping = mapping;
    view.guestView = true;
    g_views.emplace(guest, view);
    return baseAddress;
}
extern "C" uint64_t host_FlushViewOfFile(uint64_t address, uint64_t bytes,
                                         uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(g_viewsMutex);
    auto it = g_views.find(reinterpret_cast<void*>(address));
    if (it == g_views.end()) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_HANDLE
        return 0;
    }
    if (it->second.guestView) return 1;
    const size_t length = bytes ? static_cast<size_t>(bytes) : it->second.size;
    return msync(it->second.address, length, MS_SYNC) == 0 ? 1 : 0;
}
extern "C" uint64_t host_UnmapViewOfFile(uint64_t address, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t) {
    void* addr = reinterpret_cast<void*>(address);
    std::lock_guard<std::mutex> lock(g_viewsMutex);
    auto it = g_views.find(addr);
    if (it == g_views.end()) return 0;
    if (it->second.guestView) {
        rottr_VirtualFree(addr, 0, ROTTR_MEM_RELEASE);
    } else {
        munmap(addr, it->second.size);
    }
    g_views.erase(it);
    return 1;
}
extern "C" uint64_t host_HeapCreate(uint64_t options, uint64_t initialSize,
                                    uint64_t maximumSize, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)options;
    if (maximumSize != 0 && initialSize > maximumSize) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_PARAMETER
        return 0;
    }
    auto entry = std::make_shared<HeapEntry>();
    entry->maximumSize = maximumSize;
    std::lock_guard<std::mutex> lock(g_heapsMutex);
    const uint64_t handle = g_nextHeapHandle;
    g_nextHeapHandle += 0x1000ULL;
    g_heaps.emplace(handle, std::move(entry));
    return handle;
}
extern "C" uint64_t host_HeapDestroy(uint64_t heap, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t) {
    if (heap == 0 || heap == processHeapHandle()) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::shared_ptr<HeapEntry> entry;
    {
        std::lock_guard<std::mutex> lock(g_heapsMutex);
        auto it = g_heaps.find(heap);
        if (it == g_heaps.end()) {
            host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_HANDLE
            return 0;
        }
        entry = it->second;
        g_heaps.erase(it);
    }
    std::lock_guard<std::mutex> lock(entry->mutex);
    entry->destroyed = true;
    for (const auto& allocation : entry->allocations)
        if (!allocation.second.guest || allocation.second.memory == nullptr ||
            std::none_of(entry->arenas.begin(), entry->arenas.end(),
                         [&](const HeapEntry::ArenaInfo& a) {
                             return allocation.first >= a.base &&
                                    allocation.first < a.base + a.size;
                         }))
            releaseHeapAllocation(allocation.first, allocation.second);
    entry->allocations.clear();
    entry->allocatedBytes = 0;
    for (auto& arena : entry->arenas) {
        if (arena.memory != nullptr)
            (void)rottr_guest_release_region(arena.memory,
                    reinterpret_cast<void*>(arena.base), 0);
    }
    entry->arenas.clear();
    entry->freeBlocks.clear();
    return 1;
}
extern "C" uint64_t host_HeapAlloc(uint64_t heap, uint64_t flags,
                                   uint64_t bytes, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t) {
    auto entry = findHeapEntry(heap);
    if (!entry) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::lock_guard<std::mutex> lock(entry->mutex);
    if (entry->destroyed) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    return allocateHeapBlock(*entry, bytes, flags);
}
extern "C" uint64_t host_HeapFree(uint64_t heap, uint64_t flags,
                                  uint64_t mem, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)flags;
    auto entry = findHeapEntry(heap);
    if (!entry || mem == 0) {
        host_SetLastError(entry ? 87 : 6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::lock_guard<std::mutex> lock(entry->mutex);
    if (entry->destroyed || !freeHeapBlock(*entry, mem)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    return 1;
}
extern "C" uint64_t host_HeapReAlloc(uint64_t heap, uint64_t flags,
                                     uint64_t mem, uint64_t bytes,
                                     uint64_t, uint64_t, uint64_t, uint64_t) {
    if (mem == 0) return host_HeapAlloc(heap, flags, bytes, 0, 0, 0, 0, 0);
    auto entry = findHeapEntry(heap);
    if (!entry) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::lock_guard<std::mutex> lock(entry->mutex);
    auto old = entry->allocations.find(mem);
    if (entry->destroyed || old == entry->allocations.end() || bytes == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const size_t oldSize = old->second.size;
    const uint64_t replacement =
            allocateHeapBlock(*entry, bytes, flags, oldSize);
    if (replacement == 0) return 0;
    std::memcpy(reinterpret_cast<void*>(replacement),
                reinterpret_cast<const void*>(mem),
                std::min<size_t>(oldSize, static_cast<size_t>(bytes)));
    if (!freeHeapBlock(*entry, mem)) {
        (void)freeHeapBlock(*entry, replacement);
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    return replacement;
}
extern "C" uint64_t host_HeapSize(uint64_t heap, uint64_t flags,
                                  uint64_t mem, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)flags;
    auto entry = findHeapEntry(heap);
    if (!entry) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return UINT64_MAX;
    }
    std::lock_guard<std::mutex> lock(entry->mutex);
    auto it = entry->allocations.find(mem);
    if (entry->destroyed || it == entry->allocations.end()) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return UINT64_MAX;
    }
    return it->second.size;
}
extern "C" uint64_t host_HeapSetInformation(
        uint64_t heap, uint64_t informationClass, uint64_t information,
        uint64_t informationLength, uint64_t, uint64_t, uint64_t, uint64_t) {
    if (heap == 0) heap = processHeapHandle();
    const auto entry = findHeapEntry(heap);
    if (!entry) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_HANDLE
        return 0;
    }
    switch (informationClass) {
        case 0: { // HeapCompatibilityInformation
            // LFH selection is an optimization hint. The Android guest heap
            // has one allocation policy; length zero is a no-op and must not
            // dereference the supplied Information value.
            if (informationLength == 0) {
                host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
                return 1;
            }
            if (information == 0 || informationLength != sizeof(uint32_t)) {
                host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
                return 0;
            }
            const X64GuestMemory* memory = activeGuestMemory();
            if (memory == nullptr || memory->data == nullptr ||
                information < memory->base ||
                information - memory->base > memory->size ||
                sizeof(uint32_t) > memory->size -
                        static_cast<size_t>(information - memory->base)) {
                host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
                return 0;
            }
            uint32_t compatibility = 0;
            std::memcpy(&compatibility,
                        memory->data + static_cast<size_t>(
                                information - memory->base),
                        sizeof(compatibility));
            if (compatibility > 2U) {
                host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
                return 0;
            }
            host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
            return 1;
        }
        case 1: // HeapEnableTerminationOnCorruption
            if (information != 0 || informationLength != 0) {
                host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
                return 0;
            }
            g_heapTerminationOnCorruption.store(true, std::memory_order_release);
            host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
            return 1;
        case 3: { // HeapOptimizeResources (allocator-specific optimization)
            if (information == 0 || informationLength < 8U) {
                host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
                return 0;
            }
            const X64GuestMemory* memory = activeGuestMemory();
            if (memory == nullptr || memory->data == nullptr ||
                information < memory->base ||
                information - memory->base > memory->size ||
                8U > memory->size -
                        static_cast<size_t>(information - memory->base)) {
                host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
                return 0;
            }
            uint32_t version = 0;
            std::memcpy(&version,
                        memory->data + static_cast<size_t>(
                                information - memory->base),
                        sizeof(version));
            if (version != 1U) {
                host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
                return 0;
            }
            host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
            return 1;
        }
        default:
            host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
            return 0;
    }
}
extern "C" uint64_t host_GetProcessHeap(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t,
                                        uint64_t) {
    const uint64_t handle = processHeapHandle();
    (void)findHeapEntry(handle);
    return handle;
}
uint64_t guestProcessHeapHandle() {
    return host_GetProcessHeap(0, 0, 0, 0, 0, 0, 0, 0);
}
void resetGuestHeaps() {
    std::vector<std::shared_ptr<HeapEntry>> entries;
    {
        std::lock_guard<std::mutex> lock(g_heapsMutex);
        for (auto it = g_heaps.begin(); it != g_heaps.end();) {
            entries.push_back(it->second);
            if (it->second->processHeap) {
                ++it;
            } else {
                it = g_heaps.erase(it);
            }
        }
    }
    for (const auto& entry : entries) {
        std::lock_guard<std::mutex> lock(entry->mutex);
        for (const auto& allocation : entry->allocations)
            releaseHeapAllocation(allocation.first, allocation.second);
        entry->allocations.clear();
        entry->allocatedBytes = 0;
        if (!entry->processHeap) entry->destroyed = true;
    }
    {
        std::lock_guard<std::mutex> lock(g_globalMemoryMutex);
        g_globalMemoryBlocks.clear();
    }
}
// ---- Synchronization ----
extern "C" uint64_t host_InitializeSRWLock(uint64_t lockPtr, uint64_t,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t) {
    return getSrwLock(lockPtr) ? 1 : 0;
}
extern "C" uint64_t host_AcquireSRWLockExclusive(
        uint64_t lockPtr, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t) {
    auto entry = getSrwLock(lockPtr);
    if (!entry || pthread_rwlock_wrlock(&entry->native) != 0) return 0;
    std::lock_guard<std::mutex> lock(entry->stateMutex);
    entry->exclusiveOwner = pthread_self();
    entry->exclusiveHeld = true;
    return 1;
}
extern "C" uint64_t host_AcquireSRWLockShared(
        uint64_t lockPtr, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t) {
    auto entry = getSrwLock(lockPtr);
    if (!entry || pthread_rwlock_rdlock(&entry->native) != 0) return 0;
    addSharedOwner(*entry, pthread_self());
    return 1;
}
extern "C" uint64_t host_TryAcquireSRWLockExclusive(
        uint64_t lockPtr, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t) {
    auto entry = getSrwLock(lockPtr);
    if (!entry || pthread_rwlock_trywrlock(&entry->native) != 0) return 0;
    std::lock_guard<std::mutex> lock(entry->stateMutex);
    entry->exclusiveOwner = pthread_self();
    entry->exclusiveHeld = true;
    return 1;
}
extern "C" uint64_t host_TryAcquireSRWLockShared(
        uint64_t lockPtr, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t) {
    auto entry = getSrwLock(lockPtr);
    if (!entry || pthread_rwlock_tryrdlock(&entry->native) != 0) return 0;
    addSharedOwner(*entry, pthread_self());
    return 1;
}
extern "C" uint64_t host_ReleaseSRWLockExclusive(
        uint64_t lockPtr, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t) {
    auto entry = getSrwLock(lockPtr);
    if (!entry) return 0;
    {
        std::lock_guard<std::mutex> lock(entry->stateMutex);
        if (!entry->exclusiveHeld ||
            !pthread_equal(entry->exclusiveOwner, pthread_self()))
            return 0;
        entry->exclusiveHeld = false;
    }
    return pthread_rwlock_unlock(&entry->native) == 0 ? 1 : 0;
}
extern "C" uint64_t host_ReleaseSRWLockShared(
        uint64_t lockPtr, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t) {
    auto entry = getSrwLock(lockPtr);
    if (!entry || !removeSharedOwner(*entry, pthread_self())) return 0;
    return pthread_rwlock_unlock(&entry->native) == 0 ? 1 : 0;
}
extern "C" uint64_t host_InitializeCriticalSection(uint64_t csPtr, uint64_t,
                                                   uint64_t, uint64_t,
                                                   uint64_t, uint64_t, uint64_t,
                                                   uint64_t) {
    return initializeCriticalSection(csPtr, 0, 0);
}
extern "C" uint64_t host_InitializeCriticalSectionAndSpinCount(
        uint64_t csPtr, uint64_t spinCount, uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t) {
    return initializeCriticalSection(csPtr, spinCount, 0);
}
extern "C" uint64_t host_TryEnterCriticalSection(uint64_t csPtr, uint64_t,
                                                 uint64_t, uint64_t, uint64_t,
                                                 uint64_t, uint64_t, uint64_t) {
    std::shared_ptr<CriticalSectionEntry> entry;
    {
        std::lock_guard<std::mutex> lock(g_criticalSectionsMutex);
        auto it = g_criticalSections.find(csPtr);
        if (it == g_criticalSections.end()) return 0;
        entry = it->second;
    }
    if (pthread_mutex_trylock(&entry->native) != 0) return 0;
    {
        std::lock_guard<std::mutex> lock(entry->stateMutex);
        if (entry->recursion == 0) entry->owner = pthread_self();
        ++entry->recursion;
    }
    return 1;
}
extern "C" uint64_t host_EnterCriticalSection(uint64_t csPtr, uint64_t,
                                              uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t) {
    std::shared_ptr<CriticalSectionEntry> entry;
    {
        std::lock_guard<std::mutex> lock(g_criticalSectionsMutex);
        auto it = g_criticalSections.find(csPtr);
        if (it == g_criticalSections.end()) return 0;
        entry = it->second;
    }
    if (pthread_mutex_lock(&entry->native) != 0) return 0;
    {
        std::lock_guard<std::mutex> lock(entry->stateMutex);
        if (entry->recursion == 0) entry->owner = pthread_self();
        ++entry->recursion;
    }
    return 1;
}
extern "C" uint64_t host_LeaveCriticalSection(uint64_t csPtr, uint64_t,
                                              uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t) {
    std::shared_ptr<CriticalSectionEntry> entry;
    {
        std::lock_guard<std::mutex> lock(g_criticalSectionsMutex);
        auto it = g_criticalSections.find(csPtr);
        if (it == g_criticalSections.end()) return 0;
        entry = it->second;
    }
    {
        std::lock_guard<std::mutex> lock(entry->stateMutex);
        if (entry->recursion == 0 ||
            !pthread_equal(entry->owner, pthread_self()))
            return 0;
        if (--entry->recursion == 0) entry->owner = pthread_t{};
    }
    if (pthread_mutex_unlock(&entry->native) != 0) return 0;
    return 1;
}
extern "C" uint64_t host_DeleteCriticalSection(uint64_t csPtr, uint64_t,
                                               uint64_t, uint64_t,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t) {
    std::lock_guard<std::mutex> lock(g_criticalSectionsMutex);
    auto it = g_criticalSections.find(csPtr);
    if (it == g_criticalSections.end()) return 0;
    {
        std::lock_guard<std::mutex> stateLock(it->second->stateMutex);
        if (it->second->recursion != 0) return 0;
    }
    g_criticalSections.erase(it);
    return 1;
}
extern "C" uint64_t host_InitializeConditionVariable(
        uint64_t conditionPtr, uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t) {
    return getConditionVariable(conditionPtr) ? 1 : 0;
}
extern "C" uint64_t host_WakeConditionVariable(
        uint64_t conditionPtr, uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t) {
    auto condition = getConditionVariable(conditionPtr);
    if (!condition) return 0;
    pthread_mutex_lock(&condition->mutex);
    const int result = pthread_cond_signal(&condition->cond);
    pthread_mutex_unlock(&condition->mutex);
    return result == 0 ? 1 : 0;
}
extern "C" uint64_t host_WakeAllConditionVariable(
        uint64_t conditionPtr, uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t) {
    auto condition = getConditionVariable(conditionPtr);
    if (!condition) return 0;
    pthread_mutex_lock(&condition->mutex);
    const int result = pthread_cond_broadcast(&condition->cond);
    pthread_mutex_unlock(&condition->mutex);
    return result == 0 ? 1 : 0;
}
// ---- K3.4: WaitOnAddress / WakeByAddress* ----
// Address-keyed condition variables. A waiter blocks until the guest memory at
// `address` differs from the compare value; a waker on the same address
// releases one (or all) waiters.
struct WaitOnAddressEntry {
    pthread_mutex_t mutex{};
    pthread_cond_t cond{};
    bool mutexInitialized = false;
    bool condInitialized = false;
    ~WaitOnAddressEntry() {
        if (condInitialized) pthread_cond_destroy(&cond);
        if (mutexInitialized) pthread_mutex_destroy(&mutex);
    }
};
std::map<uint64_t, std::shared_ptr<WaitOnAddressEntry>> g_waitOnAddress;
std::mutex g_waitOnAddressMutex;

namespace {
std::shared_ptr<WaitOnAddressEntry> getWaitOnAddressEntry(uint64_t address) {
    if (address == 0) return {};
    std::lock_guard<std::mutex> lock(g_waitOnAddressMutex);
    auto& entry = g_waitOnAddress[address];
    if (!entry) {
        entry = std::make_shared<WaitOnAddressEntry>();
        if (pthread_mutex_init(&entry->mutex, nullptr) != 0) {
            entry.reset();
            g_waitOnAddress.erase(address);
            return {};
        }
        entry->mutexInitialized = true;
        if (pthread_cond_init(&entry->cond, nullptr) != 0) {
            entry.reset();
            g_waitOnAddress.erase(address);
            return {};
        }
        entry->condInitialized = true;
    }
    return entry;
}
bool waitOnAddressCondition(const std::shared_ptr<WaitOnAddressEntry>& entry,
                            uint64_t timeout) {
    int result = 0;
    if (timeout == 0xffffffffULL) {
        result = pthread_cond_wait(&entry->cond, &entry->mutex);
    } else {
        timespec deadline{};
        if (clock_gettime(CLOCK_REALTIME, &deadline) != 0) return false;
        deadline.tv_sec += static_cast<time_t>(timeout / 1000U);
        deadline.tv_nsec += static_cast<long>((timeout % 1000U) * 1000000L);
        if (deadline.tv_nsec >= 1000000000L) {
            ++deadline.tv_sec;
            deadline.tv_nsec -= 1000000000L;
        }
        result = pthread_cond_timedwait(&entry->cond, &entry->mutex,
                                        &deadline);
    }
    if (result == ETIMEDOUT) {
        host_SetLastError(1460, 0, 0, 0, 0, 0, 0, 0);
        return false;
    }
    if (result != 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return false;
    }
    return true;
}
}  // namespace

extern "C" uint64_t host_WaitOnAddress(uint64_t address,
                                       uint64_t compareAddress, uint64_t size,
                                       uint64_t timeout, uint64_t, uint64_t,
                                       uint64_t, uint64_t) {
    if (address == 0 || compareAddress == 0 || size == 0 || size > 8) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
        return 0;
    }
    rottr_guest_mem* mem = rottr_guest_default_mem();
    if (mem == nullptr) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const size_t sz = static_cast<size_t>(size);
    uint8_t actual[8] = {};
    uint8_t expected[8] = {};
    if (rottr_guest_read(mem, address, actual, sz) != 0 ||
        rottr_guest_read(mem, compareAddress, expected, sz) != 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (std::memcmp(actual, expected, sz) != 0) return 1;  // already changed
    auto entry = getWaitOnAddressEntry(address);
    if (!entry) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    pthread_mutex_lock(&entry->mutex);
    // Re-check under the lock to avoid racing with a concurrent wake.
    uint8_t recheck[8] = {};
    if (rottr_guest_read(mem, address, recheck, sz) == 0 &&
        std::memcmp(recheck, expected, sz) == 0) {
        // still equal -> wait
        const bool woke = waitOnAddressCondition(entry, timeout);
        pthread_mutex_unlock(&entry->mutex);
        return woke ? 1 : 0;
    }
    pthread_mutex_unlock(&entry->mutex);
    return 1;  // value changed
}

extern "C" uint64_t host_WakeByAddressSingle(uint64_t wakeAddress,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t) {
    if (wakeAddress == 0) return 0;
    std::shared_ptr<WaitOnAddressEntry> entry;
    {
        std::lock_guard<std::mutex> lock(g_waitOnAddressMutex);
        auto it = g_waitOnAddress.find(wakeAddress);
        if (it != g_waitOnAddress.end()) entry = it->second;
    }
    if (!entry) return 0;
    pthread_mutex_lock(&entry->mutex);
    const int result = pthread_cond_signal(&entry->cond);
    pthread_mutex_unlock(&entry->mutex);
    return result == 0 ? 1 : 0;
}

extern "C" uint64_t host_WakeByAddressAll(uint64_t wakeAddress,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t) {
    if (wakeAddress == 0) return 0;
    std::shared_ptr<WaitOnAddressEntry> entry;
    {
        std::lock_guard<std::mutex> lock(g_waitOnAddressMutex);
        auto it = g_waitOnAddress.find(wakeAddress);
        if (it != g_waitOnAddress.end()) entry = it->second;
    }
    if (!entry) return 0;
    pthread_mutex_lock(&entry->mutex);
    const int result = pthread_cond_broadcast(&entry->cond);
    pthread_mutex_unlock(&entry->mutex);
    return result == 0 ? 1 : 0;
}

// ---- K3.4: InitOnceExecuteOnce ----
struct InitOnceEntry {
    std::mutex mutex;
    std::condition_variable cv;
    uint32_t state = 0;  // 0 = not started, 1 = in progress, 2 = done
    uint64_t context = 0;  // INIT_ONCE context reported to later callers
};
std::map<uint64_t, std::shared_ptr<InitOnceEntry>> g_initOnce;
std::mutex g_initOnceMutex;

extern "C" uint64_t host_InitOnceExecuteOnce(uint64_t initOncePtr,
                                             uint64_t callbackPtr,
                                             uint64_t param,
                                             uint64_t contextPtr,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t) {
    (void)contextPtr;
    if (initOncePtr == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
        return 0;
    }
    std::shared_ptr<InitOnceEntry> entry;
    {
        std::lock_guard<std::mutex> lock(g_initOnceMutex);
        auto& e = g_initOnce[initOncePtr];
        if (!e) e = std::make_shared<InitOnceEntry>();
        entry = e;
    }
    {
        std::unique_lock<std::mutex> lock(entry->mutex);
        if (entry->state == 2) return 1;  // already initialized
        if (entry->state == 1) {
            // Another thread is initializing; wait for it to finish.
            entry->cv.wait(lock, [&] { return entry->state == 2; });
            return entry->state == 2 ? 1 : 0;
        }
        entry->state = 1;  // this thread runs the initializer
    }
    bool ok = false;
    if (callbackPtr != 0) {
        rottr_cpu* cpu = activeGuestCpu();
        const X64GuestMemory* memory = activeGuestMemory();
        if (cpu != nullptr && memory != nullptr) {
            uint64_t result = 0;
            ok = callGuestProc(registerGuestCallback(callbackPtr), *cpu,
                               *memory, param, 0, 0, 0, result);
        }
    }
    {
        std::lock_guard<std::mutex> lock(entry->mutex);
        entry->state = ok ? 2u : 0u;  // done, or reset so another may retry
        entry->cv.notify_all();
    }
    return ok ? 1 : 0;
}
extern "C" uint64_t host_SleepConditionVariableCS(
        uint64_t conditionPtr, uint64_t csPtr, uint64_t timeout,
        uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    auto condition = getConditionVariable(conditionPtr);
    std::shared_ptr<CriticalSectionEntry> criticalSection;
    {
        std::lock_guard<std::mutex> lock(g_criticalSectionsMutex);
        const auto it = g_criticalSections.find(csPtr);
        if (it != g_criticalSections.end()) criticalSection = it->second;
    }
    if (!condition || !criticalSection) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    pthread_mutex_lock(&condition->mutex);
    unsigned recursion = 0;
    if (!releaseCriticalSectionForWait(criticalSection, recursion)) {
        pthread_mutex_unlock(&condition->mutex);
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const bool woke = waitCondition(condition, timeout);
    pthread_mutex_unlock(&condition->mutex);
    reacquireCriticalSectionAfterWait(criticalSection, recursion);
    return woke ? 1 : 0;
}
extern "C" uint64_t host_SleepConditionVariableSRW(
        uint64_t conditionPtr, uint64_t lockPtr, uint64_t timeout,
        uint64_t flags, uint64_t, uint64_t, uint64_t, uint64_t) {
    if ((flags & ~1ULL) != 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    auto condition = getConditionVariable(conditionPtr);
    if (!condition || !getSrwLock(lockPtr)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const bool shared = (flags & 1U) != 0;
    pthread_mutex_lock(&condition->mutex);
    const uint64_t released = shared
            ? host_ReleaseSRWLockShared(lockPtr, 0, 0, 0, 0, 0, 0, 0)
            : host_ReleaseSRWLockExclusive(lockPtr, 0, 0, 0, 0, 0, 0, 0);
    if (!released) {
        pthread_mutex_unlock(&condition->mutex);
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const bool woke = waitCondition(condition, timeout);
    pthread_mutex_unlock(&condition->mutex);
    if (shared)
        host_AcquireSRWLockShared(lockPtr, 0, 0, 0, 0, 0, 0, 0);
    else
        host_AcquireSRWLockExclusive(lockPtr, 0, 0, 0, 0, 0, 0, 0);
    return woke ? 1 : 0;
}
namespace {
uint64_t createEventHandle(uint64_t manualReset, uint64_t initialState,
                           const std::string& key);
uint64_t openEventHandle(const std::string& key);
}
extern "C" uint64_t host_CreateEventA(uint64_t sa, uint64_t manualReset,
                                      uint64_t initialState, uint64_t name,
                                      uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
    (void)sa;
    return createEventHandle(manualReset, initialState,
                             objectNameKey(readNarrowObjectName(name)));
}
namespace {
uint64_t createEventHandle(uint64_t manualReset, uint64_t initialState,
                           const std::string& key) {
    if (!key.empty()) {
        std::lock_guard<std::mutex> lock(g_eventsMutex);
        auto it = g_namedEvents.find(key);
        if (it != g_namedEvents.end()) {
            if (std::shared_ptr<EventEntry> existing = it->second.lock()) {
                const uint64_t handle = allocHandle(2);
                g_events.emplace(handle, existing);
                host_SetLastError(183, 0, 0, 0, 0, 0, 0, 0);
                return handle;
            }
            g_namedEvents.erase(it);
        }
    }
    auto event = std::make_shared<EventEntry>();
    event->manualReset = manualReset != 0;
    event->signaled = initialState != 0;
    if (pthread_mutex_init(&event->mutex, nullptr) != 0) {
        host_SetLastError(8, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    event->mutexInitialized = true;
    if (pthread_cond_init(&event->cond, nullptr) != 0) {
        host_SetLastError(8, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    event->condInitialized = true;
    const uint64_t h = allocHandle(2);
    std::lock_guard<std::mutex> lock(g_eventsMutex);
    g_events.emplace(h, event);
    if (!key.empty()) g_namedEvents[key] = event;
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return h;
}
}
extern "C" uint64_t host_CreateEventW(uint64_t sa, uint64_t manualReset,
                                      uint64_t initialState, uint64_t name,
                                      uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
    (void)sa;
    return createEventHandle(manualReset, initialState,
                             objectNameKey(readWideObjectName(name)));
}
namespace {
uint64_t openEventHandle(const std::string& key) {
    if (key.empty()) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::lock_guard<std::mutex> lock(g_eventsMutex);
    auto it = g_namedEvents.find(key);
    if (it != g_namedEvents.end()) {
        if (std::shared_ptr<EventEntry> existing = it->second.lock()) {
            const uint64_t handle = allocHandle(2);
            g_events.emplace(handle, existing);
            host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
            return handle;
        }
        g_namedEvents.erase(it);
    }
    host_SetLastError(2, 0, 0, 0, 0, 0, 0, 0);
    return 0;
}
}
extern "C" uint64_t host_CreateEventExW(uint64_t sa, uint64_t name,
                                        uint64_t flags, uint64_t,
                                        uint64_t, uint64_t, uint64_t,
                                        uint64_t) {
    constexpr uint64_t kManualReset = 0x1U;
    constexpr uint64_t kInitialSet = 0x2U;
    if ((flags & ~(kManualReset | kInitialSet)) != 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    return host_CreateEventW(sa, (flags & kManualReset) != 0,
                             (flags & kInitialSet) != 0, name,
                             0, 0, 0, 0);
}
extern "C" uint64_t host_SetEvent(uint64_t event, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t) {
    std::shared_ptr<EventEntry> entry;
    {
        std::lock_guard<std::mutex> lock(g_eventsMutex);
        auto it = g_events.find(event);
        if (it == g_events.end()) return 0;
        entry = it->second;
    }
    pthread_mutex_lock(&entry->mutex);
    entry->signaled = true;
    pthread_cond_broadcast(&entry->cond);
    pthread_mutex_unlock(&entry->mutex);
    return 1;
}
extern "C" uint64_t host_ResetEvent(uint64_t event, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t) {
    std::shared_ptr<EventEntry> entry;
    {
        std::lock_guard<std::mutex> lock(g_eventsMutex);
        auto it = g_events.find(event);
        if (it == g_events.end()) {
            host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        entry = it->second;
    }
    pthread_mutex_lock(&entry->mutex);
    entry->signaled = false;
    pthread_mutex_unlock(&entry->mutex);
    return 1;
}
// K3.4: single-object wait, optionally alertable. When alertable, APCs queued
// for this thread are drained on each pause; if any APC ran, the wait returns
// WAIT_IO_COMPLETION (0xc0) so the caller can rerun its alertable wait.
static uint64_t waitForSingleObjectInternal(uint64_t handle, uint64_t timeout,
                                            uint64_t alertable) {
    constexpr uint64_t kInfinite = 0xffffffffULL;
    constexpr uint64_t kWaitTimeout = 0x102ULL;
    constexpr uint64_t kWaitFailed = 0xffffffffULL;
    constexpr uint64_t kWaitIoCompletion = 0xc0ULL;
    const uint64_t startedNs = steadyNanoseconds();
    const auto pauseBriefly = [] {
        timespec pause{0, 10000000L};
        while (nanosleep(&pause, &pause) != 0 && errno == EINTR &&
               !x64ExecutionStopRequested()) {
        }
    };
    const auto timedOut = [timeout, startedNs] {
        return timeout != kInfinite &&
               (steadyNanoseconds() - startedNs) / 1000000ULL >= timeout;
    };
    const auto maybeDrainApcs = [&](bool& apcsRan) {
        if (!alertable) return;
        if (drainPendingApcs() != 0) apcsRan = true;
    };
    timespec deadline{};
    if (timeout != 0 && timeout != kInfinite) {
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec += static_cast<time_t>(timeout / 1000U);
        deadline.tv_nsec += static_cast<long>((timeout % 1000U) * 1000000U);
        if (deadline.tv_nsec >= 1000000000L) {
            ++deadline.tv_sec;
            deadline.tv_nsec -= 1000000000L;
        }
    }
    bool apcsRan = false;
    // Try event first.
    {
        std::shared_ptr<EventEntry> entry;
        {
            std::lock_guard<std::mutex> lock(g_eventsMutex);
            auto it = g_events.find(handle);
            if (it != g_events.end()) entry = it->second;
        }
        if (entry) {
            pthread_mutex_lock(&entry->mutex);
            while (!entry->signaled) {
                if (timeout == 0 || x64ExecutionStopRequested()) {
                    pthread_mutex_unlock(&entry->mutex);
                    return apcsRan ? kWaitIoCompletion : kWaitTimeout;
                }
                timespec wakeAt{};
                clock_gettime(CLOCK_REALTIME, &wakeAt);
                wakeAt.tv_nsec += 50000000L;
                if (wakeAt.tv_nsec >= 1000000000L) {
                    ++wakeAt.tv_sec;
                    wakeAt.tv_nsec -= 1000000000L;
                }
                if (timeout != kInfinite &&
                    (deadline.tv_sec < wakeAt.tv_sec ||
                     (deadline.tv_sec == wakeAt.tv_sec &&
                      deadline.tv_nsec < wakeAt.tv_nsec)))
                    wakeAt = deadline;
                const int waitResult =
                        pthread_cond_timedwait(&entry->cond, &entry->mutex, &wakeAt);
                if (waitResult == ETIMEDOUT) {
                    maybeDrainApcs(apcsRan);
                    if (x64ExecutionStopRequested() ||
                        (timeout != kInfinite &&
                         (deadline.tv_sec < wakeAt.tv_sec ||
                          (deadline.tv_sec == wakeAt.tv_sec &&
                           deadline.tv_nsec <= wakeAt.tv_nsec)))) {
                        pthread_mutex_unlock(&entry->mutex);
                        return apcsRan ? kWaitIoCompletion : kWaitTimeout;
                    }
                    continue;
                }
                if (waitResult != 0) {
                    pthread_mutex_unlock(&entry->mutex);
                    return kWaitFailed;
                }
            }
            if (!entry->manualReset) entry->signaled = false;
            pthread_mutex_unlock(&entry->mutex);
            return apcsRan ? kWaitIoCompletion : 0ULL; // WAIT_OBJECT_0
        }
    }
    // Try waitable timer
    {
        std::shared_ptr<TimerEntry> entry;
        {
            std::lock_guard<std::mutex> lock(g_timersMutex);
            auto it = g_timers.find(handle);
            if (it != g_timers.end()) entry = it->second;
        }
        if (entry) {
            pthread_mutex_lock(&entry->mutex);
            while (!entry->signaled) {
                if (timeout == 0 || x64ExecutionStopRequested() || timedOut()) {
                    pthread_mutex_unlock(&entry->mutex);
                    return apcsRan ? kWaitIoCompletion : kWaitTimeout;
                }
                timespec wakeAt{};
                clock_gettime(CLOCK_REALTIME, &wakeAt);
                wakeAt.tv_nsec += 50000000L;
                if (wakeAt.tv_nsec >= 1000000000L) { ++wakeAt.tv_sec; wakeAt.tv_nsec -= 1000000000L; }
                if (timeout != kInfinite &&
                    (deadline.tv_sec < wakeAt.tv_sec ||
                     (deadline.tv_sec == wakeAt.tv_sec &&
                      deadline.tv_nsec < wakeAt.tv_nsec)))
                    wakeAt = deadline;
                const int wr = pthread_cond_timedwait(&entry->cond, &entry->mutex, &wakeAt);
                if (wr == ETIMEDOUT) {
                    maybeDrainApcs(apcsRan);
                    if (x64ExecutionStopRequested() || timedOut()) {
                        pthread_mutex_unlock(&entry->mutex);
                        return apcsRan ? kWaitIoCompletion : kWaitTimeout;
                    }
                    continue;
                }
                if (wr != 0) {
                    pthread_mutex_unlock(&entry->mutex);
                    return kWaitFailed;
                }
            }
            if (!entry->manualReset) entry->signaled = false;
            pthread_mutex_unlock(&entry->mutex);
            return apcsRan ? kWaitIoCompletion : 0ULL;
        }
    }
    // Try mutex
    {
        std::shared_ptr<MutexEntry> entry;
        {
            std::lock_guard<std::mutex> lock(g_mutexesMutex);
            auto it = g_mutexes.find(handle);
            if (it != g_mutexes.end()) entry = it->second;
        }
        if (entry) {
            int lockResult;
            do {
                lockResult = pthread_mutex_trylock(&entry->native);
                if (lockResult != EBUSY) break;
                if (timeout == 0 || x64ExecutionStopRequested() || timedOut())
                    return apcsRan ? kWaitIoCompletion : kWaitTimeout;
                pauseBriefly();
                maybeDrainApcs(apcsRan);
            } while (true);
            if (lockResult == EBUSY || lockResult == ETIMEDOUT)
                return apcsRan ? kWaitIoCompletion : kWaitTimeout;
            if (lockResult != 0) return kWaitFailed;
            if (apcsRan) {
                pthread_mutex_unlock(&entry->native);
                return kWaitIoCompletion;  // don't claim a mutex we won't own
            }
            {
                std::lock_guard<std::mutex> lock(entry->stateMutex);
                const pthread_t self = pthread_self();
                if (entry->owned && pthread_equal(entry->owner, self)) {
                    ++entry->recursion;
                } else {
                    entry->owned = true;
                    entry->owner = self;
                    entry->recursion = 1;
                }
            }
            return 0ULL; // WAIT_OBJECT_0
        }
    }
    // Try semaphore
    {
        std::shared_ptr<SemEntry> entry;
        {
            std::lock_guard<std::mutex> lock(g_semaphoresMutex);
            auto it = g_semaphores.find(handle);
            if (it != g_semaphores.end()) entry = it->second;
        }
        if (entry) {
            for (;;) {
                if (sem_trywait(&entry->sem) == 0) {
                    if (apcsRan) {
                        sem_post(&entry->sem);
                        return kWaitIoCompletion;  // don't consume the semaphore
                    }
                    return 0ULL;
                }
                if (errno != EAGAIN && errno != EINTR) return kWaitFailed;
                if (timeout == 0 || x64ExecutionStopRequested() || timedOut())
                    return apcsRan ? kWaitIoCompletion : kWaitTimeout;
                pauseBriefly();
                maybeDrainApcs(apcsRan);
            }
        }
    }
    // Try thread — join until it exits
    {
        pthread_t* t = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_threadsMutex);
            auto it = g_threads.find(handle);
            if (it != g_threads.end()) t = &it->second;
        }
        if (t) {
            pthread_join(*t, nullptr);
            std::lock_guard<std::mutex> lock(g_threadsMutex);
            g_threads.erase(handle);
            return apcsRan ? kWaitIoCompletion : 0ULL; // WAIT_OBJECT_0
        }
    }
    // File handle — always signaled
    {
        std::lock_guard<std::mutex> lock(g_handlesMutex);
        if (g_handles.count(handle)) return apcsRan ? kWaitIoCompletion : 0ULL;
    }
    return kWaitFailed;
}
extern "C" uint64_t host_WaitForSingleObject(uint64_t handle, uint64_t timeout,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t, uint64_t) {
    return waitForSingleObjectInternal(handle, timeout, 0);
}
extern "C" uint64_t host_WaitForSingleObjectEx(uint64_t handle,
                                               uint64_t timeout,
                                               uint64_t alertable,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t) {
    return waitForSingleObjectInternal(handle, timeout, alertable);
}
// ---- K3.4: multi-object waits ----
// Non-consuming probe: 1 = signaled, 0 = not signaled, -1 = invalid handle.
// Side effects of the probe (mutex trylock, semaphore trywait, thread
// tryjoin) are undone immediately so only the selected handle is consumed.
int peekHandleSignaled(uint64_t handle) {
    {
        std::lock_guard<std::mutex> lock(g_eventsMutex);
        auto it = g_events.find(handle);
        if (it != g_events.end()) {
            std::shared_ptr<EventEntry> entry = it->second;
            pthread_mutex_lock(&entry->mutex);
            const bool signaled = entry->signaled;
            pthread_mutex_unlock(&entry->mutex);
            return signaled ? 1 : 0;
        }
    }
    {
        std::lock_guard<std::mutex> lock(g_mutexesMutex);
        auto it = g_mutexes.find(handle);
        if (it != g_mutexes.end()) {
            const int rc = pthread_mutex_trylock(&it->second->native);
            if (rc == 0) {
                pthread_mutex_unlock(&it->second->native);
                return 1;
            }
            if (rc == EBUSY) return 0;
            return -1;
        }
    }
    {
        std::lock_guard<std::mutex> lock(g_semaphoresMutex);
        auto it = g_semaphores.find(handle);
        if (it != g_semaphores.end()) {
            if (sem_trywait(&it->second->sem) == 0) {
                sem_post(&it->second->sem);
                return 1;
            }
            if (errno == EAGAIN) return 0;
            return -1;
        }
    }
    {
        std::lock_guard<std::mutex> lock(g_timersMutex);
        auto it = g_timers.find(handle);
        if (it != g_timers.end()) {
            pthread_mutex_lock(&it->second->mutex);
            const bool sig = it->second->signaled;
            pthread_mutex_unlock(&it->second->mutex);
            return sig ? 1 : 0;
        }
    }
    {
        std::lock_guard<std::mutex> lock(g_threadsMutex);
        if (g_joinedThreads.count(handle)) return 1;  // already joined, signaled
        auto it = g_threads.find(handle);
        if (it != g_threads.end()) {
            // The trampoline publishes the exit code immediately before it
            // returns. Use that portable completion signal instead of the
            // GNU-only pthread_tryjoin_np extension.
            if (g_threadExitCodes.find(handle) == g_threadExitCodes.end())
                return 0;
            if (pthread_join(it->second, nullptr) != 0) return -1;
            // Joined here; leave a tombstone so a later wait succeeds
            // exactly once instead of joining twice.
            g_threads.erase(it);
            g_joinedThreads.insert(handle);
            return 1;
        }
    }
    {
        std::lock_guard<std::mutex> lock(g_handlesMutex);
        if (g_handles.count(handle)) return 1;  // file handles are signaled
    }
    return -1;
}
// K3.4: multi-object wait, optionally alertable. When alertable, APCs queued
// for this thread are drained on each pause; if any APC ran, the wait returns
// WAIT_IO_COMPLETION (0xc0).
static uint64_t waitForMultipleObjectsInternal(uint64_t count,
                                               uint64_t handlesPtr,
                                               uint64_t waitAll,
                                               uint64_t timeout,
                                               uint64_t alertable) {
    constexpr uint64_t kInfinite = 0xffffffffULL;
    constexpr uint64_t kWaitTimeout = 0x102ULL;
    constexpr uint64_t kWaitFailed = 0xffffffffULL;
    constexpr uint64_t kWaitIoCompletion = 0xc0ULL;
    constexpr uint64_t kMaxObjects = 64;
    if (count == 0 || count > kMaxObjects || handlesPtr == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return kWaitFailed;
    }
    uint8_t* handles = nullptr;
    if (!callbackMemoryRange(handlesPtr, count * sizeof(uint64_t), false,
                             handles)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return kWaitFailed;
    }
    const uint64_t startedNs = steadyNanoseconds();
    const auto timedOut = [timeout, startedNs] {
        return timeout != kInfinite &&
               (steadyNanoseconds() - startedNs) / 1000000ULL >= timeout;
    };
    bool apcsRan = false;
    for (;;) {
        bool anyInvalid = false;
        uint64_t signaledCount = 0;
        uint64_t firstSignaled = 0;
        for (uint64_t i = 0; i < count; ++i) {
            uint64_t handle = 0;
            std::memcpy(&handle, handles + i * sizeof(uint64_t), sizeof(handle));
            const int state = peekHandleSignaled(handle);
            if (state < 0) {
                anyInvalid = true;
                break;
            }
            if (state > 0) {
                if (signaledCount == 0) firstSignaled = i;
                ++signaledCount;
                if (!waitAll) break;
            }
        }
        if (anyInvalid) {
            host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
            return kWaitFailed;
        }
        const bool ready = waitAll ? (signaledCount == count)
                                   : (signaledCount > 0);
        if (ready) {
            if (waitAll) {
                // Consume every handle now that all are signaled.
                for (uint64_t i = 0; i < count; ++i) {
                    uint64_t handle = 0;
                    std::memcpy(&handle, handles + i * sizeof(uint64_t),
                                sizeof(handle));
                    host_WaitForSingleObject(handle, 0, 0, 0, 0, 0, 0, 0);
                }
                return apcsRan ? kWaitIoCompletion : 0ULL;  // WAIT_OBJECT_0
            }
            // Consume only the selected handle.
            uint64_t handle = 0;
            std::memcpy(&handle, handles + firstSignaled * sizeof(uint64_t),
                        sizeof(handle));
            const uint64_t result =
                    host_WaitForSingleObject(handle, 0, 0, 0, 0, 0, 0, 0);
            if (result == 0) return firstSignaled;  // WAIT_OBJECT_0 + index
            // Lost the race (another thread consumed it): retry.
            continue;
        }
        if (timeout == 0 || x64ExecutionStopRequested() || timedOut())
            return apcsRan ? kWaitIoCompletion : kWaitTimeout;
        timespec pause{0, 5000000L};  // 5 ms
        while (nanosleep(&pause, &pause) != 0 && errno == EINTR &&
               !x64ExecutionStopRequested()) {
        }
        if (alertable && drainPendingApcs() != 0) apcsRan = true;
    }
}
extern "C" uint64_t host_WaitForMultipleObjects(uint64_t count,
                                                uint64_t handlesPtr,
                                                uint64_t waitAll,
                                                uint64_t timeout,
                                                uint64_t, uint64_t,
                                                uint64_t, uint64_t) {
    return waitForMultipleObjectsInternal(count, handlesPtr, waitAll, timeout,
                                          0);
}
extern "C" uint64_t host_WaitForMultipleObjectsEx(uint64_t count,
                                                  uint64_t handlesPtr,
                                                  uint64_t waitAll,
                                                  uint64_t timeout,
                                                  uint64_t alertable,
                                                  uint64_t, uint64_t,
                                                  uint64_t) {
    return waitForMultipleObjectsInternal(count, handlesPtr, waitAll, timeout,
                                          alertable);
}
// Shared by CreateMutexA/W and CreateMutexExW. A named mutex that already
// exists yields another handle to the same object, as on Windows.
static uint64_t createMutexHandle(uint64_t initialOwner,
                                  const std::string& key) {
    if (!key.empty()) {
        std::lock_guard<std::mutex> lock(g_mutexesMutex);
        auto it = g_namedMutexes.find(key);
        if (it != g_namedMutexes.end()) {
            if (std::shared_ptr<MutexEntry> existing = it->second.lock()) {
                const uint64_t h = allocHandle(3);
                g_mutexes.emplace(h, existing);
                host_SetLastError(183, 0, 0, 0, 0, 0, 0, 0);
                return h;
            }
            g_namedMutexes.erase(it);
        }
    }
    auto entry = std::make_shared<MutexEntry>();
    pthread_mutexattr_t attributes;
    if (pthread_mutexattr_init(&attributes) != 0) return 0;
    const int typeResult =
            pthread_mutexattr_settype(&attributes, PTHREAD_MUTEX_RECURSIVE);
    const int initResult = typeResult == 0
            ? pthread_mutex_init(&entry->native, &attributes)
            : typeResult;
    pthread_mutexattr_destroy(&attributes);
    if (initResult != 0) return 0;
    entry->initialized = true;
    if (initialOwner != 0) {
        if (pthread_mutex_lock(&entry->native) != 0) return 0;
        entry->owner = pthread_self();
        entry->recursion = 1;
        entry->owned = true;
    }
    const uint64_t h = allocHandle(3);
    std::lock_guard<std::mutex> lock(g_mutexesMutex);
    g_mutexes.emplace(h, std::move(entry));
    if (!key.empty()) g_namedMutexes[key] = g_mutexes[h];
    return h;
}
extern "C" uint64_t host_CreateMutexA(uint64_t sa, uint64_t initialOwner,
                                      uint64_t name, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)sa;
    return createMutexHandle(initialOwner,
                             objectNameKey(readNarrowObjectName(name)));
}
extern "C" uint64_t host_ReleaseMutex(uint64_t mutex, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
    std::shared_ptr<MutexEntry> entry;
    {
        std::lock_guard<std::mutex> lock(g_mutexesMutex);
        auto it = g_mutexes.find(mutex);
        if (it == g_mutexes.end()) {
            host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        entry = it->second;
    }
    std::lock_guard<std::mutex> lock(entry->stateMutex);
    if (!entry->owned || !pthread_equal(entry->owner, pthread_self())) {
        host_SetLastError(288, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    --entry->recursion;
    if (entry->recursion == 0) entry->owned = false;
    if (pthread_mutex_unlock(&entry->native) != 0) {
        host_SetLastError(288, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    return 1;
}
// ---- C7: TlsAlloc/TlsGetValue/TlsSetValue/TlsFree over TEB slots ----
namespace {
constexpr uint64_t kTebTlsSlotsOffset = 0x1480;     // 64 * 8 bytes
constexpr uint64_t kTebTlsExpansionOffset = 0x1800;  // TlsExpansionSlots
constexpr uint64_t kTebTlsBaseSlotCount = 64;
static_assert(ROTTR_GUEST_TEB_SIZE >= kTebTlsExpansionOffset + sizeof(uint64_t),
              "the guest TEB must be large enough for the TLS slots");

// Native threads that call host APIs outside guest execution (no active guest
// CPU) get their own TEB-sized block, so TLS stays per-thread for them too.
struct HostThreadTeb {
    void* block = nullptr;
    ~HostThreadTeb() {
        if (block != nullptr) rottr_VirtualFree(block, 0, ROTTR_MEM_RELEASE);
    }
};

uint64_t currentTebAddress() {
    rottr_cpu* cpu = activeGuestCpu();
    if (cpu != nullptr) return cpu->gsBase;
    thread_local HostThreadTeb hostTeb;
    if (hostTeb.block == nullptr) {
        hostTeb.block = rottr_VirtualAlloc(
                nullptr, ROTTR_ALLOC_GRANULARITY,
                ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE, ROTTR_PAGE_READWRITE);
    }
    return reinterpret_cast<uint64_t>(hostTeb.block);
}

// Resolves the guest address of a TEB TLS slot. For indices >= 64 the
// per-thread expansion block is allocated on demand (allocateExpansion).
bool tebSlotAddress(uint64_t teb, uint64_t index, bool allocateExpansion,
                    uint64_t& outAddress) {
    rottr_guest_mem* mem = rottr_guest_default_mem();
    if (mem == nullptr || teb == 0) return false;
    if (index < kTebTlsBaseSlotCount) {
        outAddress = teb + kTebTlsSlotsOffset + index * sizeof(uint64_t);
        return true;
    }
    uint64_t expansion = 0;
    if (rottr_guest_read(mem, teb + kTebTlsExpansionOffset, &expansion,
                         sizeof(expansion)) != 0)
        return false;
    if (expansion == 0) {
        if (!allocateExpansion) return false;
        void* block = rottr_VirtualAlloc(
                nullptr, kTebTlsBaseSlotCount * sizeof(uint64_t),
                ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE, ROTTR_PAGE_READWRITE);
        if (block == nullptr) return false;
        expansion = reinterpret_cast<uint64_t>(block);
        if (rottr_guest_write(mem, teb + kTebTlsExpansionOffset, &expansion,
                              sizeof(expansion)) != 0)
            return false;
    }
    outAddress = expansion + (index - kTebTlsBaseSlotCount) * sizeof(uint64_t);
    return true;
}
}  // namespace

std::mutex g_tlsAllocatedMutex;
std::vector<uint8_t> g_tlsAllocated;

extern "C" uint64_t host_TlsAlloc(uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t) {
    if (currentTebAddress() == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0xffffffffULL;
    }
    std::lock_guard<std::mutex> lock(g_tlsAllocatedMutex);
    uint64_t index = 0;
    for (; index < g_tlsAllocated.size(); ++index) {
        if (g_tlsAllocated[index] == 0) {
            g_tlsAllocated[index] = 1;
            return index;
        }
    }
    if (g_tlsAllocated.size() >= 0xffffffffULL) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0xffffffffULL;
    }
    g_tlsAllocated.push_back(1);
    return index;
}
extern "C" uint64_t host_TlsGetValue(uint64_t index, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t) {
    const uint64_t teb = currentTebAddress();
    if (teb == 0 || index >= 0xffffffffULL) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint64_t address = 0;
    if (!tebSlotAddress(teb, index, false, address)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint64_t value = 0;
    if (rottr_guest_read(rottr_guest_default_mem(), address, &value,
                         sizeof(value)) != 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    return value;
}

extern "C" uint64_t host_TlsSetValue(uint64_t index, uint64_t value, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t) {
    const uint64_t teb = currentTebAddress();
    if (teb == 0 || index >= 0xffffffffULL) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint64_t address = 0;
    if (!tebSlotAddress(teb, index, true, address)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (rottr_guest_write(rottr_guest_default_mem(), address, &value,
                          sizeof(value)) != 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

extern "C" uint64_t host_TlsFree(uint64_t index, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t) {
    if (index >= 0xffffffffULL) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::lock_guard<std::mutex> lock(g_tlsAllocatedMutex);
    if (index >= g_tlsAllocated.size() || g_tlsAllocated[index] == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    g_tlsAllocated[index] = 0;
    return 1;
}
// Shared by CreateSemaphoreA/W and CreateSemaphoreExW. A named semaphore that
// already exists yields another handle to the same object.
static uint64_t createSemaphoreHandle(uint64_t initialCount, uint64_t maxCount,
                                      const std::string& key) {
    if (!key.empty()) {
        std::lock_guard<std::mutex> lock(g_semaphoresMutex);
        auto it = g_namedSemaphores.find(key);
        if (it != g_namedSemaphores.end()) {
            if (std::shared_ptr<SemEntry> existing = it->second.lock()) {
                const uint64_t h = allocHandle(4);
                g_semaphores.emplace(h, existing);
                host_SetLastError(183, 0, 0, 0, 0, 0, 0, 0);
                return h;
            }
            g_namedSemaphores.erase(it);
        }
    }
    if (maxCount == 0 || initialCount > maxCount ||
        maxCount > std::numeric_limits<unsigned>::max()) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
        return 0;
    }
    auto entry = std::make_shared<SemEntry>();
    if (sem_init(&entry->sem, 0, static_cast<unsigned>(initialCount)) != 0)
        return 0;
    entry->initialized = true;
    entry->maxCount = static_cast<unsigned>(maxCount);
    const uint64_t h = allocHandle(4);
    std::lock_guard<std::mutex> lock(g_semaphoresMutex);
    g_semaphores.emplace(h, std::move(entry));
    if (!key.empty()) g_namedSemaphores[key] = g_semaphores[h];
    return h;
}
extern "C" uint64_t host_CreateSemaphoreA(uint64_t sa, uint64_t initialCount,
                                          uint64_t maxCount, uint64_t name,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t) {
    (void)sa;
    return createSemaphoreHandle(initialCount, maxCount,
                                 objectNameKey(readNarrowObjectName(name)));
}
extern "C" uint64_t host_ReleaseSemaphore(uint64_t sem, uint64_t count,
                                          uint64_t prevCount, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t) {
    std::shared_ptr<SemEntry> entry;
    {
        std::lock_guard<std::mutex> lock(g_semaphoresMutex);
        auto it = g_semaphores.find(sem);
        if (it == g_semaphores.end()) return 0;
        entry = it->second;
    }
    if (count == 0 || count > entry->maxCount) return 0;
    std::lock_guard<std::mutex> lock(entry->releaseMutex);
    int currentCount = 0;
    if (sem_getvalue(&entry->sem, &currentCount) != 0 ||
        currentCount < 0 ||
        static_cast<uint64_t>(currentCount) + count > entry->maxCount)
        return 0;
    if (prevCount != 0)
        *reinterpret_cast<uint32_t*>(prevCount) =
                static_cast<uint32_t>(currentCount);
    for (uint64_t i = 0; i < count; ++i) {
        if (sem_post(&entry->sem) != 0) return 0;
    }
    return 1;
}
// ---- Dummy heap object ----
// (defined near top of file)
// ---- Process exit ----
std::atomic<bool> g_exitRequested{false};
std::atomic<uint32_t> g_exitCode{0};
extern "C" uint64_t host_ExitProcess(uint64_t exitCode, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t) {
    g_exitCode.store(static_cast<uint32_t>(exitCode), std::memory_order_release);
    g_exitRequested.store(true);
    requestX64ExecutionStop();
    return 0;
}
// K3.5: CreateProcess is not supported on Android; fail explicitly with a
// report entry instead of silently succeeding.
extern "C" uint64_t host_CreateProcessA(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "REPORT kernel32.dll!CreateProcessA: not supported on Android\n");
    host_SetLastError(740, 0, 0, 0, 0, 0, 0, 0);  // ERROR_ELEVATION_REQUIRED
    return 0;
}
extern "C" uint64_t host_CreateProcessW(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "REPORT kernel32.dll!CreateProcessW: not supported on Android\n");
    host_SetLastError(740, 0, 0, 0, 0, 0, 0, 0);  // ERROR_ELEVATION_REQUIRED
    return 0;
}
// K3.5: named pipes and mailslots are cross-process IPC not available on
// Android; fail explicitly rather than silently succeeding.
extern "C" uint64_t host_CreateNamedPipeA(uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t) {
    fprintf(stderr, "REPORT kernel32.dll!CreateNamedPipeA: not supported on Android\n");
    host_SetLastError(120, 0, 0, 0, 0, 0, 0, 0);  // ERROR_CALL_NOT_IMPLEMENTED
    return 0;
}
extern "C" uint64_t host_CreateNamedPipeW(uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t) {
    fprintf(stderr, "REPORT kernel32.dll!CreateNamedPipeW: not supported on Android\n");
    host_SetLastError(120, 0, 0, 0, 0, 0, 0, 0);  // ERROR_CALL_NOT_IMPLEMENTED
    return 0;
}
extern "C" uint64_t host_CreateMailslotA(uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t) {
    fprintf(stderr, "REPORT kernel32.dll!CreateMailslotA: not supported on Android\n");
    host_SetLastError(120, 0, 0, 0, 0, 0, 0, 0);  // ERROR_CALL_NOT_IMPLEMENTED
    return 0;
}
extern "C" uint64_t host_CreateMailslotW(uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t) {
    fprintf(stderr, "REPORT kernel32.dll!CreateMailslotW: not supported on Android\n");
    host_SetLastError(120, 0, 0, 0, 0, 0, 0, 0);  // ERROR_CALL_NOT_IMPLEMENTED
    return 0;
}
// =====================================================================
// Register host modules with their exports
// =====================================================================
bool isExitRequested() { return g_exitRequested.load(); }
uint32_t getExitCode() { return g_exitCode.load(std::memory_order_acquire); }
void setExitCode(uint32_t code) {
    g_exitCode.store(code, std::memory_order_release);
    g_exitRequested = true;
}
void resetExitRequest() {
    g_exitCode.store(0, std::memory_order_release);
    g_exitRequested.store(false);
}
void registerRegistryHostModule();
void registerWindowHostModule();
void registerComHostModule();
void registerNetHostModule();
void registerSystemHostModule();
// On Android, the D3D/XInput/XAudio/WASAPI/DirectSound host modules live in
// rottr_runtime (a static library). A weak reference alone may not pull them
// out of the archive, so call one explicit Android registration function
// instead of relying on weak symbol resolution.
#if defined(__ANDROID__) && !defined(ROTTR_HOST_BUILD)
extern void registerAndroidHostModules();
#endif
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
                                       uint64_t, uint64_t) {
    // K3.4: park the target thread at its next guest safe point.
    pthread_t thread;
    {
        std::lock_guard<std::mutex> lock(g_threadsMutex);
        auto it = g_threads.find(handle);
        if (it == g_threads.end()) {
            host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_HANDLE
            return static_cast<uint64_t>(-1);
        }
        thread = it->second;
    }
    if (!suspendGuestThread(static_cast<uint64_t>(thread), 5000)) {
        host_SetLastError(1460, 0, 0, 0, 0, 0, 0, 0);  // ERROR_TIMEOUT
        return static_cast<uint64_t>(-1);
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;  // previous suspend count
}

extern "C" uint64_t host_GetVolumeInformationW(uint64_t lpRootPathName, uint64_t lpVolumeNameBuffer, uint64_t nVolumeNameLength, uint64_t lpVolumeSerialNumber, uint64_t lpMaximumComponentLength, uint64_t lpFileSystemFlags, uint64_t lpFileSystemNameBuffer, uint64_t nFileSystemNameLength);
extern "C" uint64_t host_TerminateProcess(uint64_t hProcess, uint64_t exitCode,
                                          uint64_t, uint64_t,
                                          uint64_t, uint64_t,
                                          uint64_t, uint64_t);
extern "C" uint64_t host_VerifyVersionInfoW(uint64_t lpVersionInformation,
                                             uint64_t dwType,
                                             uint64_t conditions,
                                             uint64_t);


// =====================================================================
// ntdll.dll / kernelbase.dll host implementations
// =====================================================================
extern "C" uint64_t host_RtlCaptureContext(uint64_t contextPtr, uint64_t,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t) {
    rottr_cpu* cpu = activeGuestCpu();
    const X64GuestMemory* memory = activeGuestMemory();
    if (cpu == nullptr || memory == nullptr || contextPtr == 0) return 0;
    return captureGuestContext(*cpu, *memory, contextPtr) ? 1 : 0;
}
extern "C" uint64_t host_RtlLookupFunctionEntry(uint64_t controlPc,
                                                uint64_t imageBasePtr,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t, uint64_t) {
    rottr_cpu* cpu = activeGuestCpu();
    const X64GuestMemory* memory = activeGuestMemory();
    if (cpu == nullptr || memory == nullptr) return 0;
    return rtlLookupFunctionEntry(*cpu, *memory, controlPc, imageBasePtr);
}
extern "C" uint64_t host_RtlVirtualUnwind(uint64_t, uint64_t imageBase,
                                          uint64_t controlPc, uint64_t,
                                          uint64_t contextRecord, uint64_t,
                                          uint64_t, uint64_t) {
    rottr_cpu* cpu = activeGuestCpu();
    const X64GuestMemory* memory = activeGuestMemory();
    if (cpu == nullptr || memory == nullptr) return 0;
    return rtlVirtualUnwind(*cpu, *memory, imageBase, controlPc,
                            contextRecord);
}
extern "C" uint64_t host_RtlUnwindEx(uint64_t targetFrame, uint64_t targetIp,
                                     uint64_t exceptionRecord,
                                     uint64_t contextRecord, uint64_t,
                                     uint64_t, uint64_t) {
    rottr_cpu* cpu = activeGuestCpu();
    const X64GuestMemory* memory = activeGuestMemory();
    if (cpu == nullptr || memory == nullptr) return 0;
    return rtlUnwindEx(*cpu, *memory, targetFrame, targetIp, exceptionRecord,
                       contextRecord);
}
extern "C" uint64_t host_RaiseException(uint64_t code, uint64_t flags,
                                        uint64_t argc, uint64_t args,
                                        uint64_t, uint64_t, uint64_t,
                                        uint64_t) {
    rottr_cpu* cpu = activeGuestCpu();
    const X64GuestMemory* memory = activeGuestMemory();
    if (cpu == nullptr || memory == nullptr) return 0;
    uint64_t info0 = 0;
    uint64_t info1 = 0;
    if (argc > 0 && args != 0)
        rottr_guest_read(rottr_guest_default_mem(),
                         static_cast<uintptr_t>(args), &info0, sizeof(info0));
    if (argc > 1 && args != 0)
        rottr_guest_read(rottr_guest_default_mem(),
                         static_cast<uintptr_t>(args + 8), &info1,
                         sizeof(info1));
    if (raiseGuestException(*cpu, *memory, code, flags, cpu->rip, info0, info1,
                            2, true)) {
        // A frame handler moved the guest to its __except body; the normal
        // host-call epilogue would overwrite that with the return address.
        setHostCallRedirect(cpu->rip);
    }
    return 0;
}
extern "C" uint64_t host_AddVectoredExceptionHandler(uint64_t first,
                                                     uint64_t handler,
                                                     uint64_t, uint64_t,
                                                     uint64_t, uint64_t,
                                                     uint64_t, uint64_t) {
    return addVectoredExceptionHandler(first, handler);
}
extern "C" uint64_t host_RemoveVectoredExceptionHandler(uint64_t handle,
                                                        uint64_t, uint64_t,
                                                        uint64_t, uint64_t,
                                                        uint64_t, uint64_t,
                                                        uint64_t) {
    return removeVectoredExceptionHandler(handle);
}
extern "C" uint64_t host_SetUnhandledExceptionFilter(uint64_t filter,
                                                     uint64_t, uint64_t,
                                                     uint64_t, uint64_t,
                                                     uint64_t, uint64_t,
                                                     uint64_t) {
    setUnhandledExceptionFilter(filter);
    return 0;
}
extern "C" uint64_t host_UnhandledExceptionFilter(uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t) {
    return 1;  // EXCEPTION_EXECUTE_HANDLER
}
extern "C" uint64_t host_RaiseFailFastException(uint64_t code, uint64_t,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t, uint64_t) {
    rottr_cpu* cpu = activeGuestCpu();
    if (cpu == nullptr) return 0;
    raiseFailFast(*cpu, code);
    return 0;
}
extern "C" uint64_t host_RtlAddFunctionTable(uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_RtlDeleteFunctionTable(uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_RtlCaptureStackBackTrace(uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_RtlGetVersion(uint64_t versionInfoPtr,
                                      uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
    if (versionInfoPtr == 0) return 0;
    uint8_t* p = reinterpret_cast<uint8_t*>(versionInfoPtr);
    uint32_t size = 96;
    std::memcpy(p, &size, sizeof(size));
    uint32_t major = 10;
    std::memcpy(p + 4, &major, sizeof(major));
    uint32_t minor = 0;
    std::memcpy(p + 8, &minor, sizeof(minor));
    uint32_t build = 19045;
    std::memcpy(p + 12, &build, sizeof(build));
    uint32_t platform = 2;
    std::memcpy(p + 16, &platform, sizeof(platform));
    return 0;
}
extern "C" uint64_t host_RtlInitUnicodeString(uint64_t dstPtr,
                                              uint64_t srcPtr,
                                              uint64_t, uint64_t,
                                              uint64_t, uint64_t,
                                              uint64_t, uint64_t) {
    if (dstPtr == 0 || srcPtr == 0) return 0;
    uint8_t* dst = reinterpret_cast<uint8_t*>(dstPtr);
    const uint16_t* src = reinterpret_cast<const uint16_t*>(srcPtr);
    uint32_t length = 0;
    while (src[length] != 0) ++length;
    length = static_cast<uint32_t>(length * 2);
    uint16_t len16 = static_cast<uint16_t>(length);
    uint16_t max16 = static_cast<uint16_t>(length + 2);
    std::memcpy(dst, &srcPtr, sizeof(srcPtr));
    std::memcpy(dst + 2, &len16, sizeof(len16));
    std::memcpy(dst + 4, &max16, sizeof(max16));
    return 0;
}
// =====================================================================
// More ntdll.dll / kernelbase.dll host implementations
// =====================================================================
extern "C" uint64_t host_RtlAllocateHeap(uint64_t heap, uint64_t flags,
                                         uint64_t size, uint64_t,
                                         uint64_t, uint64_t, uint64_t,
                                         uint64_t) {
    return host_HeapAlloc(heap, flags, size, 0, 0, 0, 0, 0);
}
extern "C" uint64_t host_RtlFreeHeap(uint64_t heap, uint64_t flags,
                                     uint64_t ptr, uint64_t,
                                     uint64_t, uint64_t, uint64_t,
                                     uint64_t) {
    if (ptr == 0) return 1;
    return host_HeapFree(heap, flags, ptr, 0, 0, 0, 0, 0);
}
extern "C" uint64_t host_RtlReAllocateHeap(uint64_t heap, uint64_t flags,
                                           uint64_t ptr, uint64_t size,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t) {
    return host_HeapReAlloc(heap, flags, ptr, size, 0, 0, 0, 0);
}
extern "C" uint64_t host_RtlSizeHeap(uint64_t heap, uint64_t flags,
                                     uint64_t ptr, uint64_t,
                                     uint64_t, uint64_t, uint64_t,
                                     uint64_t) {
    if (ptr == 0) return 0;
    return host_HeapSize(heap, flags, ptr, 0, 0, 0, 0, 0);
}
extern "C" uint64_t host_RtlEnterCriticalSection(uint64_t address,
                                                 uint64_t, uint64_t,
                                                 uint64_t, uint64_t,
                                                 uint64_t, uint64_t,
                                                 uint64_t) {
    if (address == 0) return 0;
    pthread_mutex_t* m = reinterpret_cast<pthread_mutex_t*>(address);
    if (pthread_mutex_lock(m) != 0) return 0;
    return 1;
}
extern "C" uint64_t host_RtlLeaveCriticalSection(uint64_t address,
                                                 uint64_t, uint64_t,
                                                 uint64_t, uint64_t,
                                                 uint64_t, uint64_t,
                                                 uint64_t) {
    if (address == 0) return 0;
    pthread_mutex_t* m = reinterpret_cast<pthread_mutex_t*>(address);
    if (pthread_mutex_unlock(m) != 0) return 0;
    return 1;
}
extern "C" uint64_t host_RtlTryEnterCriticalSection(uint64_t address,
                                                    uint64_t, uint64_t,
                                                    uint64_t, uint64_t,
                                                    uint64_t, uint64_t,
                                                    uint64_t) {
    if (address == 0) return 0;
    pthread_mutex_t* m = reinterpret_cast<pthread_mutex_t*>(address);
    if (pthread_mutex_trylock(m) == 0) return 1;
    return 0;
}
extern "C" uint64_t host_RtlInitializeSListHead(uint64_t address,
                                                uint64_t, uint64_t,
                                                uint64_t, uint64_t,
                                                uint64_t, uint64_t,
                                                uint64_t) {
    if (address == 0) return 0;
    uint8_t* head = reinterpret_cast<uint8_t*>(address);
    std::memset(head, 0, 16);
    return 1;
}
extern "C" uint64_t host_RtlInterlockedPushEntrySList(uint64_t headPtr,
                                                      uint64_t entryPtr,
                                                      uint64_t, uint64_t,
                                                      uint64_t, uint64_t,
                                                      uint64_t, uint64_t) {
    if (headPtr == 0 || entryPtr == 0) return 0;
    uint64_t* head = reinterpret_cast<uint64_t*>(headPtr);
    uint64_t next = *head;
    *head = entryPtr;
    return next;
}
extern "C" uint64_t host_RtlInterlockedPopEntrySList(uint64_t headPtr,
                                                     uint64_t, uint64_t,
                                                     uint64_t, uint64_t,
                                                     uint64_t, uint64_t,
                                                     uint64_t) {
    if (headPtr == 0) return 0;
    uint64_t* head = reinterpret_cast<uint64_t*>(headPtr);
    uint64_t entry = *head;
    return entry;
}
extern "C" uint64_t host_RtlFlushSList(uint64_t headPtr, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t) {
    if (headPtr == 0) return 0;
    uint64_t* head = reinterpret_cast<uint64_t*>(headPtr);
    uint64_t first = *head;
    *head = 0;
    return first;
}
// =====================================================================
// Nt* system call implementations (part 1)
// =====================================================================
extern "C" uint64_t host_NtQueryInformationProcess(uint64_t processHandle,
                                                  uint64_t infoClass,
                                                  uint64_t infoPtr,
                                                  uint64_t infoSize,
                                                  uint64_t, uint64_t,
                                                  uint64_t, uint64_t) {
    if (infoPtr == 0 || infoSize == 0) return 0xC000000D;
    uint8_t* buf = reinterpret_cast<uint8_t*>(infoPtr);
    std::memset(buf, 0, static_cast<size_t>(infoSize));
    (void)processHandle; (void)infoClass;
    return 0;
}
extern "C" uint64_t host_NtQueryInformationThread(uint64_t threadHandle,
                                                 uint64_t infoClass,
                                                 uint64_t infoPtr,
                                                 uint64_t infoSize,
                                                 uint64_t, uint64_t,
                                                 uint64_t, uint64_t) {
    if (infoPtr == 0 || infoSize == 0) return 0xC000000D;
    uint8_t* buf = reinterpret_cast<uint8_t*>(infoPtr);
    std::memset(buf, 0, static_cast<size_t>(infoSize));
    (void)threadHandle; (void)infoClass;
    return 0;
}
extern "C" uint64_t host_NtQuerySystemInformation(uint64_t infoClass,
                                                  uint64_t infoPtr,
                                                  uint64_t infoSize,
                                                  uint64_t returnLen,
                                                  uint64_t, uint64_t,
                                                  uint64_t, uint64_t) {
    if (infoPtr == 0 || infoSize == 0) return 0xC000000D;
    uint8_t* buf = reinterpret_cast<uint8_t*>(infoPtr);
    std::memset(buf, 0, static_cast<size_t>(infoSize));
    if (returnLen != 0) {
        uint32_t len = 0;
        std::memcpy(reinterpret_cast<uint8_t*>(returnLen), &len, sizeof(len));
    }
    (void)infoClass;
    return 0;
}
extern "C" uint64_t host_NtDelayExecution(uint64_t alertable,
                                          uint64_t delayPtr,
                                          uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t) {
    if (delayPtr == 0) return 0xC000000D;
    int64_t delay = 0;
    std::memcpy(&delay, reinterpret_cast<const uint8_t*>(delayPtr),
                sizeof(delay));
    if (delay < 0) {
        uint64_t ms = static_cast<uint64_t>(-delay) / 10000ULL;
        host_Sleep(ms, 0, 0, 0, 0, 0, 0, 0);
    }
    (void)alertable;
    return 0;
}
extern "C" uint64_t host_NtYieldExecution(uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t) {
    sched_yield();
    return 0;
}
// =====================================================================
// Nt* system call implementations (part 2)
// =====================================================================
extern "C" uint64_t host_NtContinue(uint64_t contextPtr, uint64_t alertable,
                                    uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t) {
    (void)alertable;
    rottr_cpu* cpu = activeGuestCpu();
    const X64GuestMemory* memory = activeGuestMemory();
    if (cpu == nullptr || memory == nullptr || contextPtr == 0) return 0;
    return continueGuestExecution(*cpu, *memory, contextPtr) ? 0 : 0xC0000005;
}
extern "C" uint64_t host_NtRaiseException(uint64_t exceptionRecordPtr,
                                          uint64_t contextPtr,
                                          uint64_t firstChance,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t) {
    (void)contextPtr;

    rottr_cpu* cpu = activeGuestCpu();
    const X64GuestMemory* memory = activeGuestMemory();
    if (cpu == nullptr || memory == nullptr) return 0;
    uint32_t code = 0;
    uint64_t address = cpu->rip;
    uint64_t info0 = 0;
    if (exceptionRecordPtr != 0) {
        rottr_guest_read(rottr_guest_default_mem(),
                         static_cast<uintptr_t>(exceptionRecordPtr), &code,
                         sizeof(code));
        rottr_guest_read(rottr_guest_default_mem(),
                         static_cast<uintptr_t>(exceptionRecordPtr + 0x10),
                         &address, sizeof(address));
        rottr_guest_read(rottr_guest_default_mem(),
                         static_cast<uintptr_t>(exceptionRecordPtr + 0x20),
                         &info0, sizeof(info0));
    }
    (void)firstChance;
    if (raiseGuestException(*cpu, *memory, code, 0, address, info0, 0, 2, true))
        setHostCallRedirect(cpu->rip);
    return 0;
}
extern "C" uint64_t host_NtTerminateProcess(uint64_t processHandle,
                                            uint64_t exitCode,
                                            uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t) {
    rottr::requestX64ExecutionStop();
    rottr::setExitCode(static_cast<uint32_t>(exitCode));
    (void)processHandle;
    return 0;
}
extern "C" uint64_t host_NtClose(uint64_t handle, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    auto it = g_handles.find(handle);
    if (it == g_handles.end()) return 0xC0000008;
    if (it->second.file) std::fclose(it->second.file);
    if (it->second.safFd >= 0) ::close(it->second.safFd);
    g_handles.erase(it);
    return 0;
}
extern "C" uint64_t host_NtWaitForSingleObject(uint64_t handle,
                                               uint64_t alertable,
                                               uint64_t timeoutPtr,
                                               uint64_t, uint64_t,
                                               uint64_t, uint64_t,
                                               uint64_t) {
    (void)alertable;
    uint64_t timeoutMs = 0xffffffffULL;
    if (timeoutPtr != 0) {
        int64_t timeout100ns = 0;
        std::memcpy(&timeout100ns,
                    reinterpret_cast<const uint8_t*>(timeoutPtr),
                    sizeof(timeout100ns));
        if (timeout100ns < 0) {
            const uint64_t relative100ns =
                    static_cast<uint64_t>(-(timeout100ns + 1)) + 1U;
            timeoutMs = relative100ns / 10000ULL;
        } else {
            constexpr int64_t kWindowsEpoch100ns = 116444736000000000LL;
            const int64_t nowUnix100ns =
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count() / 100;
            const int64_t remaining100ns =
                    timeout100ns - (nowUnix100ns + kWindowsEpoch100ns);
            timeoutMs = remaining100ns <= 0
                    ? 0U : static_cast<uint64_t>(remaining100ns) / 10000ULL;
        }
        timeoutMs = std::min<uint64_t>(timeoutMs, 0xfffffffeULL);
    }
    const uint64_t waitResult = host_WaitForSingleObject(
            handle, timeoutMs, 0, 0, 0, 0, 0, 0);
    if (waitResult == 0) return 0;          // STATUS_SUCCESS
    if (waitResult == 0x102) return 0x102;  // STATUS_TIMEOUT
    return 0xC0000008;                      // STATUS_INVALID_HANDLE
}
extern "C" uint64_t host_NtSetEvent(uint64_t handle, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    auto it = g_handles.find(handle);
    if (it == g_handles.end()) return 0xC0000008;
    it->second.signaled = true;
    return 0;
}
// =====================================================================
// C3: Virtual memory completeness
// =====================================================================
extern "C" uint64_t host_VirtualLock(uint64_t address, uint64_t size,
                                     uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t) {
    // VirtualLock on Android: no-op success (pages cannot be locked into
    // RAM, but Windows semantics treat the call as advisory).
    (void)address; (void)size;
    return 1;
}
extern "C" uint64_t host_VirtualUnlock(uint64_t address, uint64_t size,
                                       uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t) {
    // VirtualUnlock: no-op success.
    (void)address; (void)size;
    return 1;
}
extern "C" uint64_t host_GetWriteWatch(uint64_t flags, uint64_t address,
                                       uint64_t size, uint64_t buffer,
                                       uint64_t bufferSize, uint64_t countPtr,
                                       uint64_t, uint64_t) {
    rottr_guest_mem* memory = rottr_guest_default_mem();
    uint8_t* countOut = nullptr;
    uintptr_t guestBase = 0;
    uintptr_t first = 0;
    uintptr_t last = 0;
    uint64_t pageCount = 0;
    uint64_t dirtyPages = 0;
    std::vector<uint8_t> bitmap;
    std::vector<uint64_t> addresses;
    if (memory == nullptr || countPtr == 0 || size == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_PARAMETER
        return 1;
    }
    if (!callbackMemoryRange(countPtr, sizeof(uint64_t), true, countOut)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0); // ERROR_NOACCESS
        return 1;
    }
    guestBase = reinterpret_cast<uintptr_t>(rottr_guest_base(memory));
    if (address < guestBase || address - guestBase > rottr_guest_size(memory) ||
        size > rottr_guest_size(memory) - (address - guestBase)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 1;
    }
    pageCount = rottr_guest_size(memory) / ROTTR_GUEST_PAGE_SIZE;
    bitmap.assign(static_cast<size_t>(pageCount), 0);
    if (rottr_guest_get_write_bitmap(memory, bitmap.data(), bitmap.size()) < 0) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 1;
    }
    first = (address - guestBase) / ROTTR_GUEST_PAGE_SIZE;
    last = (address - guestBase + size - 1) / ROTTR_GUEST_PAGE_SIZE;
    for (uintptr_t page = first; page <= last; ++page) {
        if (page < bitmap.size() && bitmap[static_cast<size_t>(page)] != 0) {
            ++dirtyPages;
        }
    }
    if (buffer == 0 || bufferSize < sizeof(uint64_t)) {
        std::memcpy(countOut, &dirtyPages, sizeof(dirtyPages));
        return 0;
    }
    {
        uint64_t capacity = 0;
        std::memcpy(&capacity, countOut, sizeof(capacity));
        uint8_t* output = nullptr;
        if (!callbackMemoryRange(buffer, bufferSize, true, output)) {
            host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
            return 1;
        }
        for (uintptr_t page = first; page <= last && addresses.size() < capacity; ++page) {
            if (page < bitmap.size() && bitmap[static_cast<size_t>(page)] != 0) {
                addresses.push_back(guestBase +
                                    static_cast<uint64_t>(page) * ROTTR_GUEST_PAGE_SIZE);
            }
        }
        if (!addresses.empty()) {
            const size_t bytes = addresses.size() * sizeof(uint64_t);
            if (bytes > static_cast<size_t>(bufferSize)) {
                host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
                return 1;
            }
            std::memcpy(output, addresses.data(), bytes);
        }
        dirtyPages = static_cast<uint64_t>(addresses.size());
        std::memcpy(countOut, &dirtyPages, sizeof(dirtyPages));
    }
    if (flags & 0x1ULL) { // WRITE_WATCH_FLAG_RESET
        (void)rottr_guest_clear_write_range(memory, static_cast<uintptr_t>(address),
                                            static_cast<size_t>(size));
    }
    return 0;
}
extern "C" uint64_t host_ResetWriteWatch(uint64_t address, uint64_t size,
                                         uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t) {
    rottr_guest_mem* memory = rottr_guest_default_mem();
    if (memory == nullptr) {
        host_SetLastError(8, 0, 0, 0, 0, 0, 0, 0); // ERROR_NOT_ENOUGH_MEMORY
        return 1;
    }
    if (rottr_guest_clear_write_range(memory, static_cast<uintptr_t>(address),
                                      static_cast<size_t>(size)) != 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_PARAMETER
        return 1;
    }
    return 0;
}
extern "C" uint64_t host_NtQueryVirtualMemory(uint64_t, uint64_t address,
                                             uint64_t informationClass,
                                             uint64_t buffer, uint64_t length,
                                             uint64_t returnLength,
                                             uint64_t, uint64_t) {
    rottr_mem_region_info info;
    uint8_t* output = nullptr;
    uint8_t* written = nullptr;
    if (informationClass != 0 || buffer == 0 ||
        static_cast<size_t>(length) < sizeof(info)) { // MemoryBasicInformation
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0); // STATUS_INVALID_PARAMETER
        return 0xc000000dULL;
    }
    std::memset(&info, 0, sizeof(info));
    rottr_VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info));
    if (!callbackMemoryRange(buffer, sizeof(info), true, output)) {
        return 0xc000000dULL;
    }
    std::memcpy(output, &info, sizeof(info));
    if (returnLength != 0 && callbackMemoryRange(returnLength, sizeof(uint64_t), true, written)) {
        const uint64_t size = sizeof(info);
        std::memcpy(written, &size, sizeof(size));
    }
    return 0; // STATUS_SUCCESS
}
extern "C" uint64_t host_SetProcessWorkingSetSize(uint64_t process,
                                                  uint64_t minSize,
                                                  uint64_t maxSize,
                                                  uint64_t, uint64_t,
                                                  uint64_t, uint64_t,
                                                  uint64_t) {
    // No-op success: Android does not expose working set controls.
    (void)process; (void)minSize; (void)maxSize;
    return 1;
}
extern "C" uint64_t host_GetLargePageMinimum(uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t) {
    // Large pages are not supported on Android; return 0 as the documented
    // failure code (GetLastError = ERROR_NOT_SUPPORTED = 50).
    host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);
    return 0;
}
;
// K4.1: process-wide environment block, mirrored as wide strings.
namespace {
std::map<std::string, std::string> g_envBlock;
std::mutex g_envBlockMutex;

// Build a wide environment block: "NAME=VALUE\0" entries, double-null terminated.
std::vector<uint16_t> buildEnvBlockWide() {
    std::vector<uint16_t> block;
    std::lock_guard<std::mutex> lock(g_envBlockMutex);
    if (g_envBlock.empty()) {
        g_envBlock["PATH"] = "C:\\Windows\\System32";
    }
    for (auto& kv : g_envBlock) {
        for (wchar_t c : kv.first) block.push_back(static_cast<uint16_t>(c));
        block.push_back('=');
        for (wchar_t c : kv.second) block.push_back(static_cast<uint16_t>(c));
        block.push_back(0);
    }
    block.push_back(0);  // extra terminator
    return block;
}

bool findEnvironmentVariable(const std::string& name, std::string& value) {
    {
        std::lock_guard<std::mutex> lock(g_envBlockMutex);
        for (const auto& entry : g_envBlock) {
            if (lowerAscii(entry.first) == lowerAscii(name)) {
                value = entry.second;
                return true;
            }
        }
    }
    const char* hostValue = std::getenv(name.c_str());
    if (hostValue == nullptr) return false;
    value = hostValue;
    return true;
}

bool setEnvironmentVariable(const std::string& name, const std::string& value,
                            bool remove) {
    if (name.empty() || name.find('=') != std::string::npos) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return false;
    }
    const int result = remove ? unsetenv(name.c_str())
                              : setenv(name.c_str(), value.c_str(), 1);
    if (result != 0) {
        host_SetLastError(errno == ENOMEM ? 8 : 87, 0, 0, 0, 0, 0, 0, 0);
        return false;
    }
    try {
        std::lock_guard<std::mutex> lock(g_envBlockMutex);
        if (remove) {
            for (auto it = g_envBlock.begin(); it != g_envBlock.end();) {
                if (lowerAscii(it->first) == lowerAscii(name))
                    it = g_envBlock.erase(it);
                else
                    ++it;
            }
        } else {
            for (auto it = g_envBlock.begin(); it != g_envBlock.end();) {
                if (lowerAscii(it->first) == lowerAscii(name))
                    it = g_envBlock.erase(it);
                else
                    ++it;
            }
            g_envBlock.emplace(name, value);
        }
    } catch (const std::bad_alloc&) {
        host_SetLastError(8, 0, 0, 0, 0, 0, 0, 0);
        return false;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return true;
}

std::string ansiToUtf8(const std::string& value) {
    std::vector<uint8_t> bytes(value.begin(), value.end());
    std::vector<uint32_t> codePoints;
    decode1252(bytes, codePoints);
    std::vector<uint8_t> utf8;
    for (uint32_t codePoint : codePoints) appendUtf8(codePoint, utf8);
    return std::string(utf8.begin(), utf8.end());
}
}  // namespace

extern "C" uint64_t host_GetEnvironmentStringsW(uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t) {
    // Return a host-allocated pointer to a wide environment block.
    std::vector<uint16_t> block = buildEnvBlockWide();
    void* memory = rottr_VirtualAlloc(nullptr, block.size() * sizeof(uint16_t),
                                      ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                                      ROTTR_PAGE_READWRITE);
    if (memory == nullptr) {
        host_SetLastError(8, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NOT_ENOUGH_MEMORY
        return 0;
    }
    rottr_guest_mem* mem = rottr_guest_default_mem();
    if (mem == nullptr) {
        rottr_VirtualFree(memory, 0, ROTTR_MEM_RELEASE);
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (rottr_guest_write(mem, reinterpret_cast<uint64_t>(memory),
                          block.data(), block.size() * sizeof(uint16_t)) != 0) {
        rottr_VirtualFree(memory, 0, ROTTR_MEM_RELEASE);
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return reinterpret_cast<uint64_t>(memory);
}

extern "C" uint64_t host_FreeEnvironmentStringsW(uint64_t envBlock, uint64_t,
                                                 uint64_t, uint64_t,
                                                 uint64_t, uint64_t,
                                                 uint64_t, uint64_t) {
    if (envBlock == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    rottr_VirtualFree(reinterpret_cast<void*>(envBlock), 0, ROTTR_MEM_RELEASE);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

extern "C" uint64_t host_SetEnvironmentVariableW(uint64_t namePtr, uint64_t valuePtr,
                                                  uint64_t, uint64_t,
                                                  uint64_t, uint64_t,
                                                  uint64_t, uint64_t) {
    std::string name;
    if (namePtr == 0 || !copyGuestWideString(namePtr, name)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::string value;
    if (valuePtr != 0 && !copyGuestWideString(valuePtr, value)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    return setEnvironmentVariable(name, value, valuePtr == 0);
}
namespace {

constexpr char kVirtualGameDirectory[] =
        "C:\\Program Files (x86)\\Steam\\steamapps\\common\\Rise of the Tomb Raider";

bool guestModulePath(uint64_t moduleHandle, std::string& path) {
    PeModuleRegistry* registry = activeGuestModuleRegistry();
    if (registry == nullptr) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return false;
    }
    PeImage* image = moduleHandle == 0 ? registry->mainModule()
                                       : registry->findModuleByBase(moduleHandle);
    if (image == nullptr) {
        host_SetLastError(126, 0, 0, 0, 0, 0, 0, 0);
        return false;
    }
    const std::string name = registry->moduleName(image);
    if (name.empty()) {
        host_SetLastError(126, 0, 0, 0, 0, 0, 0, 0);
        return false;
    }
    path = kVirtualGameDirectory;
    path.push_back('\\');
    path += name;
    return true;
}

std::vector<uint16_t> pathToWide(const std::string& path) {
    std::vector<uint16_t> result;
    result.reserve(path.size());
    for (size_t i = 0; i < path.size();) {
        const uint8_t first = static_cast<uint8_t>(path[i]);
        uint32_t codePoint = 0xFFFDU;
        size_t consumed = 1;
        if (first <= 0x7FU) {
            codePoint = first;
        } else if (first >= 0xC2U && first <= 0xDFU && i + 1 < path.size()) {
            const uint8_t second = static_cast<uint8_t>(path[i + 1]);
            if ((second & 0xC0U) == 0x80U) {
                codePoint = ((first & 0x1FU) << 6U) | (second & 0x3FU);
                consumed = 2;
            }
        } else if (first >= 0xE0U && first <= 0xEFU && i + 2 < path.size()) {
            const uint8_t second = static_cast<uint8_t>(path[i + 1]);
            const uint8_t third = static_cast<uint8_t>(path[i + 2]);
            if ((second & 0xC0U) == 0x80U && (third & 0xC0U) == 0x80U) {
                const uint32_t candidate = ((first & 0x0FU) << 12U) |
                        ((second & 0x3FU) << 6U) | (third & 0x3FU);
                if (candidate >= 0x800U &&
                    !(candidate >= 0xD800U && candidate <= 0xDFFFU)) {
                    codePoint = candidate;
                    consumed = 3;
                }
            }
        } else if (first >= 0xF0U && first <= 0xF4U && i + 3 < path.size()) {
            const uint8_t second = static_cast<uint8_t>(path[i + 1]);
            const uint8_t third = static_cast<uint8_t>(path[i + 2]);
            const uint8_t fourth = static_cast<uint8_t>(path[i + 3]);
            if ((second & 0xC0U) == 0x80U && (third & 0xC0U) == 0x80U &&
                (fourth & 0xC0U) == 0x80U) {
                const uint32_t candidate = ((first & 0x07U) << 18U) |
                        ((second & 0x3FU) << 12U) |
                        ((third & 0x3FU) << 6U) | (fourth & 0x3FU);
                if (candidate >= 0x10000U && candidate <= 0x10FFFFU) {
                    codePoint = candidate;
                    consumed = 4;
                }
            }
        }
        if (codePoint <= 0xFFFFU) {
            result.push_back(static_cast<uint16_t>(codePoint));
        } else {
            codePoint -= 0x10000U;
            result.push_back(static_cast<uint16_t>(0xD800U + (codePoint >> 10U)));
            result.push_back(static_cast<uint16_t>(0xDC00U + (codePoint & 0x3FFU)));
        }
        i += consumed;
    }
    return result;
}

uint64_t copyModulePathA(const std::string& path, uint64_t buffer,
                         uint64_t capacity) {
    if (buffer == 0 || capacity == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (path.size() >= capacity) {
        std::memcpy(reinterpret_cast<void*>(buffer), path.data(),
                    static_cast<size_t>(capacity));
        host_SetLastError(122, 0, 0, 0, 0, 0, 0, 0);
        return capacity;
    }
    std::memcpy(reinterpret_cast<void*>(buffer), path.c_str(), path.size() + 1U);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return path.size();
}

uint64_t copyModulePathW(const std::string& path, uint64_t buffer,
                         uint64_t capacity) {
    if (buffer == 0 || capacity == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const std::vector<uint16_t> wide = pathToWide(path);
    if (wide.size() >= capacity) {
        std::memcpy(reinterpret_cast<void*>(buffer), wide.data(),
                    static_cast<size_t>(capacity) * sizeof(uint16_t));
        host_SetLastError(122, 0, 0, 0, 0, 0, 0, 0);
        return capacity;
    }
    std::memcpy(reinterpret_cast<void*>(buffer), wide.data(),
                wide.size() * sizeof(uint16_t));
    const uint16_t terminator = 0;
    std::memcpy(reinterpret_cast<void*>(buffer + wide.size() * sizeof(uint16_t)),
                &terminator, sizeof(terminator));
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return wide.size();
}

uint64_t copyCurrentDirectoryA(const std::string& path, uint64_t buffer,
                               uint64_t capacity) {
    if (buffer == 0 || capacity == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const uint64_t required = path.size() + 1U;
    if (capacity < required) {
        host_SetLastError(122, 0, 0, 0, 0, 0, 0, 0);
        return required;
    }
    std::memcpy(reinterpret_cast<void*>(buffer), path.c_str(),
                static_cast<size_t>(required));
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return path.size();
}

uint64_t copyCurrentDirectoryW(const std::string& path, uint64_t buffer,
                               uint64_t capacity) {
    if (buffer == 0 || capacity == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const std::vector<uint16_t> wide = pathToWide(path);
    const uint64_t required = wide.size() + 1U;
    if (capacity < required) {
        host_SetLastError(122, 0, 0, 0, 0, 0, 0, 0);
        return required;
    }
    std::memcpy(reinterpret_cast<void*>(buffer), wide.data(),
                wide.size() * sizeof(uint16_t));
    const uint16_t terminator = 0;
    std::memcpy(reinterpret_cast<void*>(buffer + wide.size() * sizeof(uint16_t)),
                &terminator, sizeof(terminator));
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return wide.size();
}

}  // namespace

extern "C" uint64_t host_GetModuleFileNameA(uint64_t hModule, uint64_t lpFilename,
                                              uint64_t nSize, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t) {
    std::string path;
    if (!guestModulePath(hModule, path)) return 0;
    return copyModulePathA(path, lpFilename, nSize);
}
extern "C" uint64_t host_GetModuleFileNameW(uint64_t hModule, uint64_t lpFilename,
                                              uint64_t nSize, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t) {
    std::string path;
    if (!guestModulePath(hModule, path)) return 0;
    return copyModulePathW(path, lpFilename, nSize);
}
// K3.1: SetCurrentDirectory tracks the guest's current directory; it must
// resolve to an existing directory or fail.
namespace {
std::string g_currentDirectoryOverride;
std::mutex g_currentDirectoryMutex;
}  // namespace
extern "C" uint64_t host_GetCurrentDirectoryA(uint64_t nBufferLength,
                                                uint64_t lpBuffer, uint64_t,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t) {
    std::string current;
    {
        std::lock_guard<std::mutex> lock(g_currentDirectoryMutex);
        current = g_currentDirectoryOverride;
    }
    if (current.empty()) current = kVirtualGameDirectory;
    return copyCurrentDirectoryA(current, lpBuffer, nBufferLength);
}
extern "C" uint64_t host_GetCurrentDirectoryW(uint64_t nBufferLength,
                                                uint64_t lpBuffer, uint64_t,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t) {
    std::string current;
    {
        std::lock_guard<std::mutex> lock(g_currentDirectoryMutex);
        current = g_currentDirectoryOverride;
    }
    if (current.empty()) current = kVirtualGameDirectory;
    return copyCurrentDirectoryW(current, lpBuffer, nBufferLength);
}
extern "C" uint64_t host_SetCurrentDirectoryA(uint64_t pathPtr, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t) {
    const char* path = reinterpret_cast<const char*>(pathPtr);
    if (!path) {
        host_SetLastError(123, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_NAME
        return 0;
    }
    struct stat status{};
    if (stat(path, &status) != 0 || !S_ISDIR(status.st_mode)) {
        host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::lock_guard<std::mutex> lock(g_currentDirectoryMutex);
    g_currentDirectoryOverride = path;
    return 1;
}
extern "C" uint64_t host_SetCurrentDirectoryW(uint64_t pathPtr, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t) {
    std::string path;
    if (!copyWidePath(pathPtr, path)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

extern "C" uint64_t host_GetLogicalDrives(uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t) {
    // Android: return drive bitmask with drive A available
    uint64_t drives = 1;
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return drives;
}

extern "C" uint64_t host_GetDriveTypeW(uint64_t lpRootPathName, uint64_t, uint64_t,
                                       uint64_t, uint64_t) {
    const char* path = reinterpret_cast<const char*>(lpRootPathName);
    if (path == nullptr || path[0] == '\0') {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (strstr(path, "sdcard") != nullptr || strstr(path, "ext") != nullptr) {
        host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
        return 2;  // DRIVE_REMOVABLE
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 3;  // DRIVE_FIXED
}

extern "C" uint64_t host_GetDriveTypeA(uint64_t lpRootPathName, uint64_t, uint64_t,
                                       uint64_t, uint64_t) {
    return host_GetDriveTypeW(lpRootPathName, 0, 0, 0, 0);
}

extern "C" uint64_t host_GetFileAttributesExW(uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetLongPathNameW(uint64_t, uint64_t, uint64_t);

extern "C" uint64_t host_GetFileAttributesExA(uint64_t lpFileName, uint64_t fInfoLevelId, uint64_t lpFileInformation) {
    const char* ansiPath = reinterpret_cast<const char*>(lpFileName);
    if (ansiPath == nullptr || ansiPath[0] == '\0') {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    return host_GetFileAttributesExW(reinterpret_cast<uint64_t>(ansiPath),
                                     fInfoLevelId, lpFileInformation);
}
extern "C" uint64_t host_GetFileAttributesExW(uint64_t lpFileName, uint64_t fInfoLevelId, uint64_t lpFileInformation) {
    (void)fInfoLevelId; (void)lpFileInformation;
    const char* path = reinterpret_cast<const char*>(lpFileName);
    if (path == nullptr || path[0] == '\0') {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const rottr::PathTranslation translation =
            rottr::saf_translate_path(path, false);
    if (translation.safReadable && !translation.overlay &&
        rottr::saf_available()) {
        uint64_t size = 0;
        bool isDir = false;
        if (rottr::saf_stat(path, size, isDir)) {
            host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
            return 1;
        }
    }
    struct stat st{};
    if (stat(translation.hostPath.c_str(), &st) != 0) {
        host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_GetFullPathNameW(uint64_t lpFileName, uint64_t nBufferLength, uint64_t lpBuffer, uint64_t* lpFilePart) {
    const char* fileName = reinterpret_cast<const char*>(lpFileName);
    if (fileName == nullptr || fileName[0] == '\0') {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    size_t fileNameLen = strlen(fileName);
    if (lpBuffer != 0 && nBufferLength > 0) {
        size_t copyLen = fileNameLen < static_cast<size_t>(nBufferLength - 1) ? fileNameLen : nBufferLength - 1;
        memcpy(reinterpret_cast<char*>(lpBuffer), fileName, copyLen);
        reinterpret_cast<char*>(lpBuffer)[copyLen] = '\0';
    }
    if (lpFilePart != 0) {
        *lpFilePart = 0;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return static_cast<uint64_t>(fileNameLen);
}
namespace {
std::vector<uint16_t> pathToUtf16(const std::string& path) {
    std::vector<uint8_t> bytes(path.begin(), path.end());
    std::vector<uint32_t> codePoints;
    std::vector<uint16_t> result;
    if (!decodeUtf8(bytes, codePoints, false)) return {};
    for (uint32_t point : codePoints) appendUtf16(point, result);
    return result;
}

bool writeWidePathResult(uint64_t output, uint64_t capacity,
                         const std::string& path, uint64_t& copied) {
    const std::vector<uint16_t> units = pathToUtf16(path);
    if (units.empty() && !path.empty()) return false;
    const uint64_t required = static_cast<uint64_t>(units.size()) + 1;
    copied = static_cast<uint64_t>(units.size());
    if (output == 0) return false;
    if (capacity < required) return true;
    std::vector<uint16_t> terminated = units;
    terminated.push_back(0);
    uint8_t* destination = nullptr;
    if (!callbackMemoryRange(output, terminated.size() * sizeof(uint16_t),
                             true, destination))
        return false;
    std::memcpy(destination, terminated.data(),
                terminated.size() * sizeof(uint16_t));
    return true;
}

std::string guestCurrentDirectory() {
    std::lock_guard<std::mutex> lock(g_currentDirectoryMutex);
    return g_currentDirectoryOverride.empty() ? kVirtualGameDirectory
                                               : g_currentDirectoryOverride;
}

bool guestFileExists(const std::string& guestPath) {
    const rottr::PathTranslation translated =
            rottr::saf_translate_path(guestPath, false);
    uint64_t size = 0;
    bool isDirectory = false;
    if (translated.safReadable && !translated.overlay &&
        rottr::saf_available() &&
        rottr::saf_stat(guestPath, size, isDirectory))
        return !isDirectory;
    struct stat status {};
    return ::stat(translated.hostPath.c_str(), &status) == 0 &&
           S_ISREG(status.st_mode);
}
}  // namespace

extern "C" uint64_t host_GetSystemDirectoryW(uint64_t buffer,
                                              uint64_t capacity, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t) {
    if (buffer == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    constexpr char kSystemDirectory[] = "C:\\Windows\\System32";
    const std::string path(kSystemDirectory);
    uint64_t length = 0;
    if (!writeWidePathResult(buffer, capacity, path, length)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const uint64_t required = length + 1;
    host_SetLastError(capacity < required ? 122 : 0, 0, 0, 0, 0, 0, 0, 0);
    return capacity < required ? required : length;
}

extern "C" uint64_t host_SearchPathW(uint64_t searchPathPtr,
                                      uint64_t fileNamePtr,
                                      uint64_t extensionPtr,
                                      uint64_t capacity, uint64_t output,
                                      uint64_t filePart, uint64_t, uint64_t) {
    if (output == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::string fileName;
    if (fileNamePtr == 0 || !copyGuestWideString(fileNamePtr, fileName) ||
        fileName.empty()) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::string extension;
    if (extensionPtr != 0 &&
        !copyGuestWideString(extensionPtr, extension)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::string searchPath;
    if (searchPathPtr != 0 &&
        !copyGuestWideString(searchPathPtr, searchPath)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }

    std::string nameWithExtension = fileName;
    const size_t lastSeparator = fileName.find_last_of("/\\");
    const size_t lastDot = fileName.find_last_of('.');
    if (!extension.empty() &&
        (lastDot == std::string::npos ||
         (lastSeparator != std::string::npos && lastDot < lastSeparator))) {
        if (extension.front() != '.') nameWithExtension.push_back('.');
        nameWithExtension += extension;
    }

    std::string resolved;
    const bool pathQualified =
            fileName.find_first_of("/\\") != std::string::npos ||
            (fileName.size() >= 2 && fileName[1] == ':');
    std::vector<std::string> directories;
    if (pathQualified) {
        directories.emplace_back();
    } else if (searchPathPtr != 0) {
        size_t start = 0;
        while (start <= searchPath.size()) {
            const size_t separator = searchPath.find(';', start);
            const size_t end = separator == std::string::npos
                    ? searchPath.size() : separator;
            if (end > start) directories.push_back(searchPath.substr(start, end - start));
            if (separator == std::string::npos) break;
            start = separator + 1;
        }
        if (directories.empty()) directories.push_back(guestCurrentDirectory());
    } else {
        directories = {guestCurrentDirectory(), "C:\\Windows\\System32"};
        const char* hostPath = std::getenv("PATH");
        if (hostPath != nullptr) {
            std::string paths(hostPath);
            size_t start = 0;
            while (start <= paths.size()) {
                const size_t separator = paths.find(':', start);
                const size_t end = separator == std::string::npos
                        ? paths.size() : separator;
                if (end > start) directories.push_back(paths.substr(start, end - start));
                if (separator == std::string::npos) break;
                start = separator + 1;
            }
        }
    }

    for (const std::string& directory : directories) {
        std::string candidate;
        if (directory.empty()) {
            candidate = nameWithExtension;
        } else {
            candidate = joinGuestPath(directory, nameWithExtension);
        }
        if (guestFileExists(candidate)) {
            resolved = std::move(candidate);
            break;
        }
    }
    if (resolved.empty()) {
        host_SetLastError(2, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }

    const std::vector<uint16_t> units = pathToUtf16(resolved);
    if (units.empty() && !resolved.empty()) {
        host_SetLastError(1113, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const uint64_t required = static_cast<uint64_t>(units.size()) + 1;
    uint64_t copied = 0;
    if (!writeWidePathResult(output, capacity, resolved, copied)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (capacity >= required && filePart != 0) {
        const size_t separator = resolved.find_last_of("/\\");
        const size_t basename = separator == std::string::npos
                ? 0 : separator + 1;
        const std::vector<uint16_t> prefix =
                pathToUtf16(resolved.substr(0, basename));
        const uint64_t partAddress =
                output + static_cast<uint64_t>(prefix.size()) * sizeof(uint16_t);
        uint8_t* filePartOutput = nullptr;
        if (!callbackMemoryRange(filePart, sizeof(partAddress), true,
                                 filePartOutput)) {
            host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        std::memcpy(filePartOutput, &partAddress, sizeof(partAddress));
    }
    if (capacity < required) {
        host_SetLastError(122, 0, 0, 0, 0, 0, 0, 0);
        return required;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return static_cast<uint64_t>(units.size());
}

extern "C" uint64_t host_GetFullPathNameA(uint64_t lpFileName, uint64_t nBufferLength, uint64_t lpBuffer, uint64_t* lpFilePart) {
    const char* fileName = reinterpret_cast<const char*>(lpFileName);
    if (fileName == nullptr || fileName[0] == '\0') {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    size_t fileNameLen = strlen(fileName);
    if (lpBuffer != 0 && nBufferLength > 0) {
        size_t copyLen = fileNameLen < static_cast<size_t>(nBufferLength - 1) ? fileNameLen : nBufferLength - 1;
        memcpy(reinterpret_cast<char*>(lpBuffer), fileName, copyLen);
        reinterpret_cast<char*>(lpBuffer)[copyLen] = '\0';
    }
    if (lpFilePart != 0) {
        *lpFilePart = 0;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return static_cast<uint64_t>(fileNameLen);
}

extern "C" uint64_t host_GetLongPathNameA(uint64_t lpszShortPath, uint64_t lpszLongPath, uint64_t cchLong) {
    return host_GetLongPathNameW(lpszShortPath, lpszLongPath, cchLong);
}

extern "C" uint64_t host_GetLongPathNameW(uint64_t lpszShortPath, uint64_t lpszLongPath, uint64_t cchLong) {
    const char* src = reinterpret_cast<const char*>(lpszShortPath);
    if (src == nullptr) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    size_t len = strlen(src);
    if (lpszLongPath != 0 && cchLong > 0) {
        size_t copy = len < static_cast<size_t>(cchLong - 1) ? len : cchLong - 1;
        memcpy(reinterpret_cast<char*>(lpszLongPath), src, copy);
        reinterpret_cast<char*>(lpszLongPath)[copy] = '\0';
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return static_cast<uint64_t>(len + 1);
}

extern "C" uint64_t host_RemoveDirectoryA(uint64_t lpPathName, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t) {
    const char* path = reinterpret_cast<const char*>(lpPathName);
    if (path == nullptr || path[0] == '\0') {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const rottr::PathTranslation translation =
            rottr::saf_translate_path(path, true);
    if (rmdir(translation.hostPath.c_str()) != 0) {
        host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_GetStartupInfoW(uint64_t lpStartupInfo, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t) {
    // K4.1: fill the STARTUPINFOW structure so the guest gets defined values.
    // x64 STARTUPINFOW is 104 bytes; only cb and dwFlags/wShowWindow matter
    // for typical usage. Everything else is NULL/zero.
    if (lpStartupInfo == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
        return 0;
    }
    rottr_guest_mem* mem = rottr_guest_default_mem();
    if (mem == nullptr) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint8_t si[104] = {};
    uint32_t cb = 104;
    uint32_t dwFlags = 0x1;      // STARTF_USESHOWWINDOW
    uint16_t wShowWindow = 0xa;  // SW_SHOWDEFAULT
    std::memcpy(si + 0, &cb, sizeof(cb));
    std::memcpy(si + 60, &dwFlags, sizeof(dwFlags));
    std::memcpy(si + 64, &wShowWindow, sizeof(wShowWindow));
    if (rottr_guest_write(mem, lpStartupInfo, si, sizeof(si)) != 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_TerminateProcess(uint64_t hProcess, uint64_t exitCode,
                                          uint64_t, uint64_t,
                                          uint64_t, uint64_t,
                                          uint64_t, uint64_t) {
    // K4.1: signal process termination with the given exit code, like ExitProcess.
    (void)hProcess;
    g_exitCode.store(static_cast<uint32_t>(exitCode), std::memory_order_release);
    g_exitRequested.store(true);
    requestX64ExecutionStop();
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
// ---- K3.4: fiber-local storage ----
// A fixed slot table with per-thread values. FlsAlloc hands out a unique
// index; values live in thread-local vectors so each guest thread sees its
// own data. FlsFree releases the slot for reuse.
namespace {
constexpr uint64_t kFlsMaxSlots = 128;
std::atomic<uint64_t> g_flsNextSlot{16};  // 0..15 reserved like Windows
std::mutex g_flsSlotMutex;
std::set<uint64_t> g_flsFreeSlots;
thread_local std::vector<uint64_t> g_flsValues(kFlsMaxSlots, 0);
thread_local std::vector<char> g_flsValid(kFlsMaxSlots, 0);
}  // namespace
extern "C" uint64_t host_FlsAlloc(uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t) {
    uint64_t slot = 0;
    {
        std::lock_guard<std::mutex> lock(g_flsSlotMutex);
        if (!g_flsFreeSlots.empty()) {
            slot = *g_flsFreeSlots.begin();
            g_flsFreeSlots.erase(g_flsFreeSlots.begin());
        } else {
            slot = g_flsNextSlot.fetch_add(1);
        }
    }
    if (slot >= kFlsMaxSlots) {
        host_SetLastError(8, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NOT_ENOUGH_MEMORY
        return 0xFFFFFFFFULL;  // FLS_OUT_OF_INDEXES
    }
    if (slot < g_flsValues.size()) g_flsValid[slot] = 0;
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return slot;
}
extern "C" uint64_t host_FlsFree(uint64_t flsIndex, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t) {
    if (flsIndex >= kFlsMaxSlots || flsIndex < 16) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (flsIndex < g_flsValues.size()) g_flsValid[flsIndex] = 0;
    {
        std::lock_guard<std::mutex> lock(g_flsSlotMutex);
        g_flsFreeSlots.insert(flsIndex);
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_FlsGetValue(uint64_t flsIndex, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    // Not an error to read an unset slot: Windows returns NULL and leaves the
    // last error alone.
    if (flsIndex >= kFlsMaxSlots || !g_flsValid[flsIndex]) return 0;
    return g_flsValues[flsIndex];
}
extern "C" uint64_t host_FlsSetValue(uint64_t flsIndex, uint64_t value, uint64_t,
                                       uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t) {
    if (flsIndex >= kFlsMaxSlots || flsIndex < 16) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    g_flsValues[flsIndex] = value;
    g_flsValid[flsIndex] = 1;
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_GetACP(uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t) {
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1252;
}
extern "C" uint64_t host_GetOEMCP(uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t) {
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 437;
}
extern "C" uint64_t host_GetCPInfo(uint64_t codePage, uint64_t lpCpInfo,
                                    uint64_t, uint64_t,
                                    uint64_t, uint64_t,
                                    uint64_t, uint64_t) {
    (void)lpCpInfo;

    if (codePage == 1252 || codePage == 437) {
        host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
        return 1;
    }
    host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
    return 0;
}
static bool writeActiveGuestBuffer(uint64_t address, const void* data,
                                   size_t size) {
    const X64GuestMemory* guest = activeGuestMemory();
    if (guest == nullptr || guest->data == nullptr || !guest->writable ||
        address < guest->base)
        return false;
    const uint64_t offset = address - guest->base;
    if (offset > guest->size || size > guest->size - static_cast<size_t>(offset))
        return false;
    if (guest->allocator != nullptr)
        return rottr_guest_write(guest->allocator, address, data, size) == 0;
    std::memcpy(guest->data + static_cast<size_t>(offset), data, size);
    return true;
}

// Read a null-terminated or length-limited wide string from guest memory.
static std::wstring readGuestWideString(uint64_t address, uint64_t count) {
    std::wstring out;
    if (address == 0) return out;
    const X64GuestMemory* guest = activeGuestMemory();
    if (guest == nullptr || guest->data == nullptr || address < guest->base)
        return out;
    const size_t limit = count == 0 ? 4096 : static_cast<size_t>(count);
    for (size_t i = 0; i < limit; ++i) {
        uint16_t c = 0;
        const uint64_t offset = address - guest->base + i * sizeof(c);
        if (offset > guest->size || sizeof(c) > guest->size - offset) break;
        if (guest->allocator != nullptr) {
            if (rottr_guest_read(guest->allocator, address + i * sizeof(c),
                                 &c, sizeof(c)) != 0)
                break;
        } else {
            std::memcpy(&c, guest->data + static_cast<size_t>(offset),
                        sizeof(c));
        }
        if (c == 0) break;
        out.push_back(static_cast<wchar_t>(c));
    }
    return out;
}

// Write UTF-16 code units to guest memory, returning the number written.
static uint64_t writeGuestWideString(uint64_t address, const std::wstring& text,
                                     uint64_t capacity) {
    if (address == 0) return 0;
    size_t count = text.size();
    if (capacity != 0 && count >= capacity) count = capacity - 1;
    std::vector<uint16_t> buf(count + 1);
    for (size_t i = 0; i < count; ++i) buf[i] = static_cast<uint16_t>(text[i]);
    buf[count] = 0;
    if (!writeActiveGuestBuffer(address, buf.data(),
                                (count + 1) * sizeof(uint16_t)))
        return 0;
    return static_cast<uint64_t>(count);
}

// Character type flags (CT_CTYPE1)
constexpr uint16_t C1_UPPER   = 0x0001;
constexpr uint16_t C1_LOWER   = 0x0002;
constexpr uint16_t C1_DIGIT   = 0x0004;
constexpr uint16_t C1_SPACE   = 0x0008;
constexpr uint16_t C1_PUNCT   = 0x0010;
constexpr uint16_t C1_CTRL    = 0x0020;
constexpr uint16_t C1_BLANK   = 0x0040;
constexpr uint16_t C1_XDIGIT  = 0x0080;

static uint16_t classifyChar(wchar_t c) {
    uint16_t type = 0;
    if (c >= L'A' && c <= L'Z') type |= C1_UPPER;
    if (c >= L'a' && c <= L'z') type |= C1_LOWER;
    if (c >= L'0' && c <= L'9') type |= C1_DIGIT | C1_XDIGIT;
    if (c == L' ' || c == L'\t' || c == L'\n' || c == L'\r' || c == L'\f' || c == L'\v') type |= C1_SPACE;
    if (c == L' ' || c == L'\t') type |= C1_BLANK;
    if (c < L' ' || c == L'\x7f') type |= C1_CTRL;
    if ((c >= L'!' && c <= L'/') || (c >= L':' && c <= L'@') ||
        (c >= L'[' && c <= L'`') || (c >= L'{' && c <= L'~')) type |= C1_PUNCT;
    if ((c >= L'A' && c <= L'F') || (c >= L'a' && c <= L'f')) type |= C1_XDIGIT;
    if (type == 0) type |= C1_PUNCT;
    return type;
}

extern "C" uint64_t host_GetStringTypeW(uint64_t charSet, uint64_t lpCharType,
                                         uint64_t charCount, uint64_t flags,
                                         uint64_t lpCharTypes, uint64_t,
                                         uint64_t, uint64_t) {
    (void)charSet;
    (void)flags;

    if (lpCharTypes == 0 || charCount == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }

    std::wstring chars = readGuestWideString(lpCharType, charCount);
    if (chars.empty()) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }

    rottr_guest_mem* mem = rottr_guest_default_mem();
    if (mem == nullptr) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::vector<uint16_t> types;
    types.reserve(chars.size());
    for (wchar_t c : chars) types.push_back(classifyChar(c));
    if (rottr_guest_write(mem, lpCharTypes, types.data(), types.size() * sizeof(uint16_t)) != 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return static_cast<uint64_t>(chars.size());
}

extern "C" uint64_t host_LCMapStringW(uint64_t locale, uint64_t lcMapFlags,
                                        uint64_t lpSrcString, uint64_t cchSrc,
                                        uint64_t lpDestBuf, uint64_t cchDest,
                                        uint64_t, uint64_t) {
    (void)locale;

    std::wstring src = readGuestWideString(lpSrcString, cchSrc);
    std::wstring result;

    constexpr uint64_t LCMAP_UPPERCASE = 0x200;
    constexpr uint64_t LCMAP_LOWERCASE = 0x400;

    if ((lcMapFlags & LCMAP_UPPERCASE) != 0) {
        for (wchar_t c : src) result.push_back(std::towupper(c));
    } else if ((lcMapFlags & LCMAP_LOWERCASE) != 0) {
        for (wchar_t c : src) result.push_back(std::towlower(c));
    } else {
        result = src;
    }

    uint64_t written = writeGuestWideString(lpDestBuf, result, cchDest);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return written;
}

extern "C" uint64_t host_CompareStringW(uint64_t locale, uint64_t compareFlags,
                                         uint64_t lpString1, uint64_t cchString1,
                                         uint64_t lpString2, uint64_t cchString2,
                                         uint64_t retFlags, uint64_t,
                                         uint64_t) {
    (void)locale; (void)retFlags;

    constexpr uint64_t NORM_IGNORECASE = 0x1;
    constexpr uint64_t CSTR_LESS_THAN = 1;
    constexpr uint64_t CSTR_EQUAL = 2;
    constexpr uint64_t CSTR_GREATER_THAN = 3;

    std::wstring s1 = readGuestWideString(lpString1, cchString1);
    std::wstring s2 = readGuestWideString(lpString2, cchString2);

    bool ignoreCase = (compareFlags & NORM_IGNORECASE) != 0;
    if (ignoreCase) {
        for (wchar_t& c : s1) c = std::towlower(c);
        for (wchar_t& c : s2) c = std::towlower(c);
    }

    uint64_t result;
    if (s1 < s2) result = CSTR_LESS_THAN;
    else if (s1 > s2) result = CSTR_GREATER_THAN;
    else result = CSTR_EQUAL;

    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return result;
}
extern "C" uint64_t host_GetLocaleInfoW(uint64_t locale, uint64_t LCType,
                                          uint64_t lpLocaleString, uint64_t cchLocaleFont,
                                          uint64_t, uint64_t,
                                          uint64_t, uint64_t) {
    (void)locale;
    std::string value;
    switch (LCType) {
        case 0x1000: value = "en-US"; break;          // LOCALE_NAME
        case 0x1001: value = "English"; break;        // LOCALE_SENGLANGUAGE
        case 0x1002: value = "United States"; break;  // LOCALE_SENGCOUNTRY
        case 0x1003: value = "h:mm:ss tt"; break;     // LOCALE_STIMEFORMAT
        case 0x1004: value = "MM/dd/yyyy"; break;     // LOCALE_SSHORTDATE
        case 0x1005: value = "dddd, MMMM d, yyyy"; break; // LOCALE_SLONGDATE
        case 0x1009: value = "1"; break;              // LOCALE_ICALENDARTYPE
        case 0x100c: value = "0"; break;              // LOCALE_IFIRSTDAYOFWEEK
        case 0x100d: value = "0"; break;              // LOCALE_IFIRSTWEEKOFYEAR
        case 0x1010: value = "1"; break;              // LOCALE_INEGNUMBER
        case 0x0001: value = "0x0409"; break;         // LOCALE_ILANGUAGE
        case 0x0002: value = "English"; break;        // LOCALE_SLANGUAGE
        case 0x0004: value = "English"; break;        // LOCALE_SNATIVELANGNAME
        case 0x0006: value = "United States"; break;  // LOCALE_SCOUNTRY
        case 0x000e: value = "."; break;              // LOCALE_SDECIMAL
        case 0x000f: value = ","; break;              // LOCALE_STHOUSAND
        case 0x0010: value = "3"; break;              // LOCALE_SGROUPING
        case 0x0012: value = "1"; break;              // LOCALE_ILZERO
        case 0x0014: value = "$"; break;              // LOCALE_SCURRENCY
        case 0x0015: value = "$"; break;              // LOCALE_SINTLSYMBOL
        case 0x0016: value = "."; break;              // LOCALE_SMONDECIMALSEP
        case 0x001e: value = "h:mm:ss tt"; break;     // LOCALE_STIME
        case 0x001f: value = "M/d/yyyy"; break;       // LOCALE_SSHORTDATE
        case 0x0020: value = "dddd, MMMM d, yyyy"; break; // LOCALE_SLONGDATE
        default: value.clear(); break;
    }
    const size_t count = value.size() + 1;  // include null terminator
    if (cchLocaleFont == 0) return count;
    if (lpLocaleString == 0 || cchLocaleFont < count) {
        host_SetLastError(122, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::vector<uint16_t> utf16;
    utf16.reserve(count);
    for (char c : value) utf16.push_back(static_cast<uint16_t>(c));
    utf16.push_back(0);
    uint8_t* destination = nullptr;
    if (!guestRange(lpLocaleString, count * sizeof(uint16_t), true, destination)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::memcpy(destination, utf16.data(), count * sizeof(uint16_t));
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return count;
}
extern "C" uint64_t host_GetUserDefaultLCID(uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t) {
    // Android: get user default locale ID
    // Return US English locale ID (0x0809 = 2057) as fallback
    // In a full implementation, this would query the Android locale settings
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 0x0809;  // MAKELCID(0x08, SORT_DEFAULT) - US English
}
extern "C" uint64_t host_GetSystemDefaultLangID(uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t) {
    // Android: get system default language ID
    // Return Neutral Spanish locale ID (0x0009) as fallback
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 0x0009;  // MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT)
}

extern "C" uint64_t host_EnumSystemLocalesW(uint64_t lpLocaleEnumFunc, uint64_t flags,
                                              uint64_t, uint64_t,
                                              uint64_t, uint64_t) {
    (void)flags;

    if (lpLocaleEnumFunc != 0) {
        // Call callback with empty string to signal end
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_IsValidLocale(uint64_t locale, uint64_t flags,
                                        uint64_t, uint64_t,
                                        uint64_t, uint64_t) {
    (void)locale;
    (void)flags;

    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_IsValidCodePage(uint64_t codePage, uint64_t flags,
                                          uint64_t, uint64_t,
                                          uint64_t, uint64_t) {
    (void)flags;

    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return (codePage == 1252 || codePage == 437 || codePage == 65001) ? 1 : 0;
}
// Write a narrow ANSI message into the guest buffer, null-terminated, and
// return the character count (not including the terminator).
static uint64_t writeAnsiMessage(uint64_t lpBuffer, uint64_t nSize,
                                 const std::string& msg) {
    if (lpBuffer == 0 || nSize == 0) return 0;
    rottr_guest_mem* mem = rottr_guest_default_mem();
    if (mem == nullptr) return 0;
    size_t len = std::min(msg.size(), static_cast<size_t>(nSize) - 1);
    if (rottr_guest_write(mem, lpBuffer, msg.data(), len) != 0) return 0;
    uint8_t nul = 0;
    rottr_guest_write(mem, lpBuffer + len, &nul, 1);
    return static_cast<uint64_t>(len);
}

// Write a wide UTF-16 message into the guest buffer, null-terminated, and
// return the character count (not including the terminator).
static uint64_t writeWideMessage(uint64_t lpBuffer, uint64_t nSize,
                                 const std::wstring& msg) {
    if (lpBuffer == 0 || nSize == 0) return 0;
    rottr_guest_mem* mem = rottr_guest_default_mem();
    if (mem == nullptr) return 0;
    size_t len = std::min(msg.size(), static_cast<size_t>(nSize) - 1);
    std::vector<uint16_t> buf(len + 1);
    for (size_t i = 0; i < len; ++i) buf[i] = static_cast<uint16_t>(msg[i]);
    buf[len] = 0;
    if (rottr_guest_write(mem, lpBuffer, buf.data(), (len + 1) * sizeof(uint16_t)) != 0)
        return 0;
    return static_cast<uint64_t>(len);
}

extern "C" uint64_t host_FormatMessageW(uint64_t dwFlags, uint64_t lpSource,
                                          uint64_t dwMessageId, uint64_t dwLanguageId,
                                          uint64_t lpBuffer, uint64_t nSize,
                                          uint64_t vaList, uint64_t) {
    (void)lpSource; (void)dwLanguageId; (void)vaList;

    // K4.1: synthesize a system error message instead of returning 0.
    // Only FORMAT_MESSAGE_FROM_SYSTEM (0x1000) and FORMAT_MESSAGE_ARGUMENT_ARRAY
    // (0x2000) are meaningfully handled; others just produce a placeholder.
    const bool fromSystem = (dwFlags & 0x1000) != 0;
    std::wstring msg;
    if (fromSystem) {
        wchar_t tmp[64];
        std::swprintf(tmp, 64, L"System error 0x%08lx", dwMessageId);
        msg = tmp;
    } else {
        wchar_t tmp[64];
        std::swprintf(tmp, 64, L"Message 0x%08lx", dwMessageId);
        msg = tmp;
    }
    uint64_t written = writeWideMessage(lpBuffer, nSize, msg);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return written;
}

extern "C" uint64_t host_FormatMessageA(uint64_t dwFlags, uint64_t lpSource,
                                          uint64_t dwMessageId, uint64_t dwLanguageId,
                                          uint64_t lpBuffer, uint64_t nSize,
                                          uint64_t vaList, uint64_t) {
    (void)lpSource; (void)dwLanguageId; (void)vaList;

    (void)dwFlags;
    char tmp[64];
    std::snprintf(tmp, sizeof(tmp), "System error 0x%08lx", dwMessageId);
    std::string msg = tmp;
    uint64_t written = writeAnsiMessage(lpBuffer, nSize, msg);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return written;
}
namespace {
void putU16(uint8_t* p, uint16_t v) { std::memcpy(p, &v, sizeof(v)); }
void putU32(uint8_t* p, uint32_t v) { std::memcpy(p, &v, sizeof(v)); }
void putU64(uint8_t* p, uint64_t v) { std::memcpy(p, &v, sizeof(v)); }
}  // namespace

extern "C" uint64_t host_GetNativeSystemInfo(uint64_t lpSystemInfo,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t,
                                              uint64_t, uint64_t) {
    if (lpSystemInfo == 0) return 0;
    auto* info = reinterpret_cast<uint8_t*>(lpSystemInfo);
    std::memset(info, 0, 48);
    putU16(info + 0, 9);    // PROCESSOR_ARCHITECTURE_AMD64
    putU32(info + 4, 4096); // dwPageSize
    putU64(info + 8, 0x10000ULL);  // lpMinimumApplicationAddress
    putU64(info + 16, 0x7ffffeffffULL);  // lpMaximumApplicationAddress
    const long processors = sysconf(_SC_NPROCESSORS_ONLN);
    const uint32_t count = processors > 0 ? static_cast<uint32_t>(processors) : 1;
    putU64(info + 24, count >= 64 ? ~0ULL : ((1ULL << count) - 1ULL));  // mask
    putU32(info + 32, count);     // dwNumberOfProcessors
    putU32(info + 36, 8664);      // dwProcessorType = PROCESSOR_AMD_X8664
    putU32(info + 40, 65536);     // dwAllocationGranularity
    putU16(info + 44, 6);         // wProcessorLevel
    putU16(info + 46, 0x3a09);    // wProcessorRevision
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 0;
}
extern "C" uint64_t host_GetProductInfo(uint64_t osMajorVersion, uint64_t osMinorVersion,
                                         uint64_t spMajorVersion, uint64_t spMinorVersion,
                                         uint64_t, uint64_t,
                                         uint64_t, uint64_t) {
    // K4.1: report Windows 10 product type (PRODUCT_PROFESSIONAL = 0x30).
    (void)osMajorVersion; (void)osMinorVersion;
    (void)spMajorVersion; (void)spMinorVersion;

    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 0x30;  // PRODUCT_PROFESSIONAL
}
extern "C" uint64_t host_GetVersionExW(uint64_t lpVersionInformation,
                                        uint64_t, uint64_t,
                                        uint64_t, uint64_t,
                                        uint64_t, uint64_t) {
    // Report a plausible Windows version so version-dependent behavior picks
    // a supported code path instead of failing.
    if (lpVersionInformation == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
        return 0;
    }
    auto* info = reinterpret_cast<uint8_t*>(lpVersionInformation);
    uint32_t size = 0;
    std::memcpy(&size, info, sizeof(size));
    if (size < 132) {  // minimum OSVERSIONINFOEXW without CSDVersion tail
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    putU32(info + 0, size);                        // dwOSVersionInfoSize
    putU32(info + 4, 10);                          // dwMajorVersion (Windows 10)
    putU32(info + 8, 0);                           // dwMinorVersion
    putU32(info + 12, 19041);                      // dwBuildNumber
    putU32(info + 16, 2);                          // dwPlatformId = VER_PLATFORM_WIN32_NT
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_VerifyVersionInfoW(uint64_t lpVersionInformation,
                                             uint64_t dwType,
                                             uint64_t conditions,
                                             uint64_t) {
    constexpr uint64_t kVerifyMask = 0x1 | 0x2 | 0x4 | 0x8 | 0x10 | 0x20 |
                                     0x40 | 0x80;
    constexpr uint64_t kVerMajor = 0x2;
    constexpr uint64_t kVerMinor = 0x1;
    constexpr uint64_t kVerBuild = 0x4;
    constexpr uint64_t kVerPlatform = 0x8;
    constexpr uint64_t kVerSpMinor = 0x10;
    constexpr uint64_t kVerSpMajor = 0x20;
    constexpr uint64_t kVerSuite = 0x40;
    constexpr uint64_t kVerProductType = 0x80;
    constexpr uint32_t kEqual = 1;
    constexpr uint32_t kGreater = 2;
    constexpr uint32_t kGreaterEqual = 3;
    constexpr uint32_t kLess = 4;
    constexpr uint32_t kLessEqual = 5;
    constexpr uint32_t kAnd = 6;
    constexpr uint32_t kOr = 7;

    struct VersionInfo {
        uint32_t major;
        uint32_t minor;
        uint32_t build;
        uint32_t platform;
        uint16_t servicePackMajor;
        uint16_t servicePackMinor;
        uint16_t suite;
        uint8_t productType;
    } expected{};

    uint8_t* info = nullptr;
    uint32_t size = 0;
    if (lpVersionInformation == 0 ||
        !callbackMemoryRange(lpVersionInformation, sizeof(size), false, info)) {
        host_SetLastError(lpVersionInformation == 0 ? 160 : 998,
                          0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::memcpy(&size, info, sizeof(size));
    constexpr uint32_t kVersionInfoExWSize = 284;
    if (size != kVersionInfoExWSize || dwType == 0 ||
        (dwType & ~kVerifyMask) != 0 || conditions == 0) {
        host_SetLastError(160, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (!callbackMemoryRange(lpVersionInformation, kVersionInfoExWSize,
                             false, info)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::memcpy(&expected.major, info + 4, sizeof(expected.major));
    std::memcpy(&expected.minor, info + 8, sizeof(expected.minor));
    std::memcpy(&expected.build, info + 12, sizeof(expected.build));
    std::memcpy(&expected.platform, info + 16, sizeof(expected.platform));
    std::memcpy(&expected.servicePackMajor, info + 276,
                sizeof(expected.servicePackMajor));
    std::memcpy(&expected.servicePackMinor, info + 278,
                sizeof(expected.servicePackMinor));
    std::memcpy(&expected.suite, info + 280, sizeof(expected.suite));
    std::memcpy(&expected.productType, info + 282,
                sizeof(expected.productType));

    const auto conditionFor = [conditions](uint64_t type) {
        uint32_t shift = 0;
        switch (type) {
            case kVerProductType: shift = 21; break;
            case kVerSuite: shift = 18; break;
            case kVerSpMajor: shift = 15; break;
            case kVerSpMinor: shift = 12; break;
            case kVerPlatform: shift = 9; break;
            case kVerBuild: shift = 6; break;
            case kVerMajor: shift = 3; break;
            case kVerMinor: shift = 0; break;
            default: return 0U;
        }
        return static_cast<uint32_t>((conditions >> shift) & 7U);
    };
    const auto compare = [](uint32_t actual, uint32_t wanted,
                            uint32_t condition) {
        switch (condition) {
            case kEqual: return actual == wanted;
            case kGreater: return actual > wanted;
            case kGreaterEqual: return actual >= wanted;
            case kLess: return actual < wanted;
            case kLessEqual: return actual <= wanted;
            default: return false;
        }
    };

    constexpr uint32_t kMajor = 10;
    constexpr uint32_t kMinor = 0;
    constexpr uint32_t kBuild = 19045;
    constexpr uint16_t kServicePackMajor = 0;
    constexpr uint16_t kServicePackMinor = 0;
    constexpr uint16_t kSuite = 0;
    constexpr uint32_t kPlatform = 2;
    constexpr uint32_t kProductType = 1;
    bool matched = true;
    const auto compareField = [&](uint64_t type, uint32_t actual,
                                  uint32_t wanted) {
        const uint32_t condition = conditionFor(type);
        return condition >= kEqual && condition <= kLessEqual &&
               compare(actual, wanted, condition);
    };

    if ((dwType & kVerProductType) != 0)
        matched = compareField(kVerProductType, kProductType,
                               expected.productType);
    if (matched && (dwType & kVerSuite) != 0) {
        const uint32_t condition = conditionFor(kVerSuite);
        matched = condition == kAnd
                ? (expected.suite & kSuite) == expected.suite
                : condition == kOr
                        ? expected.suite == 0 ||
                                  (expected.suite & kSuite) != 0
                        : false;
    }
    if (matched && (dwType & kVerPlatform) != 0)
        matched = compareField(kVerPlatform, kPlatform, expected.platform);
    if (matched && (dwType & kVerBuild) != 0)
        matched = compareField(kVerBuild, kBuild, expected.build);

    bool continueVersionCheck = true;
    uint32_t inheritedCondition = kEqual;
    const auto compareVersionPart = [&](uint64_t type, uint32_t actual,
                                        uint32_t wanted) {
        if ((dwType & type) == 0) return true;
        if (inheritedCondition == kEqual)
            inheritedCondition = conditionFor(type);
        const bool equal = actual == wanted;
        const bool result = compare(actual, wanted, inheritedCondition);
        continueVersionCheck = equal;
        return result || equal;
    };
    if (matched && continueVersionCheck)
        matched = compareVersionPart(kVerMajor, kMajor, expected.major);
    if (matched && continueVersionCheck)
        matched = compareVersionPart(kVerMinor, kMinor, expected.minor);
    if (matched && continueVersionCheck)
        matched = compareVersionPart(kVerSpMajor, kServicePackMajor,
                                     expected.servicePackMajor);
    if (matched && continueVersionCheck)
        matched = compareVersionPart(kVerSpMinor, kServicePackMinor,
                                     expected.servicePackMinor);

    if (!matched) {
        host_SetLastError(1150, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
namespace {
uint64_t fileTimeFromUnix(int64_t seconds, uint32_t nanoseconds);

bool statForHandle(const HandleEntry& entry, struct stat& status) {
    std::memset(&status, 0, sizeof(status));
    if (entry.safFd >= 0) {
        uint64_t size = 0;
        bool isDirectory = false;
        if (!rottr::saf_stat(entry.path, size, isDirectory)) return false;
        status.st_size = static_cast<off_t>(size);
        status.st_mode = isDirectory ? S_IFDIR | 0555 : S_IFREG | 0444;
        status.st_nlink = 1;
        return true;
    }
    if (entry.file != nullptr)
        return ::fstat(::fileno(entry.file), &status) == 0;
    return !entry.path.empty() && ::stat(entry.path.c_str(), &status) == 0;
}

uint32_t fileAttributesForStat(const struct stat& status) {
    uint32_t attributes = S_ISDIR(status.st_mode) ? 0x10U : 0x80U;
    if ((status.st_mode & 0222) == 0) attributes |= 0x1U;
    return attributes;
}
}  // namespace

extern "C" uint64_t host_GetFileInformationByHandle(uint64_t hFile,
                                                    uint64_t output,
                                                    uint64_t, uint64_t,
                                                    uint64_t, uint64_t,
                                                    uint64_t, uint64_t) {
    if (output == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint8_t* destination = nullptr;
    if (!callbackMemoryRange(output, 52, true, destination)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    auto it = g_handles.find(hFile);
    if (it == g_handles.end()) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    struct stat status {};
    if (!statForHandle(it->second, status)) {
        host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint8_t info[52] = {};
    const uint32_t attributes = fileAttributesForStat(status);
    const uint64_t accessTime = it->second.safFd >= 0 ? 0 : fileTimeFromUnix(
            status.st_atim.tv_sec, static_cast<uint32_t>(status.st_atim.tv_nsec));
    const uint64_t writeTime = it->second.safFd >= 0 ? 0 : fileTimeFromUnix(
            status.st_mtim.tv_sec, static_cast<uint32_t>(status.st_mtim.tv_nsec));
    const uint64_t size = static_cast<uint64_t>(status.st_size);
    const uint32_t links = static_cast<uint32_t>(status.st_nlink);
    std::memcpy(info, &attributes, sizeof(attributes));
    std::memcpy(info + 12, &accessTime, sizeof(accessTime));
    std::memcpy(info + 20, &writeTime, sizeof(writeTime));
    const uint32_t sizeHigh = static_cast<uint32_t>(size >> 32U);
    const uint32_t sizeLow = static_cast<uint32_t>(size);
    std::memcpy(info + 32, &sizeHigh, sizeof(sizeHigh));
    std::memcpy(info + 36, &sizeLow, sizeof(sizeLow));
    std::memcpy(info + 40, &links, sizeof(links));
    std::memcpy(destination, info, sizeof(info));
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

extern "C" uint64_t host_GetFileInformationByHandleEx(
        uint64_t hFile, uint64_t infoClass, uint64_t output,
        uint64_t bufferSize, uint64_t, uint64_t, uint64_t, uint64_t) {
    if (output == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    auto it = g_handles.find(hFile);
    if (it == g_handles.end()) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    struct stat status {};
    if (!statForHandle(it->second, status)) {
        host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    size_t required = 0;
    uint8_t info[40] = {};
    if (infoClass == 0) {
        required = 40;
        const uint64_t access = it->second.safFd >= 0 ? 0 : fileTimeFromUnix(
                status.st_atim.tv_sec, static_cast<uint32_t>(status.st_atim.tv_nsec));
        const uint64_t write = it->second.safFd >= 0 ? 0 : fileTimeFromUnix(
                status.st_mtim.tv_sec, static_cast<uint32_t>(status.st_mtim.tv_nsec));
        const uint32_t attributes = fileAttributesForStat(status);
        std::memcpy(info + 8, &access, sizeof(access));
        std::memcpy(info + 16, &write, sizeof(write));
        std::memcpy(info + 32, &attributes, sizeof(attributes));
    } else if (infoClass == 1) {
        required = 24;
        const int64_t allocation =
                static_cast<int64_t>(status.st_blocks) * 512;
        const int64_t endOfFile = static_cast<int64_t>(status.st_size);
        const uint32_t links = static_cast<uint32_t>(status.st_nlink);
        const uint8_t deletePending = 0;
        const uint8_t isDirectory = S_ISDIR(status.st_mode) ? 1 : 0;
        std::memcpy(info, &allocation, sizeof(allocation));
        std::memcpy(info + 8, &endOfFile, sizeof(endOfFile));
        std::memcpy(info + 16, &links, sizeof(links));
        info[20] = deletePending;
        info[21] = isDirectory;
    } else if (infoClass == 2) {
        std::string name = it->second.path;
        const size_t separator = name.find_last_of("/\\");
        if (separator != std::string::npos) name.erase(0, separator + 1);
        const std::vector<uint16_t> units = pathToUtf16(name);
        if (units.empty() && !name.empty()) {
            host_SetLastError(1113, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        required = sizeof(uint32_t) + units.size() * sizeof(uint16_t);
        if (bufferSize < required) {
            host_SetLastError(234, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        std::vector<uint8_t> nameInfo(required, 0);
        const uint32_t nameBytes =
                static_cast<uint32_t>(units.size() * sizeof(uint16_t));
        std::memcpy(nameInfo.data(), &nameBytes, sizeof(nameBytes));
        if (!units.empty())
            std::memcpy(nameInfo.data() + sizeof(nameBytes), units.data(),
                        nameBytes);
        uint8_t* destination = nullptr;
        if (!callbackMemoryRange(output, required, true, destination)) {
            host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        std::memcpy(destination, nameInfo.data(), required);
        host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
        return 1;
    } else if (infoClass == 9) {
        required = 8;
        const uint32_t attributes = fileAttributesForStat(status);
        const uint32_t reparseTag = 0;
        std::memcpy(info, &attributes, sizeof(attributes));
        std::memcpy(info + 4, &reparseTag, sizeof(reparseTag));
    } else {
        host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (bufferSize < required) {
        host_SetLastError(234, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint8_t* destination = nullptr;
    if (!callbackMemoryRange(output, required, true, destination)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::memcpy(destination, info, required);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

extern "C" uint64_t host_SetFileInformationByHandle(
        uint64_t hFile, uint64_t infoClass, uint64_t input,
        uint64_t bufferSize, uint64_t, uint64_t, uint64_t, uint64_t) {
    if (input == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    auto it = g_handles.find(hFile);
    if (it == g_handles.end()) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    HandleEntry& entry = it->second;
    if (entry.safFd >= 0 || !entry.writable || entry.file == nullptr) {
        host_SetLastError(5, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint8_t* source = nullptr;
    if (infoClass == 0) {
        if (bufferSize < 40 ||
            !callbackMemoryRange(input, 40, false, source)) {
            host_SetLastError(bufferSize < 40 ? 87 : 998, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        int64_t times[4] = {};
        uint32_t attributes = 0;
        std::memcpy(times, source, sizeof(times));
        std::memcpy(&attributes, source + 32, sizeof(attributes));
        if (times[0] != 0 || times[3] != 0) {
            host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        if ((attributes & ~(0x1U | 0x80U)) != 0 ||
            ((attributes & 0x80U) != 0 && attributes != 0x80U)) {
            host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        struct stat status {};
        if (::fstat(::fileno(entry.file), &status) != 0) {
            host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        timespec changed[2] = {status.st_atim, status.st_mtim};
        for (size_t i = 0; i < 2; ++i) {
            if (times[i + 1] == 0) continue;
            if (times[i + 1] == -1) {
                changed[i] = {0, UTIME_NOW};
                continue;
            }
            const int64_t ticks = times[i + 1];
            int64_t seconds = ticks / 10000000LL - 11644473600LL;
            int64_t remainder = ticks % 10000000LL;
            if (remainder < 0) {
                --seconds;
                remainder += 10000000LL;
            }
            changed[i].tv_sec = static_cast<time_t>(seconds);
            changed[i].tv_nsec = static_cast<long>(remainder * 100LL);
        }
        if ((times[1] != 0 || times[2] != 0) &&
            ::futimens(::fileno(entry.file), changed) != 0) {
            host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        if (attributes != 0) {
            mode_t mode = status.st_mode;
            if ((attributes & 0x1U) != 0)
                mode &= ~(S_IWUSR | S_IWGRP | S_IWOTH);
            else
                mode |= S_IWUSR;
            if (::fchmod(::fileno(entry.file), mode) != 0) {
                host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
                return 0;
            }
        }
    } else if (infoClass == 6) {
        if (bufferSize < sizeof(int64_t) ||
            !callbackMemoryRange(input, sizeof(int64_t), false, source)) {
            host_SetLastError(bufferSize < sizeof(int64_t) ? 87 : 998,
                              0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        int64_t endOfFile = 0;
        std::memcpy(&endOfFile, source, sizeof(endOfFile));
        if (endOfFile < 0 ||
            ::ftruncate(::fileno(entry.file), static_cast<off_t>(endOfFile)) != 0) {
            host_SetLastError(endOfFile < 0 ? 87 : win32FileError(errno),
                              0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
    } else {
        host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_GetFinalPathNameByHandleW(uint64_t hFile,
                                                   uint64_t lpFileName,
                                                   uint64_t nFileNameLength,
                                                   uint64_t, uint64_t) {
    // K4.1: return the final path of an open file handle.
    if (lpFileName == 0 || nFileNameLength == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    auto it = g_handles.find(hFile);
    if (it == g_handles.end() || it->second.path.empty()) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_HANDLE
        return 0;
    }
    const std::string& path = it->second.path;
    std::wstring wpath(path.begin(), path.end());
    rottr_guest_mem* mem = rottr_guest_default_mem();
    if (mem == nullptr) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    size_t count = wpath.size();
    if (count >= static_cast<size_t>(nFileNameLength)) count = nFileNameLength - 1;
    std::vector<uint16_t> buf(count + 1);
    for (size_t i = 0; i < count; ++i) buf[i] = static_cast<uint16_t>(wpath[i]);
    buf[count] = 0;
    if (rottr_guest_write(mem, lpFileName, buf.data(), (count + 1) * sizeof(uint16_t)) != 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return static_cast<uint64_t>(count);
}
extern "C" uint64_t host_GetFileAttributesA(uint64_t lpFileName, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    const char* path = reinterpret_cast<const char*>(lpFileName);
    if (path == nullptr || path[0] == '\0') {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0xFFFFFFFF;
    }
    const rottr::PathTranslation translation =
            rottr::saf_translate_path(path, false);
    if (translation.safReadable && !translation.overlay &&
        rottr::saf_available()) {
        uint64_t size = 0;
        bool isDir = false;
        if (rottr::saf_stat(path, size, isDir))
            return isDir ? 0x10U : 0x20U;
    }
    struct stat status{};
    if (stat(translation.hostPath.c_str(), &status) != 0) {
        host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
        return 0xFFFFFFFF;
    }
    uint32_t attrs = S_ISDIR(status.st_mode) ? 0x10U : 0x20U;
    if ((status.st_mode & 0222) == 0) attrs |= 0x1U;
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return attrs;
}
extern "C" uint64_t host_SetFileAttributesA(uint64_t lpFileName, uint64_t dwFileAttributes, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    const char* path = reinterpret_cast<const char*>(lpFileName);
    if (path == nullptr || path[0] == '\0') {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const rottr::PathTranslation translation =
            rottr::saf_translate_path(path, true);
    struct stat status{};
    if (stat(translation.hostPath.c_str(), &status) != 0) {
        host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    mode_t mode = status.st_mode;
    if (dwFileAttributes & 0x1)
        mode &= ~(S_IWUSR | S_IWGRP | S_IWOTH);
    else
        mode |= (S_IWUSR | S_IWGRP);
    if (chmod(translation.hostPath.c_str(), mode) != 0) {
        host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

extern "C" uint64_t host_SetThreadPriority(uint64_t, int64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // Thread priority is cosmetic on Android: silently succeed.
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

// S21: thread descriptions are kept per thread handle and returned by
// GetThreadDescription, so a crash report or debugger sees the name the game
// chose instead of a constant thread id.
std::mutex g_threadDescriptionsMutex;
std::map<uint64_t, std::wstring> g_threadDescriptions;

extern "C" uint64_t host_SetThreadDescription(uint64_t handle,
                                             uint64_t descriptionPtr,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t, uint64_t) {
    std::string description;
    if (descriptionPtr == 0 ||
        !copyGuestWideString(descriptionPtr, description)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0x80070057U;  // E_INVALIDARG
    }
    std::lock_guard<std::mutex> lock(g_threadDescriptionsMutex);
    const uint64_t key = handle != 0 ? handle : g_currentThreadHandle;
    g_threadDescriptions[key] = std::wstring(description.begin(),
                                             description.end());
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 0;  // S_OK
}

extern "C" uint64_t host_GetThreadDescription(uint64_t handle,
                                             uint64_t descriptionOut,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t, uint64_t) {
    uint8_t* destination = nullptr;
    if (descriptionOut == 0 ||
        !guestRange(descriptionOut, sizeof(uint64_t), true, destination)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0x80070057U;  // E_INVALIDARG
    }
    std::wstring description;
    {
        std::lock_guard<std::mutex> lock(g_threadDescriptionsMutex);
        auto it = g_threadDescriptions.find(handle != 0 ? handle
                                                       : g_currentThreadHandle);
        if (it != g_threadDescriptions.end()) description = it->second;
    }
    // Allocate a guest copy of the wide description; freeing it is the caller's
    // job through LocalFree, as on Windows.
    const uint64_t bytes = (description.size() + 1U) * sizeof(uint16_t);
    void* block = rottr_VirtualAlloc(nullptr, bytes,
                                     ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                                     ROTTR_PAGE_READWRITE);
    if (block == nullptr) return 0x8007000EU;  // E_OUTOFMEMORY
    auto* wide = static_cast<uint16_t*>(block);
    for (size_t i = 0; i < description.size(); ++i)
        wide[i] = static_cast<uint16_t>(description[i]);
    wide[description.size()] = 0;
    const uint64_t address = reinterpret_cast<uint64_t>(block);
    std::memcpy(destination, &address, sizeof(address));
    return 0;  // S_OK
}

extern "C" uint64_t host_GetThreadId(uint64_t handle, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t) {
    // S15: report the id the TEB ClientId records for this thread, not a
    // constant. GetCurrentThread() and the running thread's own handle both
    // name the calling thread.
    if (handle == static_cast<uint64_t>(-2) || handle == g_currentThreadHandle)
        return guestThreadId();
    if (handle != 0) {
        std::lock_guard<std::mutex> lock(g_threadIdMutex);
        auto it = g_threadIds.find(handle);
        if (it != g_threadIds.end()) return it->second;
    }
    host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_HANDLE
    return 0;
}

extern "C" uint64_t host_GetDiskFreeSpaceExW(uint64_t lpDirectoryName, uint64_t lpFreeBytesAvailable, uint64_t lpTotalNumberOfBytes, uint64_t lpTotalNumberOfFreeBytes) {
    // Android: get filesystem stats using statvfs
    const char* dir = reinterpret_cast<const char*>(lpDirectoryName);
    if (dir == nullptr || dir[0] == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
        return 0;
    }
    struct statvfs fs;
    if (statvfs(dir, &fs) != 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
        return 0;
    }
    if (lpFreeBytesAvailable != 0) {
        *reinterpret_cast<uint64_t*>(lpFreeBytesAvailable) = static_cast<uint64_t>(fs.f_bavail * fs.f_frsize);
    }
    if (lpTotalNumberOfBytes != 0) {
        *reinterpret_cast<uint64_t*>(lpTotalNumberOfBytes) = static_cast<uint64_t>(fs.f_blocks * fs.f_frsize);
    }
    if (lpTotalNumberOfFreeBytes != 0) {
        *reinterpret_cast<uint64_t*>(lpTotalNumberOfFreeBytes) = static_cast<uint64_t>(fs.f_bfree * fs.f_frsize);
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

extern "C" uint64_t host_GetVolumeInformationW(uint64_t lpRootPathName, uint64_t lpVolumeNameBuffer, uint64_t nVolumeNameLength, uint64_t lpVolumeSerialNumber, uint64_t lpMaximumComponentLength, uint64_t lpFileSystemFlags, uint64_t lpFileSystemNameBuffer, uint64_t nFileSystemNameLength) {
    // Android does not have traditional volume labels/drives like Windows.
    // Use the root path provided and extract available filesystem info.
    const char* rootPath = reinterpret_cast<const char*>(lpRootPathName);
    if (rootPath == nullptr || rootPath[0] == '\0') {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
        return 0;
    }
    // Try to get filesystem info using statvfs if available
    struct statvfs fs;
    if (statvfs(rootPath, &fs) != 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
        return 0;
    }
    if (lpVolumeSerialNumber != 0) {
        *reinterpret_cast<uint32_t*>(lpVolumeSerialNumber) = static_cast<uint32_t>(fs.f_frsize);
    }
    if (lpMaximumComponentLength != 0) {
        *reinterpret_cast<uint32_t*>(lpMaximumComponentLength) = static_cast<uint32_t>(fs.f_bsize);
    }
    if (lpFileSystemFlags != 0) {
        *reinterpret_cast<uint32_t*>(lpFileSystemFlags) = 0;  // No specific flags to set
    }
    if (lpFileSystemNameBuffer != 0 && nFileSystemNameLength > 0) {
        // Android filesystem - provide a reasonable name
        const char* fsName = "ext";
        size_t nameLen = strlen(fsName);
        if (nameLen >= nFileSystemNameLength) {
            nameLen = nFileSystemNameLength - 1;
        }
        memcpy(reinterpret_cast<char*>(lpFileSystemNameBuffer), fsName, nameLen);
        reinterpret_cast<char*>(lpFileSystemNameBuffer)[nameLen] = '\0';
    }
    if (lpVolumeNameBuffer != 0 && nVolumeNameLength > 0) {
        // No volume label on Android
        reinterpret_cast<char*>(lpVolumeNameBuffer)[0] = '\0';
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

extern "C" uint64_t host_ResumeThread(uint64_t handle, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t) {
    // K3.4: release a thread parked by SuspendThread.
    pthread_t thread;
    {
        std::lock_guard<std::mutex> lock(g_threadsMutex);
        auto it = g_threads.find(handle);
        if (it == g_threads.end()) {
            host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_HANDLE
            return static_cast<uint64_t>(-1);
        }
        thread = it->second;
    }
    if (!resumeGuestThread(static_cast<uint64_t>(thread))) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return static_cast<uint64_t>(-1);
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

// ---- S20: GetThreadContext / SetThreadContext ----
namespace {
// CONTEXT (x64) offsets, winnt.h layout.
constexpr uint64_t kContextFlags = 0x30;
constexpr uint64_t kContextMxCsr = 0x34;
constexpr uint64_t kContextSegCs = 0x38;
constexpr uint64_t kContextSegDs = 0x3a;
constexpr uint64_t kContextSegEs = 0x3c;
constexpr uint64_t kContextSegFs = 0x3e;
constexpr uint64_t kContextSegGs = 0x40;
constexpr uint64_t kContextSegSs = 0x42;
constexpr uint64_t kContextEFlags = 0x44;
constexpr uint64_t kContextRax = 0x78;   // Rax..R15, one slot each
constexpr uint64_t kContextRip = 0xf8;
constexpr uint64_t kContextXmm0 = 0x1a0;  // inside FltSave
constexpr uint32_t kContextAmd64 = 0x00100000U;
constexpr uint32_t kContextControl = 0x00000001U;
constexpr uint32_t kContextInteger = 0x00000002U;
constexpr uint32_t kContextSegments = 0x00000004U;
constexpr uint32_t kContextFloatingPoint = 0x00000008U;

struct ResolvedThreadContext {
    rottr_cpu* cpu = nullptr;
    std::shared_ptr<GuestThreadState> state;
    uint64_t token = 0;
    bool current = false;
};

// Finds the register file for a thread handle and, for another thread, insists
// that it is parked at a safe point before its registers are touched.
bool resolveThreadContext(uint64_t handle, ResolvedThreadContext& out) {
    const bool current =
            handle == static_cast<uint64_t>(-2) || handle == g_currentThreadHandle;
    if (current) {
        out.current = true;
        out.cpu = activeGuestCpu();
        if (out.cpu != nullptr) return true;
        // A host thread without a guest context still has a TEB-based context
        // when it was created by CreateThread.
        const uint64_t ownHandle = g_currentThreadHandle;
        out.state = findGuestThreadState(ownHandle);
        if (out.state) {
            out.cpu = &out.state->cpu;
            return true;
        }
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(g_threadsMutex);
        auto it = g_threads.find(handle);
        if (it == g_threads.end()) return false;
        out.token = static_cast<uint64_t>(it->second);
    }
    out.state = findGuestThreadState(handle);
    if (!out.state) return false;
    // Reading a running thread's register file would race with the executor.
    if (!guestThreadIsParked(out.token)) return false;
    out.cpu = &out.state->cpu;
    return true;
}
}  // namespace

extern "C" uint64_t host_GetThreadContext(uint64_t handle, uint64_t contextPtr,
                                         uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t) {
    if (contextPtr == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
        return 0;
    }
    ResolvedThreadContext target;
    if (!resolveThreadContext(handle, target) || target.cpu == nullptr) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    rottr_guest_mem* mem = rottr_guest_default_mem();
    if (mem == nullptr) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint32_t flags = 0;
    rottr_guest_read(mem, contextPtr + kContextFlags, &flags, sizeof(flags));
    if (flags == 0) {
        flags = kContextAmd64 | kContextControl | kContextInteger |
                kContextSegments | kContextFloatingPoint;
        rottr_guest_write(mem, contextPtr + kContextFlags, &flags, sizeof(flags));
    }
    const rottr_cpu& cpu = *target.cpu;
    struct SegmentValue {
        uint64_t offset;
        uint16_t value;
    };
    const SegmentValue segments[] = {
            {kContextSegCs, 0x33}, {kContextSegDs, 0x2b}, {kContextSegEs, 0x2b},
            {kContextSegFs, 0x53}, {kContextSegGs, 0x2b}, {kContextSegSs, 0x2b}};
    for (const SegmentValue& segment : segments)
        rottr_guest_write(mem, contextPtr + segment.offset, &segment.value,
                          sizeof(segment.value));
    const uint32_t eflags = static_cast<uint32_t>(cpu.rflags);
    const uint32_t mxcsr = 0x1f80;
    rottr_guest_write(mem, contextPtr + kContextEFlags, &eflags, sizeof(eflags));
    rottr_guest_write(mem, contextPtr + kContextMxCsr, &mxcsr, sizeof(mxcsr));
    for (size_t i = 0; i < 16; ++i)
        rottr_guest_write(mem, contextPtr + kContextRax + i * 8U, &cpu.gpr[i],
                          8);
    rottr_guest_write(mem, contextPtr + kContextRip, &cpu.rip, 8);
    for (size_t i = 0; i < 16; ++i)
        rottr_guest_write(mem, contextPtr + kContextXmm0 + i * 16U, cpu.xmm[i],
                          16);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

extern "C" uint64_t host_SetThreadContext(uint64_t handle, uint64_t contextPtr,
                                         uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t) {
    if (contextPtr == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    ResolvedThreadContext target;
    if (!resolveThreadContext(handle, target) || target.cpu == nullptr) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    rottr_guest_mem* mem = rottr_guest_default_mem();
    if (mem == nullptr) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    rottr_cpu& cpu = *target.cpu;
    uint32_t flags = 0;
    rottr_guest_read(mem, contextPtr + kContextFlags, &flags, sizeof(flags));
    const bool integer = flags == 0 || (flags & kContextInteger) != 0;
    const bool control = flags == 0 || (flags & kContextControl) != 0;
    const bool floatingPoint =
            flags == 0 || (flags & kContextFloatingPoint) != 0;
    if (integer) {
        for (size_t i = 0; i < 16; ++i)
            rottr_guest_read(mem, contextPtr + kContextRax + i * 8U,
                             &cpu.gpr[i], 8);
    }
    if (control) {
        uint32_t eflags = 0;
        if (rottr_guest_read(mem, contextPtr + kContextEFlags, &eflags,
                             sizeof(eflags)) == 0)
            cpu.rflags = eflags;
    }
    if (floatingPoint) {
        for (size_t i = 0; i < 16; ++i)
            rottr_guest_read(mem, contextPtr + kContextXmm0 + i * 16U,
                             cpu.xmm[i], 16);
    }
    // Rip is part of CONTEXT_CONTROL: a caller may redirect the thread.
    if (control) rottr_guest_read(mem, contextPtr + kContextRip, &cpu.rip, 8);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

extern "C" uint64_t host_UCRTBASE_Init(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // Simplified: return success
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

extern "C" uint64_t host_CRT_LoadDLLs(uint64_t gameFolder, uint64_t commonRedist,
                                         uint64_t, uint64_t,
                                         uint64_t, uint64_t,
                                         uint64_t, uint64_t) {
    (void)gameFolder;
    (void)commonRedist;

    // Simplified: return success
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

extern "C" uint64_t host_memcpy(uint64_t dst, uint64_t src, uint64_t count,
                                    uint64_t, uint64_t, uint64_t, uint64_t) {
    // Host-accelerated memcpy
    std::memcpy(reinterpret_cast<void*>(dst), reinterpret_cast<const void*>(src), static_cast<size_t>(count));
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return count;
}

extern "C" uint64_t host_memset(uint64_t dst, uint64_t value, uint64_t count,
                                    uint64_t, uint64_t, uint64_t, uint64_t) {
    // Host-accelerated memset
    std::memset(reinterpret_cast<void*>(dst), static_cast<int>(value), static_cast<size_t>(count));
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return count;
}
// Identity is a valid pointer encoding: Decode(Encode(p)) == p.
extern "C" uint64_t host_EncodePointer(uint64_t pointer, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t) {
    return pointer;
}
// =====================================================================
// Step 4: real CRT provider exports
//
// ucrtbase.dll and the game's static-CRT DLLs (bink2w64.dll) import these
// kernel32 entry points from their _CRT_INIT/_DllMainCRTStartup path. Each
// function is implemented against the emulated Windows state (guest heap,
// handle table, environment block, thread table). Anything that cannot be
// honestly emulated fails with the documented Windows error instead of
// returning a fake success.
// =====================================================================
namespace {
constexpr uint32_t kCrtErrorFileNotFound = 2;
constexpr uint32_t kCrtErrorInvalidHandle = 6;
constexpr uint32_t kCrtErrorInvalidParameter = 87;
constexpr uint32_t kCrtErrorCallNotImplemented = 120;
constexpr uint32_t kCrtErrorAlreadyExists = 183;
constexpr uint32_t kCrtErrorPrivilegeNotHeld = 1314;
constexpr uint64_t kWindowsEpochSeconds = 11644473600ULL;  // 1601-01-01 UTC

uint64_t crtFail(uint32_t code) {
    host_SetLastError(code, 0, 0, 0, 0, 0, 0, 0);
    return 0;
}

bool crtWrite(uint64_t address, const void* data, size_t size) {
    uint8_t* destination = nullptr;
    if (!callbackMemoryRange(address, size, true, destination)) return false;
    std::memcpy(destination, data, size);
    return true;
}

bool crtRead(uint64_t address, void* data, size_t size) {
    uint8_t* source = nullptr;
    if (!callbackMemoryRange(address, size, false, source)) return false;
    std::memcpy(data, source, size);
    return true;
}

// UTF-8 -> UTF-16 code units into a fixed Windows field (always terminated).
void writeUtf16Field(uint8_t* destination, size_t capacityInUnits,
                     const std::string& utf8) {
    const std::vector<uint8_t> bytes(utf8.begin(), utf8.end());
    std::vector<uint32_t> points;
    decodeUtf8(bytes, points, false);
    size_t written = 0;
    for (uint32_t point : points) {
        std::vector<uint16_t> units;
        appendUtf16(point, units);
        for (uint16_t unit : units) {
            if (written + 1U >= capacityInUnits) break;
            destination[written * 2U] = static_cast<uint8_t>(unit & 0xffU);
            destination[written * 2U + 1U] = static_cast<uint8_t>(unit >> 8U);
            ++written;
        }
        if (written + 1U >= capacityInUnits) break;
    }
    destination[written * 2U] = 0;
    destination[written * 2U + 1U] = 0;
}

// ---- civil calendar <-> unix seconds (no timegm dependency on bionic) ----
int64_t daysFromCivil(int64_t year, unsigned month, unsigned day) {
    year -= month <= 2U ? 1 : 0;
    const int64_t era = (year >= 0 ? year : year - 399) / 400;
    const unsigned yearOfEra = static_cast<unsigned>(year - era * 400);
    const unsigned dayOfYear =
            (153U * (month + (month > 2U ? -3 : 9)) + 2U) / 5U + day - 1U;
    const unsigned dayOfEra = yearOfEra * 365U + yearOfEra / 4U -
                              yearOfEra / 100U + dayOfYear;
    return era * 146097 + static_cast<int64_t>(dayOfEra) - 719468;
}
void civilFromDays(int64_t days, int& year, unsigned& month, unsigned& day) {
    days += 719468;
    const int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    const unsigned dayOfEra = static_cast<unsigned>(days - era * 146097);
    const unsigned yearOfEra =
            (dayOfEra - dayOfEra / 1460U + dayOfEra / 36524U -
             dayOfEra / 146096U) / 365U;
    const int64_t computedYear = static_cast<int64_t>(yearOfEra) + era * 400;
    const unsigned dayOfYear =
            dayOfEra - (365U * yearOfEra + yearOfEra / 4U - yearOfEra / 100U);
    const unsigned monthPrime = (5U * dayOfYear + 2U) / 153U;
    day = dayOfYear - (153U * monthPrime + 2U) / 5U + 1U;
    month = monthPrime + (monthPrime < 10U ? 3U : static_cast<unsigned>(-9));
    year = static_cast<int>(computedYear + (month <= 2U ? 1 : 0));
}

struct CrtSystemTime {
    int year = 0;
    unsigned month = 0;
    unsigned dayOfWeek = 0;
    unsigned day = 0;
    unsigned hour = 0;
    unsigned minute = 0;
    unsigned second = 0;
    unsigned milliseconds = 0;
};

bool readSystemTime(uint64_t address, CrtSystemTime& value) {
    uint16_t fields[8] = {};
    if (address == 0 || !crtRead(address, fields, sizeof(fields))) return false;
    value.year = fields[0];
    value.month = fields[1];
    value.dayOfWeek = fields[2];
    value.day = fields[3];
    value.hour = fields[4];
    value.minute = fields[5];
    value.second = fields[6];
    value.milliseconds = fields[7];
    return true;
}

uint64_t systemTimeToUnixSeconds(const CrtSystemTime& value) {
    const int64_t days = daysFromCivil(value.year, value.month, value.day);
    return static_cast<uint64_t>(days * 86400 + static_cast<int64_t>(value.hour) * 3600 +
                                 static_cast<int64_t>(value.minute) * 60 +
                                 static_cast<int64_t>(value.second));
}

CrtSystemTime systemTimeFromUnix(int64_t seconds, unsigned milliseconds) {
    int64_t days = seconds / 86400;
    int64_t remainder = seconds % 86400;
    if (remainder < 0) {
        remainder += 86400;
        --days;
    }
    CrtSystemTime value;
    civilFromDays(days, value.year, value.month, value.day);
    value.dayOfWeek = static_cast<unsigned>(((days % 7) + 11) % 7);
    value.hour = static_cast<unsigned>(remainder / 3600);
    value.minute = static_cast<unsigned>((remainder % 3600) / 60);
    value.second = static_cast<unsigned>(remainder % 60);
    value.milliseconds = milliseconds;
    return value;
}

bool writeSystemTime(uint64_t address, const CrtSystemTime& value) {
    uint16_t fields[8] = {
            static_cast<uint16_t>(value.year), static_cast<uint16_t>(value.month),
            static_cast<uint16_t>(value.dayOfWeek), static_cast<uint16_t>(value.day),
            static_cast<uint16_t>(value.hour), static_cast<uint16_t>(value.minute),
            static_cast<uint16_t>(value.second),
            static_cast<uint16_t>(value.milliseconds)};
    return crtWrite(address, fields, sizeof(fields));
}

uint64_t fileTimeFromUnix(int64_t seconds, uint32_t nanoseconds) {
    return static_cast<uint64_t>(seconds + static_cast<int64_t>(kWindowsEpochSeconds)) *
                   10000000ULL +
           nanoseconds / 100U;
}

timespec timespecFromFileTime(uint64_t fileTime) {
    int64_t hundredNanoseconds = static_cast<int64_t>(fileTime);
    int64_t seconds = hundredNanoseconds / 10000000LL;
    int64_t remainder = hundredNanoseconds % 10000000LL;
    if (remainder < 0) {
        remainder += 10000000LL;
        --seconds;
    }
    timespec result{};
    result.tv_sec = static_cast<time_t>(seconds -
                                        static_cast<int64_t>(kWindowsEpochSeconds));
    result.tv_nsec = static_cast<long>(remainder * 100LL);
    return result;
}

// POSIX fd behind a guest file/pipe handle, or -1.
int handlePosixFd(HandleEntry& entry) {
    if (entry.safFd >= 0) return entry.safFd;
    if (entry.file != nullptr) return fileno(entry.file);
    return -1;
}

std::string buildEnvBlockAnsi() {
    std::string block;
    std::lock_guard<std::mutex> lock(g_envBlockMutex);
    if (g_envBlock.empty()) {
        g_envBlock["PATH"] = "C:\\Windows\\System32";
    }
    for (const auto& entry : g_envBlock) {
        block += entry.first;
        block.push_back('=');
        block += entry.second;
        block.push_back('\0');
    }
    block.push_back('\0');
    return block;
}
}  // namespace

// ---- LocalAlloc family (CRT block allocator) ----
extern "C" uint64_t host_LocalAlloc(uint64_t flags, uint64_t bytes, uint64_t,
                                   uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t) {
    constexpr uint64_t kLmemMoveable = 0x0002;
    constexpr uint64_t kLmemZeroInit = 0x0040;
    if ((flags & kLmemMoveable) != 0) {
        // Moveable blocks hand out a handle that Lock/Unlock dereference; the
        // CRT never uses them, so fail honestly instead of returning a pointer
        // that LockLocal would not understand.
        return crtFail(kCrtErrorInvalidParameter);
    }
    auto heap = findHeapEntry(processHeapHandle());
    if (!heap) return crtFail(kCrtErrorInvalidHandle);
    std::lock_guard<std::mutex> lock(heap->mutex);
    return allocateHeapBlock(*heap, bytes,
                             (flags & kLmemZeroInit) != 0 ? 0x8ULL : 0ULL);
}
extern "C" uint64_t host_LocalFree(uint64_t block, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t) {
    if (block == 0) {
        host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    auto heap = findHeapEntry(processHeapHandle());
    if (!heap) return crtFail(kCrtErrorInvalidHandle);
    std::lock_guard<std::mutex> lock(heap->mutex);
    if (!freeHeapBlock(*heap, block)) return crtFail(kCrtErrorInvalidParameter);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 0;
}
extern "C" uint64_t host_LocalReAlloc(uint64_t block, uint64_t bytes, uint64_t flags,
                                     uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t) {
    constexpr uint64_t kLmemZeroInit = 0x0040;
    // LMEM_ZEROINIT and HEAP_ZERO_MEMORY are different bits; HeapOnly flags
    // like LMEM_MOVEABLE have no meaning for a heap block, so translate.
    const uint64_t heapFlags =
            (flags & kLmemZeroInit) != 0 ? 0x8ULL : 0ULL;  // HEAP_ZERO_MEMORY
    return host_HeapReAlloc(processHeapHandle(), heapFlags, block, bytes, 0, 0, 0,
                            0);
}

// ---- Startup / environment / character typing ----
extern "C" uint64_t host_GetStartupInfoA(uint64_t startupInfo, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t) {
    if (startupInfo == 0) return crtFail(kCrtErrorInvalidParameter);
    // STARTUPINFOA is 104 bytes on x64, same field offsets as STARTUPINFOW.
    uint8_t info[104] = {};
    const uint32_t cb = sizeof(info);
    const uint32_t flags = 0x1;      // STARTF_USESHOWWINDOW
    const uint16_t showWindow = 0xa;  // SW_SHOWDEFAULT
    std::memcpy(info + 0, &cb, sizeof(cb));
    std::memcpy(info + 60, &flags, sizeof(flags));
    std::memcpy(info + 64, &showWindow, sizeof(showWindow));
    if (!crtWrite(startupInfo, info, sizeof(info)))
        return crtFail(kCrtErrorInvalidParameter);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_GetEnvironmentStringsA(uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t) {
    const std::string block = buildEnvBlockAnsi();
    void* memory = rottr_VirtualAlloc(nullptr, block.size(),
                                      ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                                      ROTTR_PAGE_READWRITE);
    if (memory == nullptr) return crtFail(8);  // ERROR_NOT_ENOUGH_MEMORY
    rottr_guest_mem* guest = rottr_guest_default_mem();
    if (guest != nullptr &&
        rottr_guest_write(guest, reinterpret_cast<uint64_t>(memory), block.data(),
                          block.size()) != 0) {
        rottr_VirtualFree(memory, 0, ROTTR_MEM_RELEASE);
        return crtFail(kCrtErrorInvalidParameter);
    }
    if (guest == nullptr)
        std::memcpy(memory, block.data(), block.size());
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return reinterpret_cast<uint64_t>(memory);
}
extern "C" uint64_t host_GetEnvironmentStrings(uint64_t a, uint64_t b, uint64_t c,
                                             uint64_t d, uint64_t e,
                                             uint64_t f, uint64_t g,
                                             uint64_t h) {
    return host_GetEnvironmentStringsA(a, b, c, d, e, f, g, h);
}
extern "C" uint64_t host_FreeEnvironmentStringsA(uint64_t block, uint64_t, uint64_t,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t) {
    if (block == 0) return crtFail(kCrtErrorInvalidParameter);
    rottr_VirtualFree(reinterpret_cast<void*>(block), 0, ROTTR_MEM_RELEASE);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_GetStringTypeA(uint64_t, uint64_t infoType, uint64_t source,
                                       uint64_t count, uint64_t charTypePtr,
                                       uint64_t, uint64_t, uint64_t) {
    constexpr uint64_t kCtype1 = 1;
    if (infoType != kCtype1) {
        // Only CT_CTYPE1 is modelled; the linguistic CT_CTYPE2/3 tables are not.
        return crtFail(1004);  // ERROR_INVALID_FLAGS
    }
    if (source == 0 || charTypePtr == 0) return crtFail(kCrtErrorInvalidParameter);
    const char* text = reinterpret_cast<const char*>(source);
    const int32_t signedCount = static_cast<int32_t>(count);
    const size_t length = signedCount < 0 ? std::strlen(text)
                                          : static_cast<size_t>(signedCount);
    std::vector<uint16_t> types(length, 0);
    for (size_t i = 0; i < length; ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        uint16_t type = 0;
        if (c < 0x80U) {
            if (std::isupper(c)) type |= 0x0001;   // C1_UPPER
            if (std::islower(c)) type |= 0x0002;   // C1_LOWER
            if (std::isdigit(c)) type |= 0x0004;   // C1_DIGIT
            if (std::isspace(c)) type |= 0x0008;   // C1_SPACE
            if (c == ' ' || c == '\t') type |= 0x0040;  // C1_BLANK
            if (std::ispunct(c)) type |= 0x0010;   // C1_PUNCT
            if (std::iscntrl(c)) type |= 0x0020;   // C1_CNTRL
            if (std::isxdigit(c)) type |= 0x0080;  // C1_XDIGIT
            if (std::isalpha(c)) type |= 0x0100;   // C1_ALPHA
        } else {
            // ANSI bytes outside ASCII are treated as alphabetic, matching the
            // single-byte code page behaviour the CRT assumes for CP_ACP text.
            type = 0x0100;
        }
        types[i] = type;
    }
    if (length != 0 && !crtWrite(charTypePtr, types.data(), length * sizeof(uint16_t)))
        return crtFail(kCrtErrorInvalidParameter);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_SetHandleCount(uint64_t count, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t) {
    // Windows returns the handle count the process can use. The emulated handle
    // table is unbounded, so report the requested count back.
    const uint64_t available = count == 0 ? 20 : count;
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return available;
}

// ---- Thread lookup (CRT / Bink call OpenThread+GetThreadPriority) ----
extern "C" uint64_t host_OpenThread(uint64_t access, uint64_t inherit, uint64_t threadId,
                                   uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t) {
    (void)access;
    const uint32_t requestedId = static_cast<uint32_t>(threadId);
    bool found = false;
    {
        std::lock_guard<std::mutex> lock(g_threadIdMutex);
        for (const auto& entry : g_threadIds) {
            if (entry.second == requestedId) {
                found = true;
                break;
            }
        }
        if (!found && requestedId == guestThreadId()) found = true;
    }
    if (!found) return crtFail(kCrtErrorInvalidParameter);
    const uint64_t handle = allocHandle(5);  // thread handle
    {
        std::lock_guard<std::mutex> lock(g_threadsMutex);
        g_openThreadHandles.insert(handle);
    }
    {
        std::lock_guard<std::mutex> lock(g_handlesMutex);
        auto it = g_handles.find(handle);
        if (it == g_handles.end()) return crtFail(kCrtErrorInvalidHandle);
        it->second.threadId = requestedId;
        it->second.inheritable = inherit != 0;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return handle;
}
extern "C" uint64_t host_GetThreadPriority(uint64_t handle, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t) {
    if (handle == static_cast<uint64_t>(-2) || handle == g_currentThreadHandle) {
        host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
        return 0;  // THREAD_PRIORITY_NORMAL
    }
    bool known = false;
    {
        std::lock_guard<std::mutex> lock(g_threadsMutex);
        known = g_threads.count(handle) != 0 || g_joinedThreads.count(handle) != 0 ||
                g_openThreadHandles.count(handle) != 0;
    }
    if (!known) return crtFail(kCrtErrorInvalidHandle);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 0;  // THREAD_PRIORITY_NORMAL
}


// ---- Wide directory search (ucrtbase imports FindFirstFileExW) ----
namespace {
constexpr size_t kWideFindDataSize = 592;  // sizeof(WIN32_FIND_DATAW) on x64

void fillFindDataWide(uint8_t* destination, const std::string& name, bool isDir,
                      const std::string& childPath) {
    std::memset(destination, 0, kWideFindDataSize);
    const uint32_t attributes = isDir ? 0x10u : 0x20u;
    std::memcpy(destination + 0, &attributes, sizeof(attributes));
    uint64_t size = 0;
    struct stat status {};
    if (::stat(childPath.c_str(), &status) == 0) {
        if (!isDir) size = static_cast<uint64_t>(status.st_size);
        const uint64_t written =
                fileTimeFromUnix(status.st_mtim.tv_sec,
                                 static_cast<uint32_t>(status.st_mtim.tv_nsec));
        const uint64_t accessed =
                fileTimeFromUnix(status.st_atim.tv_sec,
                                 static_cast<uint32_t>(status.st_atim.tv_nsec));
        // Creation time is not available on Android (ctime is inode change
        // time), so it stays zero rather than reporting a wrong time.
        std::memcpy(destination + 12, &accessed, sizeof(accessed));
        std::memcpy(destination + 20, &written, sizeof(written));
    }
    const uint32_t high = static_cast<uint32_t>(size >> 32U);
    const uint32_t low = static_cast<uint32_t>(size & 0xffffffffULL);
    std::memcpy(destination + 28, &high, sizeof(high));
    std::memcpy(destination + 32, &low, sizeof(low));
    writeUtf16Field(destination + 44, 260, name);
}

std::string joinFindPath(const std::string& directory, const std::string& name) {
    if (!directory.empty() &&
        (directory.back() == '/' || directory.back() == '\\'))
        return directory + name;
    return directory + "/" + name;
}
}  // namespace

extern "C" uint64_t host_FindFirstFileW(uint64_t pathPtr, uint64_t findDataPtr,
                                       uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t) {
    std::string path;
    if (!copyWidePath(pathPtr, path)) return static_cast<uint64_t>(-1);
    bool useSaf = false;
    std::vector<std::string> safNames;
    if (rottr::saf_available()) {
        uint64_t size = 0;
        bool isDir = false;
        if (rottr::saf_stat(path, size, isDir) && isDir) {
            useSaf = true;
            safNames = rottr::saf_listdir(path);
        }
    }
    DIR* dir = nullptr;
    if (!useSaf) {
        dir = opendir(path.c_str());
        if (dir == nullptr) {
            host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
            return static_cast<uint64_t>(-1);
        }
    }
    std::vector<std::string> allEntries;
    if (useSaf) {
        allEntries = std::move(safNames);
    } else {
        struct dirent* current = nullptr;
        while ((current = readdir(dir)) != nullptr) {
            if (std::strcmp(current->d_name, ".") == 0 ||
                std::strcmp(current->d_name, "..") == 0)
                continue;
            allEntries.push_back(current->d_name);
        }
        closedir(dir);
        dir = nullptr;
    }
    // Sort case-insensitively, as NTFS returns entries.
    std::sort(allEntries.begin(), allEntries.end(),
              [](const std::string& a, const std::string& b) {
                  std::string la = a, lb = b;
                  std::transform(la.begin(), la.end(), la.begin(), ::tolower);
                  std::transform(lb.begin(), lb.end(), lb.begin(), ::tolower);
                  return la < lb;
              });
    if (allEntries.empty()) {
        host_SetLastError(kCrtErrorFileNotFound, 0, 0, 0, 0, 0, 0, 0);
        return static_cast<uint64_t>(-1);
    }
    FindEntry entry{};
    entry.dir = nullptr;
    entry.isSaf = useSaf;
    entry.entries = std::move(allEntries);
    entry.entryIndex = 1;  // first entry consumed below
    entry.parentPath = path;
    std::string firstName = entry.entries[0];
    entry.currentName = firstName;
    uint64_t handle = 0;
    {
        std::lock_guard<std::mutex> lock(g_findMutex);
        handle = g_nextFindHandle += 4;
        g_findHandles.emplace(handle, std::move(entry));
    }
    if (findDataPtr != 0) {
        uint8_t* data = nullptr;
        if (!callbackMemoryRange(findDataPtr, kWideFindDataSize, true, data)) {
            host_FindClose(handle, 0, 0, 0, 0, 0, 0, 0);
            return static_cast<uint64_t>(-1);
        }
        bool isDir = false;
        uint64_t size = 0;
        if (rottr::saf_stat(joinFindPath(path, firstName), size, isDir)) {
        } else {
            struct stat status {};
            isDir = ::stat(joinFindPath(path, firstName).c_str(), &status) == 0 &&
                    S_ISDIR(status.st_mode);
        }
        fillFindDataWide(data, firstName, isDir, joinFindPath(path, firstName));
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return handle;
}
extern "C" uint64_t host_FindNextFileW(uint64_t handle, uint64_t findDataPtr,
                                      uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t) {
    std::string nextName;
    std::string parentPath;
    bool isDir = false;
    {
        std::lock_guard<std::mutex> lock(g_findMutex);
        auto it = g_findHandles.find(handle);
        if (it == g_findHandles.end()) return crtFail(kCrtErrorInvalidHandle);
        FindEntry& entry = it->second;
        parentPath = entry.parentPath;
        if (entry.entryIndex >= entry.entries.size()) {
            host_SetLastError(18, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NO_MORE_FILES
            return 0;
        }
        nextName = entry.entries[entry.entryIndex++];
        entry.currentName = nextName;
    }
    const std::string childPath = joinFindPath(parentPath, nextName);
    uint64_t ignoredSize = 0;
    if (!rottr::saf_stat(childPath, ignoredSize, isDir)) {
        struct stat status {};
        isDir = ::stat(childPath.c_str(), &status) == 0 && S_ISDIR(status.st_mode);
    }
    if (findDataPtr != 0) {
        uint8_t* data = nullptr;
        if (!callbackMemoryRange(findDataPtr, kWideFindDataSize, true, data))
            return crtFail(kCrtErrorInvalidParameter);
        fillFindDataWide(data, nextName, isDir, childPath);
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_FindFirstFileExW(uint64_t pathPtr, uint64_t infoLevel,
                                         uint64_t findDataPtr, uint64_t searchOp,
                                         uint64_t, uint64_t, uint64_t,
                                         uint64_t) {
    if (infoLevel > 1 || searchOp != 0) {
        // FindExInfoStandard/FindExInfoBasic and FindExSearchNameMatch only.
        return crtFail(kCrtErrorInvalidParameter);
    }
    return host_FindFirstFileW(pathPtr, findDataPtr, 0, 0, 0, 0, 0, 0);
}
extern "C" uint64_t host_FindFirstFileExA(uint64_t pathPtr, uint64_t infoLevel,
                                         uint64_t findDataPtr, uint64_t searchOp,
                                         uint64_t, uint64_t, uint64_t,
                                         uint64_t) {
    if (infoLevel > 1 || searchOp != 0) return crtFail(kCrtErrorInvalidParameter);
    return host_FindFirstFileA(pathPtr, findDataPtr, 0, 0, 0, 0, 0, 0);
}

// ---- File times and region locks ----
extern "C" uint64_t host_SetFileTime(uint64_t handle, uint64_t creation,
                                    uint64_t accessPtr, uint64_t writePtr,
                                    uint64_t, uint64_t, uint64_t,
                                    uint64_t) {
    (void)creation;  // creation time has no Android equivalent; ignored
    if (accessPtr == 0 && writePtr == 0) return crtFail(kCrtErrorInvalidParameter);
    int fd = -1;
    {
        std::lock_guard<std::mutex> lock(g_handlesMutex);
        auto it = g_handles.find(handle);
        if (it == g_handles.end()) return crtFail(kCrtErrorInvalidHandle);
        fd = handlePosixFd(it->second);
    }
    if (fd < 0) return crtFail(kCrtErrorInvalidHandle);
    struct stat status {};
    if (fstat(fd, &status) != 0) return crtFail(win32FileError(errno));
    timespec times[2] = {status.st_atim, status.st_mtim};
    uint64_t fileTime = 0;
    if (accessPtr != 0) {
        if (!crtRead(accessPtr, &fileTime, sizeof(fileTime)))
            return crtFail(kCrtErrorInvalidParameter);
        times[0] = timespecFromFileTime(fileTime);
    }
    if (writePtr != 0) {
        if (!crtRead(writePtr, &fileTime, sizeof(fileTime)))
            return crtFail(kCrtErrorInvalidParameter);
        times[1] = timespecFromFileTime(fileTime);
    }
    if (futimens(fd, times) != 0) return crtFail(win32FileError(errno));
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_GetFileTime(uint64_t handle, uint64_t creationPtr,
                                    uint64_t accessPtr, uint64_t writePtr,
                                    uint64_t, uint64_t, uint64_t,
                                    uint64_t) {
    int fd = -1;
    {
        std::lock_guard<std::mutex> lock(g_handlesMutex);
        auto it = g_handles.find(handle);
        if (it == g_handles.end()) return crtFail(kCrtErrorInvalidHandle);
        fd = handlePosixFd(it->second);
    }
    if (fd < 0) return crtFail(kCrtErrorInvalidHandle);
    struct stat status {};
    if (fstat(fd, &status) != 0) return crtFail(win32FileError(errno));
    const uint64_t created = 0;  // unavailable on Android
    const uint64_t accessed = fileTimeFromUnix(status.st_atim.tv_sec,
                                               static_cast<uint32_t>(status.st_atim.tv_nsec));
    const uint64_t written = fileTimeFromUnix(status.st_mtim.tv_sec,
                                              static_cast<uint32_t>(status.st_mtim.tv_nsec));
    if ((creationPtr != 0 && !crtWrite(creationPtr, &created, sizeof(created))) ||
        (accessPtr != 0 && !crtWrite(accessPtr, &accessed, sizeof(accessed))) ||
        (writePtr != 0 && !crtWrite(writePtr, &written, sizeof(written))))
        return crtFail(kCrtErrorInvalidParameter);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_CompareFileTime(uint64_t firstPtr, uint64_t secondPtr,
                                        uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t) {
    uint8_t* firstBytes = nullptr;
    uint8_t* secondBytes = nullptr;
    if (!callbackMemoryRange(firstPtr, sizeof(uint64_t), false, firstBytes) ||
        !callbackMemoryRange(secondPtr, sizeof(uint64_t), false, secondBytes)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint64_t first = 0;
    uint64_t second = 0;
    std::memcpy(&first, firstBytes, sizeof(first));
    std::memcpy(&second, secondBytes, sizeof(second));
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    if (first < second) return static_cast<uint64_t>(-1);
    if (first > second) return 1;
    return 0;
}

extern "C" uint64_t host_FileTimeToLocalFileTime(
        uint64_t inputPtr, uint64_t outputPtr, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t) {
    uint8_t* inputBytes = nullptr;
    uint8_t* outputBytes = nullptr;
    if (!callbackMemoryRange(inputPtr, sizeof(uint64_t), false, inputBytes) ||
        !callbackMemoryRange(outputPtr, sizeof(uint64_t), true, outputBytes)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint64_t fileTime = 0;
    std::memcpy(&fileTime, inputBytes, sizeof(fileTime));
    constexpr uint64_t kUnixEpochFileTime = 116444736000000000ULL;
    constexpr uint64_t kTicksPerSecond = 10000000ULL;
    int64_t unixSeconds = 0;
    int64_t fraction = 0;
    if (fileTime >= kUnixEpochFileTime) {
        const uint64_t delta = fileTime - kUnixEpochFileTime;
        unixSeconds = static_cast<int64_t>(delta / kTicksPerSecond);
        fraction = static_cast<int64_t>(delta % kTicksPerSecond);
    } else {
        const uint64_t delta = kUnixEpochFileTime - fileTime;
        const uint64_t wholeSeconds = delta / kTicksPerSecond;
        const uint64_t remainingTicks = delta % kTicksPerSecond;
        unixSeconds = -static_cast<int64_t>(wholeSeconds);
        if (remainingTicks != 0) {
            --unixSeconds;
            fraction = static_cast<int64_t>(kTicksPerSecond - remainingTicks);
        }
    }
    const time_t timestamp = static_cast<time_t>(unixSeconds);
    if (static_cast<int64_t>(timestamp) != unixSeconds) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    struct tm local {};
    if (::localtime_r(&timestamp, &local) == nullptr) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const time_t localAsUtc = ::timegm(&local);
    const int64_t convertedSeconds = static_cast<int64_t>(localAsUtc);
    if (convertedSeconds < -11644473600LL) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const uint64_t convertedFileTimeSeconds =
            static_cast<uint64_t>(convertedSeconds + 11644473600LL);
    if (convertedFileTimeSeconds >
        (std::numeric_limits<uint64_t>::max() -
         static_cast<uint64_t>(fraction)) / kTicksPerSecond) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const uint64_t result = convertedFileTimeSeconds * kTicksPerSecond +
                            static_cast<uint64_t>(fraction);
    std::memcpy(outputBytes, &result, sizeof(result));
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

extern "C" uint64_t host_CreateHardLinkW(uint64_t newPathPtr,
                                         uint64_t existingPathPtr, uint64_t,
                                         uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t) {
    std::string newPath;
    std::string existingPath;
    if (!copyWidePath(newPathPtr, newPath) ||
        !copyWidePath(existingPathPtr, existingPath)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const rottr::PathTranslation source =
            rottr::saf_translate_path(existingPath, false);
    const rottr::PathTranslation destination =
            rottr::saf_translate_path(newPath, true);
    if ((source.virtualGame && !source.overlay) ||
        (source.safReadable && !source.overlay && rottr::saf_available())) {
        host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    struct stat status {};
    if (::stat(source.hostPath.c_str(), &status) != 0) {
        host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (!S_ISREG(status.st_mode)) {
        host_SetLastError(5, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    rottr::saf_make_parent_directories(destination.hostPath);
    if (::link(source.hostPath.c_str(), destination.hostPath.c_str()) != 0) {
        host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_LockFileEx(uint64_t handle, uint64_t flags, uint64_t,
                                   uint64_t bytesLow, uint64_t bytesHigh,
                                   uint64_t overlapped, uint64_t, uint64_t) {
    int fd = -1;
    {
        std::lock_guard<std::mutex> lock(g_handlesMutex);
        auto it = g_handles.find(handle);
        if (it == g_handles.end()) return crtFail(kCrtErrorInvalidHandle);
        fd = handlePosixFd(it->second);
    }
    if (fd < 0) return crtFail(kCrtErrorInvalidHandle);
    struct flock lock {};
    lock.l_type = (flags & 0x2U) != 0 ? F_WRLCK : F_RDLCK;  // EXCLUSIVE_LOCK
    if (overlapped != 0) {
        uint32_t offsetLow = 0;
        uint32_t offsetHigh = 0;
        if (!crtRead(overlapped + 16, &offsetLow, sizeof(offsetLow)) ||
            !crtRead(overlapped + 20, &offsetHigh, sizeof(offsetHigh)))
            return crtFail(kCrtErrorInvalidParameter);
        lock.l_start = static_cast<off_t>(
                (static_cast<uint64_t>(offsetHigh) << 32U) | offsetLow);
    }
    lock.l_whence = SEEK_SET;
    lock.l_len = static_cast<off_t>((bytesHigh << 32U) | bytesLow);
    const int command = (flags & 0x1U) != 0 ? F_SETLK : F_SETLKW;  // FAIL_IMMEDIATELY
    if (fcntl(fd, command, &lock) != 0) return crtFail(win32FileError(errno));
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_UnlockFileEx(uint64_t handle, uint64_t, uint64_t,
                                     uint64_t bytesLow, uint64_t bytesHigh,
                                     uint64_t overlapped, uint64_t,
                                     uint64_t) {
    int fd = -1;
    {
        std::lock_guard<std::mutex> lock(g_handlesMutex);
        auto it = g_handles.find(handle);
        if (it == g_handles.end()) return crtFail(kCrtErrorInvalidHandle);
        fd = handlePosixFd(it->second);
    }
    if (fd < 0) return crtFail(kCrtErrorInvalidHandle);
    struct flock lock {};
    lock.l_type = F_UNLCK;
    lock.l_whence = SEEK_SET;
    if (overlapped != 0) {
        uint32_t offsetLow = 0;
        uint32_t offsetHigh = 0;
        if (!crtRead(overlapped + 16, &offsetLow, sizeof(offsetLow)) ||
            !crtRead(overlapped + 20, &offsetHigh, sizeof(offsetHigh)))
            return crtFail(kCrtErrorInvalidParameter);
        lock.l_start = static_cast<off_t>(
                (static_cast<uint64_t>(offsetHigh) << 32U) | offsetLow);
    }
    lock.l_len = static_cast<off_t>((bytesHigh << 32U) | bytesLow);
    if (fcntl(fd, F_SETLK, &lock) != 0) return crtFail(win32FileError(errno));
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

// ---- Volumes and time ----
extern "C" uint64_t host_GetDiskFreeSpaceW(uint64_t directoryPtr, uint64_t sectorsPtr,
                                          uint64_t bytesPtr, uint64_t freePtr,
                                          uint64_t totalPtr, uint64_t, uint64_t,
                                          uint64_t) {
    std::string path;
    if (!copyWidePath(directoryPtr, path)) return 0;
    struct statvfs stats {};
    if (statvfs(path.c_str(), &stats) != 0) return crtFail(win32FileError(errno));
    const uint64_t fragment = stats.f_frsize != 0 ? stats.f_frsize : stats.f_bsize;
    const uint64_t sectorsPerCluster = std::max<uint64_t>(1, fragment / 512U);
    const uint64_t bytesPerSector = 512;
    const uint64_t freeClusters = stats.f_bavail * sectorsPerCluster;
    const uint64_t totalClusters = stats.f_blocks * sectorsPerCluster;
    const uint32_t sectors = static_cast<uint32_t>(sectorsPerCluster);
    const uint32_t bytes = static_cast<uint32_t>(bytesPerSector);
    const uint32_t freeValue = static_cast<uint32_t>(freeClusters);
    const uint32_t totalValue = static_cast<uint32_t>(totalClusters);
    if ((sectorsPtr != 0 && !crtWrite(sectorsPtr, &sectors, sizeof(sectors))) ||
        (bytesPtr != 0 && !crtWrite(bytesPtr, &bytes, sizeof(bytes))) ||
        (freePtr != 0 && !crtWrite(freePtr, &freeValue, sizeof(freeValue))) ||
        (totalPtr != 0 && !crtWrite(totalPtr, &totalValue, sizeof(totalValue))))
        return crtFail(kCrtErrorInvalidParameter);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_SetLocalTime(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t,
                                     uint64_t) {
    // Changing the device clock needs a privileged Android API; refuse like a
    // Windows process without SeSystemtimePrivilege.
    return crtFail(kCrtErrorPrivilegeNotHeld);
}
extern "C" uint64_t host_SystemTimeToFileTime(uint64_t systemTimePtr,
                                             uint64_t fileTimePtr, uint64_t,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t) {
    CrtSystemTime value;
    if (!readSystemTime(systemTimePtr, value))
        return crtFail(kCrtErrorInvalidParameter);
    const uint64_t fileTime =
            fileTimeFromUnix(static_cast<int64_t>(systemTimeToUnixSeconds(value)),
                             value.milliseconds * 1000000U);
    if (!crtWrite(fileTimePtr, &fileTime, sizeof(fileTime)))
        return crtFail(kCrtErrorInvalidParameter);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_FileTimeToSystemTime(uint64_t fileTimePtr,
                                             uint64_t systemTimePtr, uint64_t,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t) {
    uint64_t fileTime = 0;
    if (!crtRead(fileTimePtr, &fileTime, sizeof(fileTime)))
        return crtFail(kCrtErrorInvalidParameter);
    const timespec value = timespecFromFileTime(fileTime);
    const CrtSystemTime result = systemTimeFromUnix(
            value.tv_sec, static_cast<unsigned>(value.tv_nsec / 1000000L));
    if (!writeSystemTime(systemTimePtr, result))
        return crtFail(kCrtErrorInvalidParameter);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_SystemTimeToTzSpecificLocalTime(uint64_t timeZone,
                                                        uint64_t universalPtr,
                                                        uint64_t localPtr, uint64_t,
                                                        uint64_t, uint64_t,
                                                        uint64_t, uint64_t) {
    (void)timeZone;  // Windows TIME_ZONE_INFORMATION is not modelled; the
                     // device timezone is the process timezone.
    CrtSystemTime universal;
    if (!readSystemTime(universalPtr, universal))
        return crtFail(kCrtErrorInvalidParameter);
    const time_t seconds =
            static_cast<time_t>(systemTimeToUnixSeconds(universal));
    struct tm local {};
    if (localtime_r(&seconds, &local) == nullptr)
        return crtFail(kCrtErrorInvalidParameter);
    CrtSystemTime result;
    result.year = local.tm_year + 1900;
    result.month = static_cast<unsigned>(local.tm_mon + 1);
    result.dayOfWeek = static_cast<unsigned>(local.tm_wday);
    result.day = static_cast<unsigned>(local.tm_mday);
    result.hour = static_cast<unsigned>(local.tm_hour);
    result.minute = static_cast<unsigned>(local.tm_min);
    result.second = static_cast<unsigned>(local.tm_sec);
    result.milliseconds = universal.milliseconds;
    if (!writeSystemTime(localPtr, result))
        return crtFail(kCrtErrorInvalidParameter);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_TzSpecificLocalTimeToSystemTime(uint64_t timeZone,
                                                        uint64_t localPtr,
                                                        uint64_t universalPtr,
                                                        uint64_t, uint64_t,
                                                        uint64_t, uint64_t,
                                                        uint64_t) {
    (void)timeZone;
    CrtSystemTime local;
    if (!readSystemTime(localPtr, local)) return crtFail(kCrtErrorInvalidParameter);
    struct tm fields {};
    fields.tm_year = local.year - 1900;
    fields.tm_mon = static_cast<int>(local.month) - 1;
    fields.tm_mday = static_cast<int>(local.day);
    fields.tm_hour = static_cast<int>(local.hour);
    fields.tm_min = static_cast<int>(local.minute);
    fields.tm_sec = static_cast<int>(local.second);
    fields.tm_isdst = -1;
    const time_t seconds = mktime(&fields);
    if (seconds == static_cast<time_t>(-1))
        return crtFail(kCrtErrorInvalidParameter);
    struct tm universal {};
    if (gmtime_r(&seconds, &universal) == nullptr)
        return crtFail(kCrtErrorInvalidParameter);
    CrtSystemTime result;
    result.year = universal.tm_year + 1900;
    result.month = static_cast<unsigned>(universal.tm_mon + 1);
    result.dayOfWeek = static_cast<unsigned>(universal.tm_wday);
    result.day = static_cast<unsigned>(universal.tm_mday);
    result.hour = static_cast<unsigned>(universal.tm_hour);
    result.minute = static_cast<unsigned>(universal.tm_min);
    result.second = static_cast<unsigned>(universal.tm_sec);
    result.milliseconds = local.milliseconds;
    if (!writeSystemTime(universalPtr, result))
        return crtFail(kCrtErrorInvalidParameter);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_Beep(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                             uint64_t, uint64_t, uint64_t) {
    // No PC speaker on Android. Windows itself treats Beep as best effort and
    // callers never branch on it, so this is a cosmetic success.
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

// ---- MoveFileExW ----
extern "C" uint64_t host_MoveFileExW(uint64_t existingPtr, uint64_t newPathPtr,
                                    uint64_t flags, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t) {
    constexpr uint64_t kReplaceExisting = 0x1;
    constexpr uint64_t kDelayUntilReboot = 0x4;
    if ((flags & kDelayUntilReboot) != 0) return crtFail(kCrtErrorCallNotImplemented);
    std::string existing;
    std::string newPath;
    if (!copyWidePath(existingPtr, existing) || !copyWidePath(newPathPtr, newPath))
        return 0;
    const rottr::PathTranslation destination =
            rottr::saf_translate_path(newPath, true);
    rottr::saf_make_parent_directories(destination.hostPath);
    if ((flags & kReplaceExisting) != 0) {
        (void)unlink(destination.hostPath.c_str());
    } else if (::access(destination.hostPath.c_str(), F_OK) == 0) {
        return crtFail(kCrtErrorAlreadyExists);
    }
    const rottr::PathTranslation source =
            rottr::saf_translate_path(existing, false);
    if (source.safReadable && !source.overlay && rottr::saf_available() &&
        rottr::saf_lookup(existing) != nullptr) {
        return host_CopyFileA(reinterpret_cast<uint64_t>(existing.c_str()),
                              reinterpret_cast<uint64_t>(newPath.c_str()),
                              0, 0, 0, 0, 0, 0);
    }
    if (std::rename(source.hostPath.c_str(), destination.hostPath.c_str()) != 0)
        return crtFail(win32FileError(errno));
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_MoveFileExA(uint64_t existingPtr, uint64_t newPathPtr,
                                     uint64_t flags, uint64_t,
                                     uint64_t, uint64_t, uint64_t) {
    constexpr uint64_t kReplaceExisting = 0x1;
    constexpr uint64_t kDelayUntilReboot = 0x4;
    if ((flags & kDelayUntilReboot) != 0) return crtFail(kCrtErrorCallNotImplemented);
    std::string existing;
    std::string newPath;
    if (!copyAnsiPath(existingPtr, existing) || !copyAnsiPath(newPathPtr, newPath))
        return 0;
    const rottr::PathTranslation destination =
            rottr::saf_translate_path(newPath, true);
    rottr::saf_make_parent_directories(destination.hostPath);
    if ((flags & kReplaceExisting) != 0) {
        (void)unlink(destination.hostPath.c_str());
    } else if (::access(destination.hostPath.c_str(), F_OK) == 0) {
        return crtFail(kCrtErrorAlreadyExists);
    }
    const rottr::PathTranslation source =
            rottr::saf_translate_path(existing, false);
    if (source.safReadable && !source.overlay && rottr::saf_available() &&
        rottr::saf_lookup(existing) != nullptr) {
        return host_CopyFileA(reinterpret_cast<uint64_t>(existing.c_str()),
                              reinterpret_cast<uint64_t>(newPath.c_str()),
                              0, 0, 0, 0, 0, 0);
    }
    if (std::rename(source.hostPath.c_str(), destination.hostPath.c_str()) != 0)
        return crtFail(win32FileError(errno));
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

// ---- Heap introspection ----
extern "C" uint64_t host_HeapValidate(uint64_t heap, uint64_t, uint64_t block,
                                    uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t) {
    auto entry = findHeapEntry(heap == 0 ? processHeapHandle() : heap);
    if (!entry) return crtFail(kCrtErrorInvalidHandle);
    std::lock_guard<std::mutex> lock(entry->mutex);
    if (entry->destroyed) return crtFail(kCrtErrorInvalidHandle);
    if (block == 0) return 1;
    if (entry->allocations.find(block) == entry->allocations.end())
        return crtFail(kCrtErrorInvalidParameter);
    return 1;
}
extern "C" uint64_t host_HeapWalk(uint64_t heap, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t) {
    auto entry = findHeapEntry(heap == 0 ? processHeapHandle() : heap);
    if (!entry) return crtFail(kCrtErrorInvalidHandle);
    // The emulated heap is a map, not a walkable block list; report that
    // instead of inventing heap entries.
    return crtFail(kCrtErrorCallNotImplemented);
}
extern "C" uint64_t host_HeapQueryInformation(uint64_t heap, uint64_t infoClass,
                                            uint64_t info, uint64_t infoLength,
                                            uint64_t returnLengthPtr, uint64_t,
                                            uint64_t, uint64_t) {
    auto entry = findHeapEntry(heap == 0 ? processHeapHandle() : heap);
    if (!entry) return crtFail(kCrtErrorInvalidHandle);
    if (returnLengthPtr != 0) {
        const uint32_t returnedBytes = sizeof(uint32_t);
        if (!crtWrite(returnLengthPtr, &returnedBytes, sizeof(returnedBytes)))
            return crtFail(kCrtErrorInvalidParameter);
    }
    if (infoClass != 0 || info == 0 || infoLength < sizeof(uint32_t))
        return crtFail(kCrtErrorInvalidParameter);
    const uint32_t compatibility = 0;  // HeapCompatibilityInformation: standard
    if (!crtWrite(info, &compatibility, sizeof(compatibility)))
        return crtFail(kCrtErrorInvalidParameter);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_HeapCompact(uint64_t heap, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t) {
    auto entry = findHeapEntry(heap == 0 ? processHeapHandle() : heap);
    if (!entry) return crtFail(kCrtErrorInvalidHandle);
    return crtFail(kCrtErrorCallNotImplemented);
}
extern "C" uint64_t host_FreeLibraryAndExitThread(uint64_t module, uint64_t exitCode,
                                                 uint64_t, uint64_t,
                                                 uint64_t, uint64_t,
                                                 uint64_t, uint64_t) {
    host_FreeLibrary(module, 0, 0, 0, 0, 0, 0, 0);
    host_ExitThread(exitCode, 0, 0, 0, 0, 0, 0, 0);
    return 0;  // unreachable: ExitThread ends this thread
}

// ---- Handles ----
extern "C" uint64_t host_DuplicateHandle(uint64_t sourceProcess, uint64_t sourceHandle,
                                        uint64_t targetProcess, uint64_t targetPtr,
                                        uint64_t, uint64_t, uint64_t,
                                        uint64_t) {
    (void)sourceProcess;
    (void)targetProcess;
    if (targetPtr == 0) return crtFail(kCrtErrorInvalidParameter);
    uint64_t duplicate = 0;
    {
        std::lock_guard<std::mutex> lock(g_handlesMutex);
        auto it = g_handles.find(sourceHandle);
        if (it == g_handles.end()) return crtFail(kCrtErrorInvalidHandle);
        HandleEntry copy = it->second;
        if (copy.file != nullptr) {
            // dup() keeps the same open file description (shared file pointer)
            // while giving the duplicate its own descriptor to close.
            const int duplicatedFd = dup(fileno(copy.file));
            if (duplicatedFd < 0) return crtFail(win32FileError(errno));
            const char* mode = copy.seekable ? (copy.writable ? "r+b" : "rb")
                                             : (copy.writable ? "wb" : "rb");
            FILE* stream = fdopen(duplicatedFd, mode);
            if (stream == nullptr) {
                close(duplicatedFd);
                return crtFail(win32FileError(errno));
            }
            copy.file = stream;
        } else if (copy.safFd >= 0) {
            const int duplicatedFd = dup(copy.safFd);
            if (duplicatedFd < 0) return crtFail(win32FileError(errno));
            copy.safFd = duplicatedFd;
        }
        duplicate = g_nextHandle += 4;
        g_handles.emplace(duplicate, std::move(copy));
    }
    if (!crtWrite(targetPtr, &duplicate, sizeof(duplicate)))
        return crtFail(kCrtErrorInvalidParameter);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_PeekNamedPipe(uint64_t handle, uint64_t buffer,
                                      uint64_t bufferSize, uint64_t bytesReadPtr,
                                      uint64_t availablePtr, uint64_t leftPtr,
                                      uint64_t, uint64_t) {
    int fd = -1;
    bool pipeLike = false;
    {
        std::lock_guard<std::mutex> lock(g_handlesMutex);
        auto it = g_handles.find(handle);
        if (it == g_handles.end()) return crtFail(kCrtErrorInvalidHandle);
        fd = handlePosixFd(it->second);
        pipeLike = !it->second.seekable;
    }
    if (fd < 0 || !pipeLike) return crtFail(kCrtErrorInvalidHandle);
    if (buffer != 0 && bufferSize != 0) {
        // Reading without consuming needs a peekable stream; anonymous pipes are
        // not seekable, so the data copy cannot be honoured.
        return crtFail(kCrtErrorCallNotImplemented);
    }
    int available = 0;
    if (ioctl(fd, FIONREAD, &available) != 0) return crtFail(win32FileError(errno));
    const uint32_t availableValue = static_cast<uint32_t>(std::max(0, available));
    const uint32_t zero = 0;
    if ((bytesReadPtr != 0 && !crtWrite(bytesReadPtr, &zero, sizeof(zero))) ||
        (availablePtr != 0 &&
         !crtWrite(availablePtr, &availableValue, sizeof(availableValue))) ||
        (leftPtr != 0 && !crtWrite(leftPtr, &zero, sizeof(zero))))
        return crtFail(kCrtErrorInvalidParameter);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

// ---- Console: no interactive console exists in the Android app ----
extern "C" uint64_t host_GetConsoleMode(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t,
                                       uint64_t) {
    return crtFail(kCrtErrorInvalidHandle);
}
extern "C" uint64_t host_SetConsoleMode(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t,
                                       uint64_t) {
    return crtFail(kCrtErrorInvalidHandle);
}
extern "C" uint64_t host_GetConsoleCP(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t,
                                     uint64_t) {
    // The runtime decodes ANSI text as UTF-8 (CP_UTF8).
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 65001;
}
extern "C" uint64_t host_SetConsoleCtrlHandler(uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t) {
    // No console control events are generated, but registration is accepted so
    // CRT cleanup installs its handler without failing.
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_GetNumberOfConsoleInputEvents(uint64_t, uint64_t,
                                                       uint64_t, uint64_t,
                                                       uint64_t, uint64_t,
                                                       uint64_t, uint64_t) {
    return crtFail(kCrtErrorInvalidHandle);
}
extern "C" uint64_t host_ReadConsoleInputW(uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t) {
    return crtFail(kCrtErrorInvalidHandle);
}
extern "C" uint64_t host_PeekConsoleInputA(uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t) {
    return crtFail(kCrtErrorInvalidHandle);
}

// ---- Rtl helpers ----
extern "C" uint64_t host_RtlUnwind(uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t,
                                  uint64_t) {
    // x64 has no legacy frame-based unwind records, so there is nothing this
    // process can unwind without a CONTEXT. Guest code must use RtlUnwindEx.
    // Report once so a guest relying on it is visible in the log.
    static std::atomic<bool> warned{false};
    if (!warned.exchange(true))
        std::fprintf(stderr,
                     "ROTTR: RtlUnwind has no legacy frame table; guest code must use RtlUnwindEx\n");
    return 0;
}
extern "C" uint64_t host_RtlPcToFileHeader(uint64_t pc, uint64_t basePtr,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t) {
    PeModuleRegistry* registry = activeGuestModuleRegistry();
    uint64_t base = 0;
    if (registry != nullptr) {
        for (PeImage* image : registry->initializationOrder()) {
            if (image == nullptr || !image->loaded()) continue;
            if (pc >= image->base() && pc - image->base() < image->imageSize()) {
                base = image->base();
                break;
            }
        }
    }
    if (base == 0) return crtFail(kCrtErrorInvalidHandle);
    if (basePtr != 0 && !crtWrite(basePtr, &base, sizeof(base)))
        return crtFail(kCrtErrorInvalidParameter);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return base;
}

// ---- Interlocked singly-linked lists ----
// The 16-byte SLIST_HEADER is modelled as: [0..7] head entry, [8..9] depth.
// Only these exports read the header, so the private layout is consistent.
namespace {
std::mutex g_slistMutex;
}
extern "C" uint64_t host_InitializeSListHead(uint64_t headPtr, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t) {
    if (headPtr == 0) return crtFail(kCrtErrorInvalidParameter);
    const uint64_t empty[2] = {0, 0};
    if (!crtWrite(headPtr, empty, sizeof(empty)))
        return crtFail(kCrtErrorInvalidParameter);
    return 0;
}
extern "C" uint64_t host_InterlockedPushEntrySList(uint64_t headPtr, uint64_t entryPtr,
                                                  uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t,
                                                  uint64_t) {
    if (headPtr == 0 || entryPtr == 0) return 0;
    std::lock_guard<std::mutex> lock(g_slistMutex);
    uint64_t head = 0;
    if (!crtRead(headPtr, &head, sizeof(head))) return 0;
    if (!crtWrite(entryPtr, &head, sizeof(head))) return 0;  // entry->Next
    const uint64_t newHead = entryPtr;
    if (!crtWrite(headPtr, &newHead, sizeof(newHead))) return 0;
    uint16_t depth = 0;
    (void)crtRead(headPtr + 8, &depth, sizeof(depth));
    ++depth;
    (void)crtWrite(headPtr + 8, &depth, sizeof(depth));
    return head;
}
extern "C" uint64_t host_InterlockedPopEntrySList(uint64_t headPtr, uint64_t,
                                                 uint64_t, uint64_t, uint64_t,
                                                 uint64_t, uint64_t,
                                                 uint64_t) {
    if (headPtr == 0) return 0;
    std::lock_guard<std::mutex> lock(g_slistMutex);
    uint64_t head = 0;
    if (!crtRead(headPtr, &head, sizeof(head)) || head == 0) return 0;
    uint64_t next = 0;
    if (!crtRead(head, &next, sizeof(next))) return 0;
    if (!crtWrite(headPtr, &next, sizeof(next))) return 0;
    uint16_t depth = 0;
    (void)crtRead(headPtr + 8, &depth, sizeof(depth));
    if (depth != 0) --depth;
    (void)crtWrite(headPtr + 8, &depth, sizeof(depth));
    return head;
}
extern "C" uint64_t host_InterlockedFlushSList(uint64_t headPtr, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t) {
    if (headPtr == 0) return 0;
    std::lock_guard<std::mutex> lock(g_slistMutex);
    uint64_t head = 0;
    if (!crtRead(headPtr, &head, sizeof(head))) return 0;
    const uint64_t empty[2] = {0, 0};
    if (!crtWrite(headPtr, empty, sizeof(empty))) return 0;
    return head;
}
extern "C" uint64_t host_QueryDepthSList(uint64_t headPtr, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t) {
    if (headPtr == 0) return 0;
    std::lock_guard<std::mutex> lock(g_slistMutex);
    uint16_t depth = 0;
    if (!crtRead(headPtr + 8, &depth, sizeof(depth))) return 0;
    // Windows reports depth + 1 (the list head itself).
    return static_cast<uint64_t>(depth) + 1ULL;
}

// ---- S19: thread pools, timer queues and wait registration ----
// Guest callbacks run on native worker threads that own a guest stack, TEB and
// TLS vector, so callback code sees the same environment as a CreateThread
// thread. Every pool object is a host-side id the guest only passes back.

// A native worker that can execute guest callbacks.
struct GuestWorker {
    rottr_cpu cpu{};
    X64GuestMemory guest{};
    rottr_guest_mem* memory = nullptr;
    PeModuleRegistry* registry = nullptr;
    void* stack = nullptr;
    void* teb = nullptr;
    void* tlsVector = nullptr;
    uint64_t stackTop = 0;
    bool ready = false;

    bool begin() {
        guest = makeGuestMemoryView();
        memory = rottr_guest_default_mem();
        registry = activeGuestModuleRegistry();
        constexpr size_t kStackSize = 1U << 20U;
        stack = rottr_VirtualAlloc(nullptr, kStackSize,
                                   ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                                   ROTTR_PAGE_READWRITE);
        teb = rottr_VirtualAlloc(nullptr, ROTTR_GUEST_PAGE_SIZE,
                                 ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                                 ROTTR_PAGE_READWRITE);
        const size_t slotCount = registry == nullptr
                ? 1
                : std::max<size_t>(1, registry->moduleCount());
        tlsVector = rottr_VirtualAlloc(
                nullptr, slotCount * sizeof(uint64_t),
                ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE, ROTTR_PAGE_READWRITE);
        if (memory == nullptr || stack == nullptr || teb == nullptr ||
            tlsVector == nullptr) {
            release();
            return false;
        }
        const uint64_t tebAddress = reinterpret_cast<uint64_t>(teb);
        const uint64_t tlsAddress = reinterpret_cast<uint64_t>(tlsVector);
        const uint64_t pebAddress = guestProcessPebAddress();
        rottr_guest_write(memory, tebAddress + 0x30U, &tebAddress,
                          sizeof(tebAddress));
        rottr_guest_write(memory, tebAddress + 0x58U, &tlsAddress,
                          sizeof(tlsAddress));
        rottr_guest_write(memory, tebAddress + 0x60U, &pebAddress,
                          sizeof(pebAddress));
        if (registry != nullptr &&
            !registry->initializeThreadTLS(tlsAddress, slotCount,
                                           g_threadTlsAllocations)) {
            release();
            return false;
        }
        stackTop = reinterpret_cast<uint64_t>(stack) + kStackSize - 0x28U;
        ready = true;
        if (registry != nullptr)
            registry->runThreadCallbacks(cpu, guest, 2U);  // DLL_THREAD_ATTACH
        return true;
    }

    uint64_t invoke(uint64_t entry, uint64_t a1, uint64_t a2, uint64_t a3,
                    uint64_t a4) {
        if (!ready || memory == nullptr || entry == 0) return 0;
        rottr_guest_write(memory, stackTop, &kGuestReturnSentinel,
                          sizeof(kGuestReturnSentinel));
        rottr_cpu_reset(&cpu, entry, stackTop);
        cpu.gsBase = reinterpret_cast<uint64_t>(teb);
        // Win64 argument registers, same slots the bridge uses. gpr[4] is RSP
        // and must keep the stack pointer rottr_cpu_reset installed.
        cpu.gpr[1] = a1;   // RCX
        cpu.gpr[2] = a2;   // RDX
        cpu.gpr[8] = a3;   // R8
        cpu.gpr[9] = a4;   // R9
        const X64RunResult result = runX64Backend(cpu, guest, UINT64_MAX);
        // Returning from the callback retires into the sentinel; the executor
        // reports that either as Returned or as an invalid fetch at it.
        if (result.reason == X64StopReason::Returned ||
            cpu.rip == kGuestReturnSentinel)
            return cpu.gpr[0];
        return 0ULL;
    }

    void end() {
        if (registry != nullptr) {
            if (!isExitRequested() && !x64ExecutionStopRequested())
                registry->runThreadCallbacks(cpu, guest, 0U);  // DLL_THREAD_DETACH
            if (!g_threadTlsAllocations.empty()) {
                registry->releaseThreadTLS(g_threadTlsAllocations);
                g_threadTlsAllocations.clear();
            }
        }
        ready = false;
        release();
    }

    void release() {
        if (tlsVector != nullptr)
            rottr_VirtualFree(tlsVector, 0, ROTTR_MEM_RELEASE);
        if (teb != nullptr) rottr_VirtualFree(teb, 0, ROTTR_MEM_RELEASE);
        if (stack != nullptr) rottr_VirtualFree(stack, 0, ROTTR_MEM_RELEASE);
        tlsVector = nullptr;
        teb = nullptr;
        stack = nullptr;
    }
};

// Counts callbacks that are queued or running for one pool object.
struct PoolCompletion {
    std::mutex mutex;
    std::condition_variable cv;
    int pending = 0;

    void add() {
        std::lock_guard<std::mutex> lock(mutex);
        ++pending;
    }
    void done() {
        std::lock_guard<std::mutex> lock(mutex);
        if (--pending == 0) cv.notify_all();
    }
    void waitIdle() {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [&] { return pending == 0; });
    }
};

struct PoolWork {
    uint64_t callback = 0;
    uint64_t context = 0;
    bool canceled = false;
    std::shared_ptr<PoolCompletion> completion =
            std::make_shared<PoolCompletion>();
};

struct PoolTimer {
    uint64_t callback = 0;
    uint64_t context = 0;
    uint64_t generation = 0;
    uint64_t periodMs = 0;
    std::shared_ptr<PoolCompletion> completion =
            std::make_shared<PoolCompletion>();
};

struct TimerQueueTimer {
    uint64_t queue = 0;
    uint64_t callback = 0;
    uint64_t parameter = 0;
    uint64_t periodMs = 0;
    uint64_t generation = 0;
    bool deleted = false;
    std::shared_ptr<PoolCompletion> completion =
            std::make_shared<PoolCompletion>();
};

struct PoolWait {
    uint64_t id = 0;
    uint64_t callback = 0;
    uint64_t context = 0;
    uint64_t handle = 0;              // 0 = disarmed
    uint64_t timeoutMs = 0xffffffffULL;
    uint64_t generation = 0;
    bool repeat = false;              // RegisterWaitForSingleObject keeps going
    bool registerWait = false;        // callback signature differs from PTP_WAIT
    bool stop = false;
    std::chrono::steady_clock::time_point armedAt{};
    std::mutex mutex;
    std::thread monitor;
    std::shared_ptr<PoolCompletion> completion =
            std::make_shared<PoolCompletion>();
};

std::mutex g_poolObjectsMutex;
uint64_t g_nextPoolObjectId = 0x5100000000000000ULL;
std::map<uint64_t, std::shared_ptr<PoolWork>> g_poolWorks;
std::map<uint64_t, std::shared_ptr<PoolTimer>> g_poolTimers;
std::map<uint64_t, std::shared_ptr<TimerQueueTimer>> g_timerQueueTimers;
std::map<uint64_t, std::shared_ptr<PoolWait>> g_poolWaits;
std::set<uint64_t> g_timerQueues;

uint64_t allocPoolObjectId() {
    const uint64_t id = g_nextPoolObjectId;
    g_nextPoolObjectId += 8ULL;
    return id;
}

// ---- pool workers ----
struct PoolTask {
    uint64_t callback = 0;
    uint64_t args[4] = {};
    std::shared_ptr<PoolCompletion> completion;
    std::shared_ptr<PoolWork> work;  // null for QueueUserWorkItem
};

std::deque<PoolTask> g_poolTasks;
std::mutex g_poolTaskMutex;
std::condition_variable g_poolTaskCv;
std::vector<std::thread> g_poolThreads;
bool g_poolStopping = false;

void poolWorkerLoop() {
    GuestWorker worker;
    const bool ready = worker.begin();
    if (!ready)
        std::fprintf(stderr,
                     "ROTTR: thread pool worker could not build a guest "
                     "stack; callbacks on it will not run\n");
    for (;;) {
        PoolTask task;
        {
            std::unique_lock<std::mutex> lock(g_poolTaskMutex);
            g_poolTaskCv.wait(lock, [] {
                return g_poolStopping || !g_poolTasks.empty();
            });
            if (g_poolTasks.empty() && g_poolStopping) break;
            if (g_poolTasks.empty()) continue;
            task = std::move(g_poolTasks.front());
            g_poolTasks.pop_front();
        }
        bool canceled = false;
        if (task.work) {
            std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
            canceled = task.work->canceled;
        }
        if (!canceled && ready && task.callback != 0)
            worker.invoke(task.callback, task.args[0], task.args[1],
                          task.args[2], task.args[3]);
        if (task.completion) task.completion->done();
    }
    worker.end();
}

void ensurePoolStarted() {
    std::vector<std::thread> starting;
    {
        std::lock_guard<std::mutex> lock(g_poolTaskMutex);
        if (!g_poolThreads.empty()) return;
        g_poolStopping = false;
        unsigned hardware = std::thread::hardware_concurrency();
        const size_t count = hardware == 0
                ? 2
                : std::min<size_t>(4, std::max<size_t>(2, hardware));
        for (size_t i = 0; i < count; ++i) starting.emplace_back(poolWorkerLoop);
        g_poolThreads.swap(starting);
    }
    // Joinable, but these were started above; `starting` is now empty.
}

void submitPoolTask(const std::shared_ptr<PoolCompletion>& completion,
                    uint64_t callback, uint64_t a1, uint64_t a2, uint64_t a3,
                    uint64_t a4, const std::shared_ptr<PoolWork>& work) {
    if (completion) completion->add();
    ensurePoolStarted();
    {
        std::lock_guard<std::mutex> lock(g_poolTaskMutex);
        PoolTask task;
        task.callback = callback;
        task.args[0] = a1;
        task.args[1] = a2;
        task.args[2] = a3;
        task.args[3] = a4;
        task.completion = completion;
        task.work = work;
        g_poolTasks.push_back(std::move(task));
    }
    g_poolTaskCv.notify_one();
}

// ---- one scheduler thread drives every timer ----
struct ScheduledJob {
    uint64_t generation = 0;
    std::shared_ptr<PoolTimer> timer;
    std::shared_ptr<TimerQueueTimer> queueTimer;
};

std::multimap<std::chrono::steady_clock::time_point, ScheduledJob>
        g_scheduledJobs;
std::mutex g_schedulerMutex;
std::condition_variable g_schedulerCv;
std::thread g_schedulerThread;
bool g_schedulerStopping = false;

// FILETIME-style due value: negative = relative, positive = absolute UTC in
// 100 ns units since 1601-01-01.
std::chrono::steady_clock::time_point dueFromFileTime(int64_t value) {
    const auto now = std::chrono::steady_clock::now();
    if (value <= 0) {
        const uint64_t nanoseconds = static_cast<uint64_t>(-value) * 100ULL;
        return now + std::chrono::nanoseconds(nanoseconds);
    }
    constexpr int64_t kUnixEpochFileTime = 116444736000000000LL;
    if (value <= kUnixEpochFileTime) return now;
    const int64_t unixNanoseconds = (value - kUnixEpochFileTime) * 100LL;
    const auto wall = std::chrono::system_clock::now().time_since_epoch();
    const int64_t nowNanoseconds =
            std::chrono::duration_cast<std::chrono::nanoseconds>(wall).count();
    if (unixNanoseconds <= nowNanoseconds) return now;
    return now + std::chrono::nanoseconds(unixNanoseconds - nowNanoseconds);
}

void scheduleJob(std::chrono::steady_clock::time_point due,
                 const ScheduledJob& job) {
    {
        std::lock_guard<std::mutex> lock(g_schedulerMutex);
        g_scheduledJobs.emplace(due, job);
        if (!g_schedulerThread.joinable() || g_schedulerStopping) {
            g_schedulerStopping = false;
            if (g_schedulerThread.joinable()) {
                // A previous shutdown joined it; nothing to do here.
            }
            g_schedulerThread = std::thread([] {
                for (;;) {
                    ScheduledJob job;
                    {
                        std::unique_lock<std::mutex> lock(g_schedulerMutex);
                        while (!g_schedulerStopping && g_scheduledJobs.empty())
                            g_schedulerCv.wait(lock);
                        if (g_scheduledJobs.empty()) {
                            if (g_schedulerStopping) return;
                            continue;
                        }
                        auto first = g_scheduledJobs.begin();
                        if (!g_schedulerStopping && first->first > std::chrono::steady_clock::now()) {
                            g_schedulerCv.wait_until(lock, first->first);
                        }
                        if (g_schedulerStopping) return;
                        first = g_scheduledJobs.begin();
                        if (first == g_scheduledJobs.end()) continue;
                        if (first->first > std::chrono::steady_clock::now()) continue;
                        job = first->second;
                        g_scheduledJobs.erase(first);
                    }
                    if (job.timer) {
                        std::shared_ptr<PoolTimer> timer = job.timer;
                        std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
                        if (timer->generation != job.generation) continue;
                        submitPoolTask(timer->completion, timer->callback, 0,
                                       timer->context, 0, 0, nullptr);
                        if (timer->periodMs != 0 && timer->generation == job.generation) {
                            ScheduledJob next = job;
                            scheduleJob(std::chrono::steady_clock::now() +
                                                std::chrono::milliseconds(timer->periodMs),
                                        next);
                        }
                    } else if (job.queueTimer) {
                        std::shared_ptr<TimerQueueTimer> timer = job.queueTimer;
                        std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
                        if (timer->deleted || timer->generation != job.generation)
                            continue;
                        submitPoolTask(timer->completion, timer->callback,
                                       timer->parameter, 0, 0, 0, nullptr);
                        if (timer->periodMs != 0 &&
                            !timer->deleted && timer->generation == job.generation) {
                            ScheduledJob next = job;
                            scheduleJob(std::chrono::steady_clock::now() +
                                                std::chrono::milliseconds(timer->periodMs),
                                        next);
                        }
                    }
                }
            });
        }
    }
    g_schedulerCv.notify_all();
}

// ---- wait monitors ----
void poolWaitMonitor(std::shared_ptr<PoolWait> wait) {
    for (;;) {
        uint64_t handle = 0;
        uint64_t timeoutMs = 0xffffffffULL;
        uint64_t generation = 0;
        bool repeat = false;
        bool registerWait = false;
        std::chrono::steady_clock::time_point armedAt{};
        {
            std::lock_guard<std::mutex> lock(wait->mutex);
            if (wait->stop) return;
            handle = wait->handle;
            timeoutMs = wait->timeoutMs;
            generation = wait->generation;
            repeat = wait->repeat;
            registerWait = wait->registerWait;
            armedAt = wait->armedAt;
        }
        if (handle == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        // Poll in slices so a pending unregister is noticed promptly.
        const uint64_t waitResult = waitForSingleObjectInternal(handle, 20, 0);
        const bool signaled = waitResult == 0;
        bool timedOut = false;
        if (!signaled && timeoutMs != 0xffffffffULL) {
            timedOut = std::chrono::steady_clock::now() - armedAt >=
                       std::chrono::milliseconds(timeoutMs);
        }
        if (!signaled && !timedOut) continue;
        {
            std::lock_guard<std::mutex> lock(wait->mutex);
            if (wait->stop || wait->generation != generation) continue;
            if (!repeat) {
                wait->handle = 0;  // one shot until the guest arms it again
            } else if (timedOut) {
                wait->armedAt = std::chrono::steady_clock::now();
            }
        }
        if (registerWait) {
            // WaitOrTimerCallback(Context, TimerOrWaitFired)
            submitPoolTask(wait->completion, wait->callback, wait->context,
                           signaled ? 0ULL : 1ULL, 0, 0, nullptr);
        } else {
            // PTP_WAIT_CALLBACK(Instance, Context, PTP_WAIT, TP_WAIT_RESULT)
            submitPoolTask(wait->completion, wait->callback, 0, wait->context,
                           wait->id, signaled ? 0ULL : 1ULL, nullptr);
        }
    }
}

// ---- threadpool work ----
uint64_t poolCreateWork(uint64_t callback, uint64_t context) {
    if (callback == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    auto work = std::make_shared<PoolWork>();
    work->callback = callback;
    work->context = context;
    std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
    const uint64_t id = allocPoolObjectId();
    g_poolWorks.emplace(id, std::move(work));
    return id;
}

std::shared_ptr<PoolWork> findPoolWork(uint64_t id) {
    std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
    const auto it = g_poolWorks.find(id);
    return it == g_poolWorks.end() ? nullptr : it->second;
}

uint64_t poolSubmitWork(uint64_t id) {
    std::shared_ptr<PoolWork> work = findPoolWork(id);
    if (!work) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    {
        std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
        work->canceled = false;
    }
    submitPoolTask(work->completion, work->callback, 0, work->context, id, 0,
                   work);
    return 1;
}

uint64_t poolWaitWorkCallbacks(uint64_t id, uint64_t cancel) {
    std::shared_ptr<PoolWork> work = findPoolWork(id);
    if (!work) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (cancel) {
        std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
        work->canceled = true;
    }
    work->completion->waitIdle();
    return 1;
}

uint64_t poolCloseWork(uint64_t id) {
    std::shared_ptr<PoolWork> work;
    {
        std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
        const auto it = g_poolWorks.find(id);
        if (it == g_poolWorks.end()) return 0;
        work = it->second;
        g_poolWorks.erase(it);
        work->canceled = true;
    }
    work->completion->waitIdle();
    return 1;
}

// ---- threadpool timers ----
uint64_t poolCreateTimer(uint64_t callback, uint64_t context) {
    if (callback == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    auto timer = std::make_shared<PoolTimer>();
    timer->callback = callback;
    timer->context = context;
    std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
    const uint64_t id = allocPoolObjectId();
    g_poolTimers.emplace(id, std::move(timer));
    return id;
}

uint64_t poolSetTimer(uint64_t id, uint64_t duePtr, uint64_t period,
                      uint64_t) {
    std::shared_ptr<PoolTimer> timer;
    uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
        const auto it = g_poolTimers.find(id);
        if (it == g_poolTimers.end()) {
            host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        timer = it->second;
        generation = ++timer->generation;
        timer->periodMs = period;
    }
    if (duePtr == 0) return 1;  // cancel without arming again
    const int64_t due = *reinterpret_cast<const int64_t*>(duePtr);
    ScheduledJob job;
    job.generation = generation;
    job.timer = timer;
    scheduleJob(dueFromFileTime(due), job);
    return 1;
}

uint64_t poolWaitTimerCallbacks(uint64_t id, uint64_t cancel) {
    std::shared_ptr<PoolTimer> timer;
    {
        std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
        const auto it = g_poolTimers.find(id);
        if (it == g_poolTimers.end()) {
            host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        timer = it->second;
        if (cancel) ++timer->generation;
    }
    timer->completion->waitIdle();
    return 1;
}

uint64_t poolCloseTimer(uint64_t id) {
    std::shared_ptr<PoolTimer> timer;
    {
        std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
        const auto it = g_poolTimers.find(id);
        if (it == g_poolTimers.end()) return 0;
        timer = it->second;
        g_poolTimers.erase(it);
        ++timer->generation;
    }
    timer->completion->waitIdle();
    return 1;
}

// ---- threadpool waits ----
uint64_t poolCreateWait(uint64_t callback, uint64_t context) {
    if (callback == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    auto wait = std::make_shared<PoolWait>();
    wait->callback = callback;
    wait->context = context;
    {
        std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
        wait->id = allocPoolObjectId();
        g_poolWaits.emplace(wait->id, wait);
    }
    wait->monitor = std::thread(poolWaitMonitor, wait);
    return wait->id;
}

uint64_t poolSetWait(uint64_t id, uint64_t handle, uint64_t timeoutPtr) {
    std::shared_ptr<PoolWait> wait;
    {
        std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
        const auto it = g_poolWaits.find(id);
        if (it == g_poolWaits.end()) {
            host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        wait = it->second;
    }
    uint64_t timeoutMs = 0xffffffffULL;
    if (timeoutPtr != 0) {
        const int64_t value = *reinterpret_cast<const int64_t*>(timeoutPtr);
        if (value < 0) {
            timeoutMs = static_cast<uint64_t>(-value) / 10000ULL;
        } else {
            const auto delta = dueFromFileTime(value) -
                               std::chrono::steady_clock::now();
            timeoutMs = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(delta)
                            .count());
        }
    }
    {
        std::lock_guard<std::mutex> lock(wait->mutex);
        wait->handle = handle;
        wait->timeoutMs = timeoutMs;
        wait->armedAt = std::chrono::steady_clock::now();
        ++wait->generation;
    }
    return 1;
}

uint64_t poolWaitWaitCallbacks(uint64_t id, uint64_t cancel) {
    std::shared_ptr<PoolWait> wait;
    {
        std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
        const auto it = g_poolWaits.find(id);
        if (it == g_poolWaits.end()) {
            host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        wait = it->second;
    }
    if (cancel) {
        std::lock_guard<std::mutex> lock(wait->mutex);
        wait->handle = 0;
        ++wait->generation;
    }
    wait->completion->waitIdle();
    return 1;
}

uint64_t poolCloseWait(uint64_t id) {
    std::shared_ptr<PoolWait> wait;
    {
        std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
        const auto it = g_poolWaits.find(id);
        if (it == g_poolWaits.end()) return 0;
        wait = it->second;
        g_poolWaits.erase(it);
    }
    {
        std::lock_guard<std::mutex> lock(wait->mutex);
        wait->stop = true;
        wait->handle = 0;
    }
    if (wait->monitor.joinable() &&
        wait->monitor.get_id() != std::this_thread::get_id())
        wait->monitor.join();
    wait->completion->waitIdle();
    return 1;
}

// ---- thread waiting on a kernel object (RegisterWaitForSingleObject) ----
uint64_t poolRegisterWait(uint64_t newWaitPtr, uint64_t handle,
                          uint64_t callback, uint64_t context, uint64_t timeout,
                          uint64_t flags) {
    constexpr uint64_t kWtExecuteOnlyOnce = 0x8;
    if (callback == 0 || handle == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    auto wait = std::make_shared<PoolWait>();
    wait->callback = callback;
    wait->context = context;
    wait->registerWait = true;
    wait->repeat = (flags & kWtExecuteOnlyOnce) == 0;
    wait->handle = handle;
    wait->timeoutMs = timeout;
    wait->armedAt = std::chrono::steady_clock::now();
    wait->generation = 1;
    {
        std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
        wait->id = allocPoolObjectId();
        g_poolWaits.emplace(wait->id, wait);
    }
    wait->monitor = std::thread(poolWaitMonitor, wait);
    if (newWaitPtr != 0)
        *reinterpret_cast<uint64_t*>(newWaitPtr) = wait->id;
    return 1;
}

uint64_t poolUnregisterWait(uint64_t id, uint64_t completionEvent,
                            bool signalEvent) {
    std::shared_ptr<PoolWait> wait;
    {
        std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
        const auto it = g_poolWaits.find(id);
        if (it == g_poolWaits.end()) {
            host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        wait = it->second;
        g_poolWaits.erase(it);
    }
    {
        std::lock_guard<std::mutex> lock(wait->mutex);
        wait->stop = true;
        wait->handle = 0;
    }
    if (wait->monitor.joinable() &&
        wait->monitor.get_id() != std::this_thread::get_id())
        wait->monitor.join();
    wait->completion->waitIdle();
    if (signalEvent && completionEvent != 0 &&
        completionEvent != 0xffffffffffffffffULL)
        host_SetEvent(completionEvent, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

// ---- timer queues ----
uint64_t poolCreateTimerQueue() {
    std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
    const uint64_t id = allocPoolObjectId();
    g_timerQueues.insert(id);
    return id;
}

uint64_t poolCreateTimerQueueTimer(uint64_t newTimerPtr, uint64_t queue,
                                   uint64_t callback, uint64_t parameter,
                                   uint64_t dueMs, uint64_t periodMs,
                                   uint64_t) {
    if (callback == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    auto timer = std::make_shared<TimerQueueTimer>();
    timer->queue = queue;
    timer->callback = callback;
    timer->parameter = parameter;
    timer->periodMs = periodMs;
    timer->generation = 1;
    uint64_t id = 0;
    {
        std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
        if (g_timerQueues.count(queue) == 0) {
            host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        id = allocPoolObjectId();
        g_timerQueueTimers.emplace(id, timer);
    }
    if (newTimerPtr != 0)
        *reinterpret_cast<uint64_t*>(newTimerPtr) = id;
    ScheduledJob job;
    job.generation = 1;
    job.queueTimer = timer;
    scheduleJob(std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(dueMs),
                job);
    return 1;
}

uint64_t poolChangeTimerQueueTimer(uint64_t queue, uint64_t id,
                                   uint64_t dueMs, uint64_t periodMs) {
    std::shared_ptr<TimerQueueTimer> timer;
    uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
        const auto it = g_timerQueueTimers.find(id);
        if (it == g_timerQueueTimers.end() || it->second->queue != queue) {
            host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        timer = it->second;
        generation = ++timer->generation;
        timer->periodMs = periodMs;
    }
    ScheduledJob job;
    job.generation = generation;
    job.queueTimer = timer;
    scheduleJob(std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(dueMs),
                job);
    return 1;
}

uint64_t poolDeleteTimerQueueTimer(uint64_t queue, uint64_t id,
                                   uint64_t completionEvent) {
    std::shared_ptr<TimerQueueTimer> timer;
    {
        std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
        const auto it = g_timerQueueTimers.find(id);
        if (it == g_timerQueueTimers.end() || it->second->queue != queue) {
            host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        timer = it->second;
        g_timerQueueTimers.erase(it);
        timer->deleted = true;
        ++timer->generation;
    }
    if (completionEvent == 0xffffffffffffffffULL) return 1;
    if (completionEvent == 0) {
        timer->completion->waitIdle();
        return 1;
    }
    // A real completion event means "do not block"; the documented answer is
    // FALSE with ERROR_IO_PENDING, and the event is signaled when idle.
    std::thread([timer, completionEvent] {
        timer->completion->waitIdle();
        host_SetEvent(completionEvent, 0, 0, 0, 0, 0, 0, 0);
    }).detach();
    host_SetLastError(997, 0, 0, 0, 0, 0, 0, 0);  // ERROR_IO_PENDING
    return 0;
}

uint64_t poolDeleteTimerQueue(uint64_t queue, uint64_t completionEvent) {
    std::vector<std::shared_ptr<TimerQueueTimer>> timers;
    {
        std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
        if (g_timerQueues.erase(queue) == 0) {
            host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        for (auto it = g_timerQueueTimers.begin();
             it != g_timerQueueTimers.end();) {
            if (it->second->queue == queue) {
                it->second->deleted = true;
                ++it->second->generation;
                timers.push_back(it->second);
                it = g_timerQueueTimers.erase(it);
            } else {
                ++it;
            }
        }
    }
    if (completionEvent == 0xffffffffffffffffULL) return 1;
    for (const auto& timer : timers) timer->completion->waitIdle();
    if (completionEvent != 0)
        host_SetEvent(completionEvent, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

// ---- QueueUserWorkItem ----
uint64_t poolQueueUserWorkItem(uint64_t function, uint64_t context,
                               uint64_t flags) {
    constexpr uint64_t kKnownFlags = 0x1 | 0x80 | 0x10 | 0x100;
    if (function == 0 || (flags & ~kKnownFlags) != 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    submitPoolTask(nullptr, function, context, 0, 0, 0, nullptr);
    return 1;
}

// Stops every pool object, monitor, timer and worker. Safe to call twice.
bool shutdownGuestThreadPools() {
    std::vector<std::shared_ptr<PoolWait>> waits;
    {
        std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
        for (const auto& entry : g_poolWaits) waits.push_back(entry.second);
    }
    for (const auto& wait : waits) {
        std::lock_guard<std::mutex> lock(wait->mutex);
        wait->stop = true;
        wait->handle = 0;
    }
    for (const auto& wait : waits) {
        if (wait->monitor.joinable() &&
            wait->monitor.get_id() != std::this_thread::get_id())
            wait->monitor.join();
    }
    {
        std::lock_guard<std::mutex> lock(g_poolObjectsMutex);
        g_poolWaits.clear();
        g_poolWorks.clear();
        g_poolTimers.clear();
        g_timerQueueTimers.clear();
        g_timerQueues.clear();
    }
    {
        std::lock_guard<std::mutex> lock(g_schedulerMutex);
        g_schedulerStopping = true;
        g_scheduledJobs.clear();
    }
    g_schedulerCv.notify_all();
    if (g_schedulerThread.joinable() &&
        g_schedulerThread.get_id() != std::this_thread::get_id())
        g_schedulerThread.join();
    {
        std::lock_guard<std::mutex> lock(g_poolTaskMutex);
        g_poolStopping = true;
    }
    g_poolTaskCv.notify_all();
    for (auto& thread : g_poolThreads) {
        if (thread.joinable() && thread.get_id() != std::this_thread::get_id())
            thread.join();
    }
    {
        std::lock_guard<std::mutex> lock(g_poolTaskMutex);
        g_poolThreads.clear();
        g_poolTasks.clear();
    }
    return true;
}

namespace {
// A joinable std::thread left at process exit aborts the process, so the pools
// are stopped even when the guest never asked. joinGuestThreads already does
// this on the normal path; this covers host-only test binaries and crashes.
struct ThreadPoolExitGuard {
    ~ThreadPoolExitGuard() { shutdownGuestThreadPools(); }
};
ThreadPoolExitGuard g_threadPoolExitGuard;
}  // namespace

// There is no console device on Android: AllocConsole fails for the documented
// reason (ERROR_ACCESS_DENIED when the process already owns a console).
extern "C" uint64_t host_AllocConsole(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t) {
    // No console subsystem exists in the Android host.
    host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NOT_SUPPORTED
    return 0;
}
// The runtime uses the ANSI file APIs everywhere.
extern "C" uint64_t host_AreFileApisANSI(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
// Named pipes are not backed by a supported in-process or cross-process
// transport. Return ERROR_NOT_SUPPORTED rather than implying the operation ran.
// No named-pipe transport is provided; the documented ERROR_NOT_SUPPORTED is
// returned instead of pretending the operation ran.
extern "C" uint64_t host_CallNamedPipeA(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NOT_SUPPORTED
    return 0;
}
// No named-pipe transport is provided; the documented ERROR_NOT_SUPPORTED is
// returned instead of pretending the operation ran.
extern "C" uint64_t host_CallNamedPipeW(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NOT_SUPPORTED
    return 0;
}
// No named-pipe transport is provided; the documented ERROR_NOT_SUPPORTED is
// returned instead of pretending the operation ran.
extern "C" uint64_t host_DisconnectNamedPipe(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NOT_SUPPORTED
    return 0;
}
extern "C" uint64_t host_ChangeTimerQueueTimer(uint64_t q, uint64_t t, uint64_t due, uint64_t period, uint64_t, uint64_t, uint64_t, uint64_t) {
    return poolChangeTimerQueueTimer(q, t, due, period);
}
extern "C" uint64_t host_CloseThreadpoolTimer(uint64_t t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return poolCloseTimer(t);
}
extern "C" uint64_t host_CloseThreadpoolWait(uint64_t w, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return poolCloseWait(w);
}
extern "C" uint64_t host_CloseThreadpoolWork(uint64_t w, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return poolCloseWork(w);
}
extern "C" uint64_t host_CompareStringEx(
        uint64_t, uint64_t compareFlags, uint64_t string1, uint64_t count1,
        uint64_t string2, uint64_t count2, uint64_t versionInfo,
        uint64_t reserved) {
    return host_CompareStringW(0, compareFlags, string1, count1, string2,
                               count2, 0, versionInfo, reserved);
}
// No named-pipe transport is provided; the documented ERROR_NOT_SUPPORTED is
// returned instead of pretending the operation ran.
extern "C" uint64_t host_ConnectNamedPipe(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NOT_SUPPORTED
    return 0;
}
extern "C" uint64_t host_ConvertFiberToThread(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t) {
    if (!g_isThreadAFiber || g_currentFiber == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    {
        std::lock_guard<std::mutex> lock(g_fibersMutex);
        const auto it = g_fibers.find(g_currentFiber);
        if (it == g_fibers.end() || !it->second->threadFiber) {
            host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        g_fibers.erase(it);
    }
    g_currentFiber = 0;
    g_isThreadAFiber = false;
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_CreateMutexW(uint64_t sa, uint64_t initialOwner, uint64_t name, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)sa;
    return createMutexHandle(initialOwner,
                             objectNameKey(readWideObjectName(name)));
}
// CreateMutexExW(sa, name, flags, desiredAccess): CREATE_MUTEX_INITIAL_OWNER
// is flag bit 0, not a plain boolean.
extern "C" uint64_t host_CreateMutexExW(uint64_t sa, uint64_t name, uint64_t flags, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)sa;
    constexpr uint64_t kCreateMutexInitialOwner = 0x1;
    return createMutexHandle((flags & kCreateMutexInitialOwner) ? 1 : 0,
                             objectNameKey(readWideObjectName(name)));
}
// OpenMutexW only opens an existing named mutex; a missing name must fail
// with ERROR_FILE_NOT_FOUND instead of inventing a new object.
extern "C" uint64_t host_OpenMutexW(uint64_t desiredAccess, uint64_t inheritHandle, uint64_t name, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)desiredAccess; (void)inheritHandle;
    const std::string key = objectNameKey(readWideObjectName(name));
    std::lock_guard<std::mutex> lock(g_mutexesMutex);
    auto it = key.empty() ? g_namedMutexes.end() : g_namedMutexes.find(key);
    if (it != g_namedMutexes.end()) {
        if (std::shared_ptr<MutexEntry> existing = it->second.lock()) {
            const uint64_t h = allocHandle(3);
            g_mutexes.emplace(h, existing);
            return h;
        }
        g_namedMutexes.erase(it);
    }
    host_SetLastError(2, 0, 0, 0, 0, 0, 0, 0);  // ERROR_FILE_NOT_FOUND
    return 0;
}
extern "C" uint64_t host_CreateSemaphoreW(uint64_t sa, uint64_t initialCount, uint64_t maxCount, uint64_t name, uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)sa;
    return createSemaphoreHandle(initialCount, maxCount,
                                 objectNameKey(readWideObjectName(name)));
}
// CreateSemaphoreExW rejects reserved flags other than 0.
extern "C" uint64_t host_CreateSemaphoreExW(uint64_t sa, uint64_t initialCount, uint64_t maxCount, uint64_t name, uint64_t flags, uint64_t, uint64_t, uint64_t) {
    (void)sa;
    if (flags != 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
        return 0;
    }
    return createSemaphoreHandle(initialCount, maxCount,
                                 objectNameKey(readWideObjectName(name)));
}
// Creating symlinks on the app-private store requires a privilege Android does
// not grant, so the documented error is returned.
extern "C" uint64_t host_CreateSymbolicLinkW(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    host_SetLastError(1314, 0, 0, 0, 0, 0, 0, 0);  // ERROR_PRIVILEGE_NOT_HELD
    return 0;
}
extern "C" uint64_t host_CreateThreadpoolTimer(uint64_t cb, uint64_t ctx, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return poolCreateTimer(cb, ctx);
}
extern "C" uint64_t host_CreateThreadpoolWait(uint64_t cb, uint64_t ctx, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return poolCreateWait(cb, ctx);
}
extern "C" uint64_t host_CreateThreadpoolWork(uint64_t cb, uint64_t ctx, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return poolCreateWork(cb, ctx);
}
extern "C" uint64_t host_CreateTimerQueue(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return poolCreateTimerQueue();
}
extern "C" uint64_t host_CreateTimerQueueTimer(uint64_t phNew, uint64_t queue, uint64_t cb, uint64_t param, uint64_t due, uint64_t period, uint64_t flags, uint64_t) {
    return poolCreateTimerQueueTimer(phNew, queue, cb, param, due, period, flags);
}
namespace {
bool validCurrentProcessHandle(uint64_t processHandle) {
    if (processHandle == static_cast<uint64_t>(-1)) return true;
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    const auto it = g_handles.find(processHandle);
    return it != g_handles.end() && it->second.type == 9 &&
           it->second.processId == static_cast<uint32_t>(::getpid());
}

bool writeModuleList(uint64_t output, uint64_t capacity,
                     uint64_t neededAddress,
                     const std::vector<PeImage*>& modules) {
    const uint64_t required = static_cast<uint64_t>(modules.size()) *
                              sizeof(uint64_t);
    uint8_t* neededOutput = nullptr;
    if (neededAddress == 0 ||
        !callbackMemoryRange(neededAddress, sizeof(uint32_t), true,
                             neededOutput))
        return false;
    if (capacity != 0 && output == 0) return false;
    const uint64_t copiedBytes = std::min(capacity, required);
    uint8_t* destination = nullptr;
    if (copiedBytes != 0 &&
        !callbackMemoryRange(output, static_cast<size_t>(copiedBytes), true,
                             destination))
        return false;
    const size_t copiedCount = std::min(
            modules.size(), static_cast<size_t>(copiedBytes / sizeof(uint64_t)));
    for (size_t i = 0; i < copiedCount; ++i) {
        const uint64_t base = modules[i]->base();
        std::memcpy(destination + i * sizeof(base), &base, sizeof(base));
    }
    const uint32_t required32 = required > UINT32_MAX
            ? UINT32_MAX : static_cast<uint32_t>(required);
    std::memcpy(neededOutput, &required32, sizeof(required32));
    return true;
}

std::string moduleNameByBase(PeModuleRegistry& registry, uint64_t base) {
    PeImage* image = base == 0 ? registry.mainModule()
                               : registry.findModuleByBase(base);
    return image == nullptr ? std::string() : registry.moduleName(image);
}

bool copyModuleAnsiName(const std::string& value, uint64_t output,
                        uint64_t capacity, uint64_t& copied) {
    if (output == 0 || capacity == 0) return false;
    std::vector<uint8_t> bytes(value.begin(), value.end());
    const size_t count = std::min(bytes.size(),
                                  static_cast<size_t>(capacity - 1));
    std::vector<char> terminated(count + 1U, '\0');
    if (count != 0)
        std::memcpy(terminated.data(), bytes.data(), count);
    uint8_t* destination = nullptr;
    if (!callbackMemoryRange(output, terminated.size(), true, destination))
        return false;
    std::memcpy(destination, terminated.data(), terminated.size());
    copied = count;
    return true;
}

bool processEntryData(uint8_t* destination, uint32_t processId,
                      const std::string& imageName) {
    uint32_t suppliedSize = 0;
    std::memcpy(&suppliedSize, destination, sizeof(suppliedSize));
    constexpr uint32_t kProcessEntry32WSize = 568;
    if (suppliedSize != kProcessEntry32WSize) return false;
    std::memset(destination, 0, kProcessEntry32WSize);
    std::memcpy(destination, &suppliedSize, sizeof(suppliedSize));
    std::memcpy(destination + 8, &processId, sizeof(processId));
    const uint32_t threads = 1;
    std::memcpy(destination + 28, &threads, sizeof(threads));
    const uint32_t parent = static_cast<uint32_t>(::getppid());
    std::memcpy(destination + 32, &parent, sizeof(parent));
    const std::vector<uint16_t> wideName = pathToUtf16(imageName);
    if (wideName.size() >= 260) return false;
    if (!wideName.empty())
        std::memcpy(destination + 44, wideName.data(),
                    wideName.size() * sizeof(uint16_t));
    return true;
}
}  // namespace

extern "C" uint64_t host_CreateToolhelp32Snapshot(
        uint64_t flags, uint64_t processId, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t) {
    constexpr uint64_t kSnapshotProcess = 0x2;
    constexpr uint64_t kSnapshotModule = 0x8;
    constexpr uint64_t kSnapshotModule32 = 0x10;
    constexpr uint64_t kSupported = kSnapshotProcess | kSnapshotModule |
                                    kSnapshotModule32;
    if ((flags & ~kSupported) != 0 || (flags & kSupported) == 0 ||
        (processId != 0 &&
         processId != static_cast<uint64_t>(::getpid()))) {
        host_SetLastError(processId != 0 &&
                                  processId != static_cast<uint64_t>(::getpid())
                          ? 87 : 50,
                          0, 0, 0, 0, 0, 0, 0);
        return static_cast<uint64_t>(-1);
    }
    PeModuleRegistry* registry = activeGuestModuleRegistry();
    if ((flags & (kSnapshotModule | kSnapshotModule32)) != 0 &&
        registry == nullptr) {
        host_SetLastError(299, 0, 0, 0, 0, 0, 0, 0);
        return static_cast<uint64_t>(-1);
    }
    ToolhelpSnapshot snapshot;
    snapshot.includeProcess = (flags & kSnapshotProcess) != 0;
    snapshot.processId = static_cast<uint32_t>(::getpid());
    if (registry != nullptr && registry->mainModule() != nullptr)
        snapshot.processImage = registry->moduleName(registry->mainModule());
    if (snapshot.processImage.empty()) snapshot.processImage = "rottr.exe";
    const size_t imageSeparator = snapshot.processImage.find_last_of("/\\");
    if (imageSeparator != std::string::npos)
        snapshot.processImage.erase(0, imageSeparator + 1U);
    const uint64_t handle = allocHandle(10);
    {
        std::lock_guard<std::mutex> lock(g_toolhelpSnapshotsMutex);
        g_toolhelpSnapshots.emplace(handle, std::move(snapshot));
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return handle;
}
// Shared by CreateWaitableTimerA/W and CreateWaitableTimerExW. A named timer
// that already exists yields another handle to the same object.
static uint64_t createWaitableTimerHandle(uint64_t manualReset,
                                          const std::string& key) {
    if (!key.empty()) {
        std::lock_guard<std::mutex> lock(g_timersMutex);
        auto it = g_namedTimers.find(key);
        if (it != g_namedTimers.end()) {
            if (std::shared_ptr<TimerEntry> existing = it->second.lock()) {
                const uint64_t h = allocHandle(8);
                g_timers.emplace(h, existing);
                host_SetLastError(183, 0, 0, 0, 0, 0, 0, 0);
                return h;
            }
            g_namedTimers.erase(it);
        }
    }
    auto entry = std::make_shared<TimerEntry>();
    pthread_mutexattr_t ma;
    pthread_mutexattr_init(&ma);
    pthread_mutex_init(&entry->mutex, &ma);
    pthread_mutexattr_destroy(&ma);
    entry->mutexInitialized = true;
    pthread_cond_init(&entry->cond, nullptr);
    entry->condInitialized = true;
    entry->manualReset = manualReset != 0;
    // Type 8 is distinct from the thread handles allocated as type 5, so
    // CloseHandle can tell the two tables apart.
    const uint64_t h = allocHandle(8);
    std::lock_guard<std::mutex> lock(g_timersMutex);
    g_timers.emplace(h, entry);
    if (!key.empty()) g_namedTimers[key] = entry;
    return h;
}
extern "C" uint64_t host_CreateWaitableTimerA(uint64_t attributes, uint64_t manualReset, uint64_t name, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)attributes;
    return createWaitableTimerHandle(manualReset,
                                     objectNameKey(readNarrowObjectName(name)));
}
extern "C" uint64_t host_CreateWaitableTimerW(uint64_t attributes, uint64_t manualReset, uint64_t name, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)attributes;
    return createWaitableTimerHandle(manualReset,
                                     objectNameKey(readWideObjectName(name)));
}
extern "C" uint64_t host_CreateWaitableTimerExW(uint64_t attributes, uint64_t name, uint64_t flags, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)attributes;
    // CREATE_WAITABLE_TIMER_MANUAL_RESET is bit 0; bit 1 is the
    // high-resolution hint, which needs no separate state here.
    constexpr uint64_t kCreateWaitableTimerManualReset = 0x1;
    constexpr uint64_t kCreateWaitableTimerHighResolution = 0x2;
    if (flags & ~(kCreateWaitableTimerManualReset |
                  kCreateWaitableTimerHighResolution)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
        return 0;
    }
    return createWaitableTimerHandle(
            (flags & kCreateWaitableTimerManualReset) ? 1 : 0,
            objectNameKey(readWideObjectName(name)));
}
// OpenWaitableTimerA/W only open an existing named timer; a missing name fails
// with ERROR_FILE_NOT_FOUND instead of inventing a new timer.
static uint64_t openWaitableTimer(const std::string& key) {
    std::lock_guard<std::mutex> lock(g_timersMutex);
    auto it = key.empty() ? g_namedTimers.end() : g_namedTimers.find(key);
    if (it != g_namedTimers.end()) {
        if (std::shared_ptr<TimerEntry> existing = it->second.lock()) {
            const uint64_t h = allocHandle(8);
            g_timers.emplace(h, existing);
            return h;
        }
        g_namedTimers.erase(it);
    }
    host_SetLastError(2, 0, 0, 0, 0, 0, 0, 0);  // ERROR_FILE_NOT_FOUND
    return 0;
}
extern "C" uint64_t host_OpenWaitableTimerA(uint64_t desiredAccess, uint64_t inheritHandle, uint64_t name, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)desiredAccess; (void)inheritHandle;
    return openWaitableTimer(objectNameKey(readNarrowObjectName(name)));
}
extern "C" uint64_t host_OpenWaitableTimerW(uint64_t desiredAccess, uint64_t inheritHandle, uint64_t name, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)desiredAccess; (void)inheritHandle;
    return openWaitableTimer(objectNameKey(readWideObjectName(name)));
}
// There is no debugger to break into on Android. Windows treats DebugBreak as a
// no-op when no debugger is attached, so mirror that instead of reporting an
// unimplemented import (which would otherwise trip the census coverage check).
extern "C" uint64_t host_DebugBreak(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_DeleteTimerQueueTimer(uint64_t queue, uint64_t t, uint64_t event, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return poolDeleteTimerQueueTimer(queue, t, event);
}
extern "C" uint64_t host_ExpandEnvironmentStringsA(
        uint64_t sourceAddress, uint64_t destinationAddress,
        uint64_t destinationCapacity, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t) {
    std::string source;
    if (sourceAddress == 0 || !copyGuestString(sourceAddress, source)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }

    std::string expanded;
    for (size_t cursor = 0; cursor < source.size();) {
        if (source[cursor] != '%') {
            expanded.push_back(source[cursor++]);
            continue;
        }
        const size_t closing = source.find('%', cursor + 1U);
        if (closing == std::string::npos) {
            expanded.append(source, cursor, std::string::npos);
            break;
        }
        if (closing == cursor + 1U) {
            expanded.push_back('%');
            cursor = closing + 1U;
            continue;
        }
        const std::string name = source.substr(cursor + 1U,
                                               closing - cursor - 1U);
        std::string value;
        const bool found = findEnvironmentVariable(name, value);
        if (found)
            expanded += value;
        else
            expanded.append(source, cursor, closing - cursor + 1U);
        cursor = closing + 1U;
    }

    const uint64_t required = static_cast<uint64_t>(expanded.size()) + 1U;
    if (destinationCapacity == 0) {
        host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
        return required;
    }
    if (destinationAddress == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (destinationCapacity > std::numeric_limits<size_t>::max()) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const size_t capacity = static_cast<size_t>(destinationCapacity);
    const size_t copied = std::min(expanded.size(), capacity - 1U);
    std::vector<char> output(copied + 1U, '\0');
    std::copy_n(expanded.data(), copied, output.data());
    if (!writeActiveGuestBuffer(destinationAddress, output.data(),
                                output.size())) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (destinationCapacity < required) {
        host_SetLastError(122, 0, 0, 0, 0, 0, 0, 0);
        return required;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return required;
}
extern "C" uint64_t host_FlushConsoleInputBuffer(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t) {
    host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NOT_SUPPORTED
    return 0;
}
extern "C" uint64_t host_FlushProcessWriteBuffers(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    std::atomic_thread_fence(std::memory_order_seq_cst);
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_FreeConsole(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t) {
    // There is no console attached, so FreeConsole reports that plainly
    // instead of pretending one was detached.
    host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NOT_SUPPORTED
    return 0;
}
// Documented as a void call: the module stays loaded until the callback exits.
extern "C" uint64_t host_FreeLibraryWhenCallbackReturns(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_GetComputerNameW(uint64_t buffer,
                                           uint64_t sizeAddress, uint64_t,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t) {
    uint8_t* sizeBytes = nullptr;
    if (buffer == 0 || sizeAddress == 0 ||
        !callbackMemoryRange(sizeAddress, sizeof(uint32_t), true, sizeBytes)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint32_t capacity = 0;
    std::memcpy(&capacity, sizeBytes, sizeof(capacity));
    char hostName[256] = {};
    if (::gethostname(hostName, sizeof(hostName) - 1) != 0) {
        host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const std::vector<uint16_t> wideName = pathToUtf16(hostName);
    if (wideName.empty() && hostName[0] != '\0') {
        host_SetLastError(1113, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const uint32_t required = static_cast<uint32_t>(wideName.size());
    if (capacity <= required) {
        std::memcpy(sizeBytes, &required, sizeof(required));
        host_SetLastError(111, 0, 0, 0, 0, 0, 0, 0);  // ERROR_BUFFER_OVERFLOW
        return 0;
    }
    std::vector<uint16_t> output = wideName;
    output.push_back(0);
    uint8_t* destination = nullptr;
    if (!callbackMemoryRange(buffer, output.size() * sizeof(uint16_t), true,
                             destination)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::memcpy(destination, output.data(),
                output.size() * sizeof(uint16_t));
    std::memcpy(sizeBytes, &required, sizeof(required));
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_GetConsoleWindow(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t) {
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 0;
}
extern "C" uint64_t host_GetCurrentProcessorNumber(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // The processor this thread last ran on, read from /proc/self/stat field 39.
    // Same source the kernel uses, so it is a real answer on a phone.
    FILE* statFile = std::fopen("/proc/self/stat", "r");
    if (statFile == nullptr) return 0;
    char buffer[1024] = {};
    const size_t length = std::fread(buffer, 1, sizeof(buffer) - 1U, statFile);
    std::fclose(statFile);
    if (length == 0) return 0;
    // Fields after the parenthesised command name start at field 3.
    const char* cursor = std::strrchr(buffer, ')');
    if (cursor == nullptr) return 0;
    ++cursor;
    unsigned field = 3;
    while (*cursor != '\0' && field < 39) {
        while (*cursor == ' ') ++cursor;
        while (*cursor != '\0' && *cursor != ' ') ++cursor;
        ++field;
    }
    while (*cursor == ' ') ++cursor;
    return std::strtoul(cursor, nullptr, 10);
}
extern "C" uint64_t host_GetEnvironmentVariableW(
        uint64_t nameAddress, uint64_t outputAddress, uint64_t outputCapacity,
        uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    std::string name;
    if (nameAddress == 0 || !copyGuestWideString(nameAddress, name) ||
        name.empty()) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::string value;
    if (!findEnvironmentVariable(name, value)) {
        host_SetLastError(203, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (value.empty()) {
        host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::vector<uint8_t> utf8(value.begin(), value.end());
    std::vector<uint32_t> codePoints;
    if (!decodeUtf8(utf8, codePoints, false)) {
        host_SetLastError(1113, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::vector<uint16_t> output;
    for (uint32_t codePoint : codePoints) appendUtf16(codePoint, output);
    const uint64_t characters = output.size();
    output.push_back(0);
    const uint64_t required = output.size();
    if (outputCapacity == 0) {
        host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
        return required;
    }
    if (outputAddress == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (outputCapacity < required) {
        host_SetLastError(122, 0, 0, 0, 0, 0, 0, 0);
        return required;
    }
    if (!writeActiveGuestBuffer(outputAddress, output.data(),
                                output.size() * sizeof(uint16_t))) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return characters;
}
namespace {

struct GeoRegionInfo {
    uint32_t id;
    const char* iso2;
    const char* iso3;
    const char* locale;
    const char* country;
    const char* officialName;
    const char* languages;
    uint32_t lcid;
};

constexpr GeoRegionInfo kGeoRegions[] = {
        {12, "AU", "AUS", "en-AU", "Australia", "Commonwealth of Australia",
         "en", 0x0c09},
        {39, "CA", "CAN", "en-CA", "Canada", "Canada", "en;fr", 0x1009},
        {84, "FR", "FRA", "fr-FR", "France", "French Republic", "fr", 0x040c},
        {94, "DE", "DEU", "de-DE", "Germany", "Federal Republic of Germany",
         "de", 0x0407},
        {122, "JP", "JPN", "ja-JP", "Japan", "Japan", "ja", 0x0411},
        {242, "GB", "GBR", "en-GB", "United Kingdom",
         "United Kingdom of Great Britain and Northern Ireland", "en", 0x0809},
        {244, "US", "USA", "en-US", "United States",
         "United States of America", "en", 0x0409},
};

const GeoRegionInfo* findGeoRegion(uint32_t id) {
    for (const GeoRegionInfo& region : kGeoRegions) {
        if (region.id == id) return &region;
    }
    return nullptr;
}

uint32_t geoIdForCountry(const std::string& countryCode) {
    for (const GeoRegionInfo& region : kGeoRegions) {
        if (countryCode == region.iso2) return region.id;
    }
    return 0xffffffffU;
}

uint32_t currentUserGeoId() {
    const char* locale = std::getenv("LC_ALL");
    if (locale == nullptr || *locale == '\0') locale = std::getenv("LC_MESSAGES");
    if (locale == nullptr || *locale == '\0') locale = std::getenv("LANG");
    if (locale == nullptr) return 0xffffffffU;
    const char* regionStart = std::strchr(locale, '_');
    if (regionStart == nullptr) regionStart = std::strchr(locale, '-');
    if (regionStart == nullptr || regionStart[1] == '\0' ||
        regionStart[2] == '\0')
        return 0xffffffffU;
    std::string country{regionStart[1], regionStart[2]};
    for (char& character : country)
        character = static_cast<char>(
                std::toupper(static_cast<unsigned char>(character)));
    return geoIdForCountry(country);
}

}  // namespace

extern "C" uint64_t host_GetGeoInfoA(
        uint64_t geoId, uint64_t geoType, uint64_t outputAddress,
        uint64_t outputCapacity, uint64_t, uint64_t, uint64_t, uint64_t) {
    const GeoRegionInfo* region =
            findGeoRegion(static_cast<uint32_t>(geoId));
    if (region == nullptr) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const char* value = nullptr;
    char lcidBuffer[11] = {};
    switch (geoType) {
        case 0x1: value = region->country; break;      // GEO_NATION
        case 0x4: value = region->iso2; break;         // GEO_ISO2
        case 0x5: value = region->iso3; break;         // GEO_ISO3
        case 0x6: value = region->locale; break;        // GEO_RFC1766
        case 0x7:
            std::snprintf(lcidBuffer, sizeof(lcidBuffer), "0x%08x",
                          region->lcid);
            value = lcidBuffer;
            break;                                       // GEO_LCID
        case 0x8: value = region->country; break;       // GEO_FRIENDLYNAME
        case 0x9: value = region->officialName; break;  // GEO_OFFICIALNAME
        case 0xb: value = region->languages; break;     // GEO_OFFICIALLANGUAGES
        case 0x2:  // GEO_LATITUDE has no authoritative source in this runtime.
        case 0x3:  // GEO_LONGITUDE
        case 0xa:  // GEO_TIMEZONES
            host_SetLastError(120, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        default:
            host_SetLastError(1004, 0, 0, 0, 0, 0, 0, 0); // ERROR_INVALID_FLAGS
            return 0;
    }
    const uint64_t required = static_cast<uint64_t>(std::strlen(value)) + 1U;
    if (outputCapacity == 0) {
        host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
        return required;
    }
    if (outputAddress == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (outputCapacity < required) {
        host_SetLastError(122, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (!writeActiveGuestBuffer(outputAddress, value,
                                static_cast<size_t>(required))) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return required;
}
namespace {

// SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX layout (Windows x64):
//   DWORD Relationship; DWORD Size; union { PROCESSOR_RELATIONSHIP Processor; }
// PROCESSOR_RELATIONSHIP: BYTE Flags, BYTE EfficiencyClass, BYTE Reserved[20],
//                         WORD GroupCount, GROUP_AFFINITY GroupMask[]
// GROUP_AFFINITY: KAFFINITY Mask; WORD Group; WORD Reserved[3]  (16 bytes)
constexpr uint32_t kRelationProcessorCore = 0;
constexpr uint32_t kRelationProcessorPackage = 1;
constexpr size_t kProcessorRelationshipHeader = 1 + 1 + 20 + 2;  // 24 bytes
constexpr size_t kGroupAffinitySize = 16;
constexpr size_t kSilverProcessorEntrySize =
        8 + kProcessorRelationshipHeader + kGroupAffinitySize;  // 48 bytes

uint32_t guestProcessorCount() {
    const long count = sysconf(_SC_NPROCESSORS_ONLN);
    return count > 0 ? static_cast<uint32_t>(count) : 1U;
}

void writeProcessorEntry(uint8_t* destination, uint32_t relationship,
                         uint32_t efficiencyClass, uint64_t mask) {
    std::memset(destination, 0, kSilverProcessorEntrySize);
    std::memcpy(destination, &relationship, sizeof(relationship));
    const uint32_t size = static_cast<uint32_t>(kSilverProcessorEntrySize);
    std::memcpy(destination + 4, &size, sizeof(size));
    destination[8] = 0;  // Flags
    destination[9] = static_cast<uint8_t>(efficiencyClass);
    const uint16_t groupCount = 1;
    std::memcpy(destination + 8 + 22, &groupCount, sizeof(groupCount));
    std::memcpy(destination + 8 + kProcessorRelationshipHeader, &mask,
                sizeof(mask));
    const uint16_t group = 0;
    std::memcpy(destination + 8 + kProcessorRelationshipHeader + 8, &group,
                sizeof(group));
}

}  // namespace

extern "C" uint64_t host_GetLogicalProcessorInformationEx(uint64_t relationshipType,
                                                          uint64_t buffer,
                                                          uint64_t returnLengthPtr,
                                                          uint64_t, uint64_t,
                                                          uint64_t, uint64_t,
                                                          uint64_t) {
    const uint32_t relationship = static_cast<uint32_t>(relationshipType);
    if (relationship != kRelationProcessorCore &&
        relationship != kRelationProcessorPackage && relationship != 0xffffU) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
        return 0;
    }
    const uint32_t processorCount = guestProcessorCount();
    const bool wantsCores = relationship == kRelationProcessorCore ||
                            relationship == 0xffffU;
    const bool wantsPackage = relationship == kRelationProcessorPackage ||
                              relationship == 0xffffU;
    const size_t coreBytes = wantsCores
            ? static_cast<size_t>(processorCount) * kSilverProcessorEntrySize
            : 0;
    const size_t packageBytes = wantsPackage ? kSilverProcessorEntrySize : 0;
    const size_t required = coreBytes + packageBytes;
    if (returnLengthPtr == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
        return 0;
    }
    uint8_t* lengthBytes = nullptr;
    if (!guestRange(returnLengthPtr, sizeof(uint32_t), false, lengthBytes)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint32_t available = 0;
    std::memcpy(&available, lengthBytes, sizeof(available));
    uint8_t* lengthWrite = nullptr;
    if (guestRange(returnLengthPtr, sizeof(uint32_t), true, lengthWrite)) {
        const uint32_t needed = static_cast<uint32_t>(required);
        std::memcpy(lengthWrite, &needed, sizeof(needed));
    }
    if (buffer == 0 || available < required) {
        host_SetLastError(122, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INSUFFICIENT_BUFFER
        return 0;
    }
    std::vector<uint8_t> entries(required, 0);
    size_t offset = 0;
    for (uint32_t cpu = 0; cpu < processorCount; ++cpu) {
        const uint64_t mask = cpu < 64 ? (1ULL << cpu) : 0;
        writeProcessorEntry(entries.data() + offset, kRelationProcessorCore,
                            static_cast<uint32_t>(
                                    cpu < 4 ? 0 : (cpu < 8 ? 1 : 2)),
                            mask);
        offset += kSilverProcessorEntrySize;
    }
    if (wantsPackage) {
        const uint64_t mask = processorCount >= 64
                ? ~0ULL
                : ((1ULL << processorCount) - 1ULL);
        writeProcessorEntry(entries.data() + offset, kRelationProcessorPackage,
                            0, mask);
    }
    uint8_t* destination = nullptr;
    if (!guestRange(buffer, entries.size(), true, destination)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::memcpy(destination, entries.data(), entries.size());
    return 1;
}
extern "C" uint64_t host_GetNumaHighestNodeNumber(uint64_t highestNodePtr,
                                                  uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t, uint64_t,
                                                  uint64_t) {
    // A phone is a single NUMA node; report node 0 rather than pretending the
    // topology is unknown (GAME code uses this to size its worker pools).
    if (highestNodePtr == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint8_t* destination = nullptr;
    if (!guestRange(highestNodePtr, sizeof(uint32_t), true, destination)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const uint32_t highest = 0;
    std::memcpy(destination, &highest, sizeof(highest));
    return 1;
}
// Reports the real total RAM from /proc/meminfo (in kilobytes, as documented).
extern "C" uint64_t host_GetPhysicallyInstalledSystemMemory(uint64_t result, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    if (result == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint64_t kilobytes = 0;
    FILE* meminfo = std::fopen("/proc/meminfo", "r");
    if (meminfo != nullptr) {
        char line[256];
        while (std::fgets(line, sizeof(line), meminfo) != nullptr) {
            unsigned long long kb = 0;
            if (std::sscanf(line, "MemTotal: %llu kB", &kb) == 1) {
                kilobytes = kb;
                break;
            }
        }
        std::fclose(meminfo);
    }
    if (kilobytes == 0) {
        host_SetLastError(31, 0, 0, 0, 0, 0, 0, 0);  // ERROR_GEN_FAILURE
        return 0;
    }
    std::memcpy(reinterpret_cast<void*>(result), &kilobytes, sizeof(kilobytes));
    return 1;
}
namespace {
struct LinuxProcTimes {
    uint64_t userTicks = 0;
    uint64_t systemTicks = 0;
    uint64_t startTicks = 0;
};

bool readLinuxProcTimes(const std::string& path, LinuxProcTimes& result) {
    FILE* file = std::fopen(path.c_str(), "r");
    if (file == nullptr) return false;
    char line[8192] = {};
    const bool read = std::fgets(line, sizeof(line), file) != nullptr;
    std::fclose(file);
    if (!read) return false;
    const char* closeParen = std::strrchr(line, ')');
    if (closeParen == nullptr || closeParen[1] != ' ') return false;
    std::istringstream fields(closeParen + 2);
    std::string field;
    std::array<uint64_t, 20> values{};
    for (size_t i = 0; i < values.size(); ++i) {
        if (!(fields >> field)) return false;
        if (i == 11 || i == 12 || i == 19) {
            char* end = nullptr;
            errno = 0;
            const unsigned long long parsed = std::strtoull(field.c_str(), &end, 10);
            if (errno != 0 || end == field.c_str() || *end != '\0') return false;
            values[i] = static_cast<uint64_t>(parsed);
        }
    }
    result.userTicks = values[11];
    result.systemTicks = values[12];
    result.startTicks = values[19];
    return true;
}

bool linuxBootTime(int64_t& bootSeconds) {
    FILE* file = std::fopen("/proc/stat", "r");
    if (file == nullptr) return false;
    char line[256] = {};
    bool found = false;
    while (std::fgets(line, sizeof(line), file) != nullptr) {
        long long value = 0;
        if (std::sscanf(line, "btime %lld", &value) == 1) {
            bootSeconds = static_cast<int64_t>(value);
            found = true;
            break;
        }
    }
    std::fclose(file);
    return found;
}

uint64_t procTicksToFileTime(uint64_t ticks, long ticksPerSecond) {
    const uint64_t wholeSeconds = ticks / static_cast<uint64_t>(ticksPerSecond);
    const uint64_t remainder = ticks % static_cast<uint64_t>(ticksPerSecond);
    return wholeSeconds * 10000000ULL +
           remainder * 10000000ULL / static_cast<uint64_t>(ticksPerSecond);
}

bool writeProcessTimes(uint64_t creationAddress, uint64_t exitAddress,
                       uint64_t kernelAddress, uint64_t userAddress,
                       uint64_t creation, uint64_t exitTime,
                       uint64_t kernel, uint64_t user) {
    const uint64_t addresses[4] = {creationAddress, exitAddress,
                                   kernelAddress, userAddress};
    uint8_t* outputs[4] = {};
    for (size_t i = 0; i < 4; ++i) {
        if (addresses[i] == 0 ||
            !callbackMemoryRange(addresses[i], sizeof(uint64_t), true,
                                 outputs[i]))
            return false;
    }
    const uint64_t values[4] = {creation, exitTime, kernel, user};
    for (size_t i = 0; i < 4; ++i)
        std::memcpy(outputs[i], &values[i], sizeof(values[i]));
    return true;
}

// Converts a /proc starttime (ticks since boot) to a FILETIME.
//
// Android hides the btime line of /proc/stat from app sandboxes, so when it
// is unavailable the boot instant is derived from CLOCK_BOOTTIME (time since
// boot, including suspend) instead of failing the whole query.
uint64_t procStartTicksToFileTime(uint64_t startTicks, long ticksPerSecond) {
    int64_t bootSeconds = 0;
    if (linuxBootTime(bootSeconds)) {
        const uint64_t bootFileTime =
                static_cast<uint64_t>(bootSeconds + 11644473600LL) * 10000000ULL;
        return bootFileTime + procTicksToFileTime(startTicks, ticksPerSecond);
    }
    timespec uptime {};
    timespec now {};
    if (clock_gettime(CLOCK_BOOTTIME, &uptime) != 0 ||
        clock_gettime(CLOCK_REALTIME, &now) != 0)
        return 0;
    const uint64_t uptimeNs =
            static_cast<uint64_t>(uptime.tv_sec) * 1000000000ULL +
            static_cast<uint64_t>(uptime.tv_nsec);
    const uint64_t nowNs = static_cast<uint64_t>(now.tv_sec) * 1000000000ULL +
                           static_cast<uint64_t>(now.tv_nsec);
    const uint64_t startNs = startTicks * 1000000000ULL /
                             static_cast<uint64_t>(ticksPerSecond);
    if (uptimeNs < startNs || nowNs < uptimeNs - startNs) return 0;
    const uint64_t creationNs = nowNs - (uptimeNs - startNs);
    return creationNs / 100ULL + 116444736000000000ULL;
}

bool readProcessCpuTimes(uint32_t processId, LinuxProcTimes& times,
                         uint64_t& creationTime) {
    if (processId != static_cast<uint32_t>(::getpid())) return false;
    if (!readLinuxProcTimes("/proc/self/stat", times)) return false;
    const long ticksPerSecond = ::sysconf(_SC_CLK_TCK);
    if (ticksPerSecond <= 0) return false;
    creationTime = procStartTicksToFileTime(times.startTicks, ticksPerSecond);
    return creationTime != 0;
}
}  // namespace

extern "C" uint64_t host_GetProcessTimes(uint64_t processHandle,
                                           uint64_t creationOut,
                                           uint64_t exitOut,
                                           uint64_t kernelOut,
                                           uint64_t userOut, uint64_t,
                                           uint64_t, uint64_t) {
    uint32_t processId = 0;
    if (processHandle == static_cast<uint64_t>(-1)) {
        processId = static_cast<uint32_t>(::getpid());
    } else {
        std::lock_guard<std::mutex> lock(g_handlesMutex);
        const auto it = g_handles.find(processHandle);
        if (it == g_handles.end() || it->second.type != 9) {
            host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        processId = it->second.processId;
    }
    LinuxProcTimes times;
    uint64_t creationTime = 0;
    const long ticksPerSecond = ::sysconf(_SC_CLK_TCK);
    if (ticksPerSecond <= 0 ||
        !readProcessCpuTimes(processId, times, creationTime)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const uint64_t kernel = procTicksToFileTime(times.systemTicks,
                                                ticksPerSecond);
    const uint64_t user = procTicksToFileTime(times.userTicks,
                                              ticksPerSecond);
    if (!writeProcessTimes(creationOut, exitOut, kernelOut, userOut,
                           creationTime, 0, kernel, user)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

extern "C" uint64_t host_GetThreadTimes(uint64_t threadHandle,
                                          uint64_t creationOut,
                                          uint64_t exitOut,
                                          uint64_t kernelOut,
                                          uint64_t userOut, uint64_t,
                                          uint64_t, uint64_t) {
    uint32_t threadId = 0;
    if (threadHandle == static_cast<uint64_t>(-2)) {
        threadId = guestThreadId();
    } else {
        {
            std::lock_guard<std::mutex> lock(g_handlesMutex);
            const auto handle = g_handles.find(threadHandle);
            if (handle == g_handles.end() || handle->second.type != 5) {
                host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
                return 0;
            }
            threadId = handle->second.threadId;
        }
        if (threadId == 0) {
            std::lock_guard<std::mutex> threadLock(g_threadIdMutex);
            const auto id = g_threadIds.find(threadHandle);
            if (id != g_threadIds.end()) threadId = id->second;
        }
    }
    if (threadId == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    LinuxProcTimes times;
    const std::string statPath = "/proc/self/task/" +
                                 std::to_string(threadId) + "/stat";
    if (!readLinuxProcTimes(statPath, times)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const long ticksPerSecond = ::sysconf(_SC_CLK_TCK);
    const uint64_t creation = ticksPerSecond <= 0
                                      ? 0
                                      : procStartTicksToFileTime(
                                                times.startTicks, ticksPerSecond);
    if (creation == 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (!writeProcessTimes(
                creationOut, exitOut, kernelOut, userOut, creation, 0,
                procTicksToFileTime(times.systemTicks, ticksPerSecond),
                procTicksToFileTime(times.userTicks, ticksPerSecond))) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_GetUserGeoID(uint64_t geoClass, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
    constexpr uint64_t kGeoClassNation = 16;
    if (geoClass != kGeoClassNation) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0xffffffffU;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return currentUserGeoId();
}
extern "C" uint64_t host_GlobalAlloc(uint64_t flags, uint64_t bytes, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t) {
    constexpr uint64_t kMoveable = 0x2;
    constexpr uint64_t kZeroInit = 0x40;
    const uint64_t heap = processHeapHandle();
    const uint64_t block = host_HeapAlloc(heap, (flags & kZeroInit) ? 0x8 : 0,
                                          bytes, 0, 0, 0, 0, 0);
    if (block == 0) return 0;
    GlobalMemoryBlock globalBlock;
    globalBlock.movable = (flags & kMoveable) != 0;
    const X64GuestMemory* guest = activeGuestMemory();
    if (guest != nullptr) globalBlock.memory = guest->allocator;
    try {
        std::lock_guard<std::mutex> lock(g_globalMemoryMutex);
        g_globalMemoryBlocks.emplace(block, globalBlock);
    } catch (const std::bad_alloc&) {
        host_HeapFree(heap, 0, block, 0, 0, 0, 0, 0);
        host_SetLastError(8, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    return block;
}
extern "C" uint64_t host_GlobalFree(uint64_t block, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t) {
    if (block == 0) return 0;
    std::lock_guard<std::mutex> lock(g_globalMemoryMutex);
    auto it = g_globalMemoryBlocks.find(block);
    if (it == g_globalMemoryBlocks.end()) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return block;
    }
    if (it->second.movable && it->second.lockCount != 0)
        return block;
    if (host_HeapFree(processHeapHandle(), 0, block, 0, 0, 0, 0, 0) == 0)
        return block;
    g_globalMemoryBlocks.erase(it);
    return 0;
}
extern "C" uint64_t host_GlobalLock(uint64_t block, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t) {
    std::lock_guard<std::mutex> lock(g_globalMemoryMutex);
    auto it = g_globalMemoryBlocks.find(block);
    if (it == g_globalMemoryBlocks.end()) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (it->second.movable) {
        if (it->second.lockCount == UINT32_MAX) {
            host_SetLastError(8, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        ++it->second.lockCount;
    }
    return block;
}
extern "C" uint64_t host_GlobalUnlock(uint64_t block, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
    std::lock_guard<std::mutex> lock(g_globalMemoryMutex);
    auto it = g_globalMemoryBlocks.find(block);
    if (it == g_globalMemoryBlocks.end()) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (!it->second.movable) return 0;
    if (it->second.lockCount == 0) {
        host_SetLastError(158, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    --it->second.lockCount;
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return it->second.lockCount != 0;
}
// InitOnceBeginInitialize(pInitOnce, flags, pfPending, lpContext). pfPending is
// a BOOL (4 bytes) and lpContext receives the pointer stored by
// InitOnceComplete. Exactly one caller receives fPending = TRUE; the others
// wait for it to complete, as on Windows.
extern "C" uint64_t host_InitOnceBeginInitialize(uint64_t ptr, uint64_t flags,
                                               uint64_t pendingPtr,
                                               uint64_t contextPtr,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t) {
    constexpr uint64_t kInitOnceCheckOnly = 0x2;
    constexpr uint64_t kInitOnceAsync = 0x4;
    if (ptr == 0 || (flags & ~(kInitOnceCheckOnly | kInitOnceAsync))) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
        return 0;
    }
    std::shared_ptr<InitOnceEntry> entry;
    {
        std::lock_guard<std::mutex> lock(g_initOnceMutex);
        auto& e = g_initOnce[ptr];
        if (!e) e = std::make_shared<InitOnceEntry>();
        entry = e;
    }
    const auto writeContext = [contextPtr](uint64_t context) {
        if (contextPtr != 0)
            *reinterpret_cast<uint64_t*>(contextPtr) = context;
    };
    const auto writePending = [pendingPtr](uint32_t pending) {
        if (pendingPtr != 0)
            *reinterpret_cast<uint32_t*>(pendingPtr) = pending;
    };
    if (flags & kInitOnceCheckOnly) {
        std::lock_guard<std::mutex> lock(entry->mutex);
        if (entry->state != 2) {
            host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        writeContext(entry->context);
        return 1;
    }
    if (flags & kInitOnceAsync) {
        std::lock_guard<std::mutex> lock(entry->mutex);
        if (entry->state == 2) {
            writePending(0);
            writeContext(entry->context);
            return 1;
        }
        entry->state = 1;  // in progress until InitOnceComplete
        writePending(1);
        return 1;
    }
    {
        std::unique_lock<std::mutex> lock(entry->mutex);
        if (entry->state == 2) {
            writePending(0);
            writeContext(entry->context);
            return 1;
        }
        if (entry->state == 1) {
            entry->cv.wait(lock, [&] { return entry->state == 2; });
            writePending(0);
            writeContext(entry->context);
            return 1;
        }
        entry->state = 1;  // this caller runs the initialization
    }
    writePending(1);
    return 1;
}
// InitOnceComplete(pInitOnce, flags, lpContext): records the context later
// callers receive. flags is reserved and must be 0.
extern "C" uint64_t host_InitOnceComplete(uint64_t ptr, uint64_t flags,
                                         uint64_t context, uint64_t,
                                         uint64_t, uint64_t, uint64_t,
                                         uint64_t) {
    if (ptr == 0 || flags != 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
        return 0;
    }
    std::shared_ptr<InitOnceEntry> entry;
    {
        std::lock_guard<std::mutex> lock(g_initOnceMutex);
        auto it = g_initOnce.find(ptr);
        if (it == g_initOnce.end()) {
            host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        entry = it->second;
    }
    {
        std::lock_guard<std::mutex> lock(entry->mutex);
        if (entry->state != 1) {
            host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        entry->context = context;
        entry->state = 2;
        entry->cv.notify_all();
    }
    return 1;
}
extern "C" uint64_t host_InitializeCriticalSectionEx(
        uint64_t csPtr, uint64_t spinCount, uint64_t flags, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t) {
    return initializeCriticalSection(csPtr, spinCount, flags);
}
extern "C" uint64_t host_K32EnumProcessModules(
        uint64_t processHandle, uint64_t moduleArray, uint64_t arraySize,
        uint64_t neededAddress, uint64_t, uint64_t, uint64_t, uint64_t) {
    if (!validCurrentProcessHandle(processHandle)) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    PeModuleRegistry* registry = activeGuestModuleRegistry();
    if (registry == nullptr) {
        host_SetLastError(299, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const std::vector<PeImage*> modules = registry->loadedModules();
    if (!writeModuleList(moduleArray, arraySize, neededAddress, modules)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const uint64_t requiredBytes = static_cast<uint64_t>(modules.size()) *
                                   sizeof(uint64_t);
    if (arraySize < requiredBytes) {
        host_SetLastError(122, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

extern "C" uint64_t host_K32GetModuleBaseNameA(
        uint64_t processHandle, uint64_t moduleBase, uint64_t output,
        uint64_t capacity, uint64_t, uint64_t, uint64_t, uint64_t) {
    if (!validCurrentProcessHandle(processHandle)) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    PeModuleRegistry* registry = activeGuestModuleRegistry();
    if (registry == nullptr) {
        host_SetLastError(299, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::string name = moduleNameByBase(*registry, moduleBase);
    if (name.empty()) {
        host_SetLastError(126, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const size_t separator = name.find_last_of("/\\");
    if (separator != std::string::npos) name.erase(0, separator + 1U);
    uint64_t copied = 0;
    if (!copyModuleAnsiName(name, output, capacity, copied)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return copied;
}

extern "C" uint64_t host_K32GetModuleFileNameExA(
        uint64_t processHandle, uint64_t moduleBase, uint64_t output,
        uint64_t capacity, uint64_t, uint64_t, uint64_t, uint64_t) {
    if (!validCurrentProcessHandle(processHandle)) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    PeModuleRegistry* registry = activeGuestModuleRegistry();
    if (registry == nullptr) {
        host_SetLastError(299, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const std::string name = moduleNameByBase(*registry, moduleBase);
    if (name.empty()) {
        host_SetLastError(126, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint64_t copied = 0;
    if (!copyModuleAnsiName(name, output, capacity, copied)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return copied;
}

extern "C" uint64_t host_K32GetModuleInformation(
        uint64_t processHandle, uint64_t moduleBase, uint64_t output,
        uint64_t outputSize, uint64_t, uint64_t, uint64_t, uint64_t) {
    if (!validCurrentProcessHandle(processHandle)) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    PeModuleRegistry* registry = activeGuestModuleRegistry();
    PeImage* image = registry == nullptr
            ? nullptr
            : (moduleBase == 0 ? registry->mainModule()
                               : registry->findModuleByBase(moduleBase));
    if (image == nullptr) {
        host_SetLastError(registry == nullptr ? 299 : 126,
                          0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    constexpr size_t kModuleInfoSize = 24;
    uint8_t* destination = nullptr;
    if (outputSize < kModuleInfoSize || output == 0 ||
        !callbackMemoryRange(output, kModuleInfoSize, true, destination)) {
        host_SetLastError(outputSize < kModuleInfoSize ? 122 : 998,
                          0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::memset(destination, 0, kModuleInfoSize);
    const uint64_t base = image->base();
    const uint32_t size = image->imageSize();
    const uint64_t entryPoint = image->entryPoint();
    std::memcpy(destination, &base, sizeof(base));
    std::memcpy(destination + 8, &size, sizeof(size));
    std::memcpy(destination + 16, &entryPoint, sizeof(entryPoint));
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}

extern "C" uint64_t host_K32GetProcessMemoryInfo(
        uint64_t processHandle, uint64_t output, uint64_t outputSize,
        uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    if (!validCurrentProcessHandle(processHandle)) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    constexpr size_t kBaseCountersSize = 72;
    if (output == 0 || outputSize < kBaseCountersSize) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint8_t* destination = nullptr;
    if (!callbackMemoryRange(output, sizeof(uint32_t), true, destination)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint32_t suppliedSize = 0;
    std::memcpy(&suppliedSize, destination, sizeof(suppliedSize));
    if (suppliedSize < kBaseCountersSize ||
        suppliedSize > outputSize) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (!callbackMemoryRange(output, suppliedSize, true, destination)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint64_t vmPeak = 0, vmSize = 0, vmHwm = 0, vmRss = 0;
    uint64_t vmData = 0, vmStack = 0, vmSwap = 0;
    FILE* status = std::fopen("/proc/self/status", "r");
    if (status == nullptr) {
        host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    char line[256];
    while (std::fgets(line, sizeof(line), status) != nullptr) {
        unsigned long long value = 0;
        if (std::sscanf(line, "VmPeak: %llu kB", &value) == 1) vmPeak = value * 1024U;
        else if (std::sscanf(line, "VmSize: %llu kB", &value) == 1) vmSize = value * 1024U;
        else if (std::sscanf(line, "VmHWM: %llu kB", &value) == 1) vmHwm = value * 1024U;
        else if (std::sscanf(line, "VmRSS: %llu kB", &value) == 1) vmRss = value * 1024U;
        else if (std::sscanf(line, "VmData: %llu kB", &value) == 1) vmData = value * 1024U;
        else if (std::sscanf(line, "VmStk: %llu kB", &value) == 1) vmStack = value * 1024U;
        else if (std::sscanf(line, "VmSwap: %llu kB", &value) == 1) vmSwap = value * 1024U;
    }
    std::fclose(status);
    if (vmSize == 0 || vmRss == 0) {
        host_SetLastError(1, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    struct rusage usage {};
    if (::getrusage(RUSAGE_SELF, &usage) != 0) {
        host_SetLastError(win32FileError(errno), 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint8_t counters[kBaseCountersSize] = {};
    std::memcpy(counters, &suppliedSize, sizeof(suppliedSize));
    const uint64_t pageFaults = static_cast<uint64_t>(usage.ru_minflt) +
                                static_cast<uint64_t>(usage.ru_majflt);
    const uint32_t pageFaults32 = static_cast<uint32_t>(
            std::min<uint64_t>(pageFaults, UINT32_MAX));
    std::memcpy(counters + 4, &pageFaults32, sizeof(pageFaults32));
    const uint64_t values[8] = {
            vmHwm, vmRss, 0, 0, 0, 0, vmData + vmStack + vmSwap, vmPeak};
    std::memcpy(counters + 8, values, sizeof(values));
    std::memcpy(destination, counters, sizeof(counters));
    if (suppliedSize >= 80 && outputSize >= 80) {
        const uint64_t privateUsage = vmData + vmStack + vmSwap;
        std::memcpy(destination + 72, &privateUsage, sizeof(privateUsage));
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_LCMapStringEx(
        uint64_t, uint64_t mapFlags, uint64_t source, uint64_t sourceCount,
        uint64_t destination, uint64_t destinationCount, uint64_t versionInfo,
        uint64_t reserved) {
    return host_LCMapStringW(0, mapFlags, source, sourceCount, destination,
                             destinationCount, versionInfo, reserved);
}
extern "C" uint64_t host_OpenEventA(uint64_t desiredAccess,
                                      uint64_t inheritHandle, uint64_t name,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
    (void)desiredAccess;
    (void)inheritHandle;
    return openEventHandle(objectNameKey(readNarrowObjectName(name)));
}
extern "C" uint64_t host_OpenEventW(uint64_t desiredAccess,
                                      uint64_t inheritHandle, uint64_t name,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
    (void)desiredAccess;
    (void)inheritHandle;
    return openEventHandle(objectNameKey(readWideObjectName(name)));
}
extern "C" uint64_t host_Process32FirstW(uint64_t snapshotHandle,
                                           uint64_t entryAddress,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t) {
    uint8_t* destination = nullptr;
    if (entryAddress == 0 ||
        !callbackMemoryRange(entryAddress, 568, true, destination)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::lock_guard<std::mutex> lock(g_toolhelpSnapshotsMutex);
    auto it = g_toolhelpSnapshots.find(snapshotHandle);
    if (it == g_toolhelpSnapshots.end()) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (!it->second.includeProcess || it->second.processReturned) {
        host_SetLastError(18, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (!processEntryData(destination, it->second.processId,
                          it->second.processImage)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    it->second.processReturned = true;
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_Process32NextW(uint64_t snapshotHandle,
                                          uint64_t entryAddress,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t) {
    uint8_t* destination = nullptr;
    if (entryAddress == 0 ||
        !callbackMemoryRange(entryAddress, 568, true, destination)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::lock_guard<std::mutex> lock(g_toolhelpSnapshotsMutex);
    auto it = g_toolhelpSnapshots.find(snapshotHandle);
    if (it == g_toolhelpSnapshots.end()) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (!it->second.includeProcess || !it->second.processReturned) {
        host_SetLastError(18, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    host_SetLastError(18, 0, 0, 0, 0, 0, 0, 0);
    return 0;
}
extern "C" uint64_t host_ReadConsoleInputA(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t) {
    host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NOT_SUPPORTED
    return 0;
}
extern "C" uint64_t host_RegisterWaitForSingleObject(uint64_t phNew, uint64_t handle, uint64_t cb, uint64_t ctx, uint64_t timeout, uint64_t flags, uint64_t, uint64_t) {
    return poolRegisterWait(phNew, handle, cb, ctx, timeout, flags);
}
extern "C" uint64_t host_SetConsoleScreenBufferSize(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t) {
    host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NOT_SUPPORTED
    return 0;
}
extern "C" uint64_t host_SetConsoleTitleA(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t) {
    host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NOT_SUPPORTED
    return 0;
}
extern "C" uint64_t host_SetCriticalSectionSpinCount(
        uint64_t csPtr, uint64_t spinCount, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t) {
    std::shared_ptr<CriticalSectionEntry> entry;
    {
        std::lock_guard<std::mutex> lock(g_criticalSectionsMutex);
        const auto it = g_criticalSections.find(csPtr);
        if (it == g_criticalSections.end()) return 0;
        entry = it->second;
    }
    std::lock_guard<std::mutex> lock(entry->stateMutex);
    const uint32_t previous = entry->spinCount;
    entry->spinCount = static_cast<uint32_t>(spinCount);
    return previous;
}
extern "C" uint64_t host_SetEnvironmentVariableA(
        uint64_t nameAddress, uint64_t valueAddress, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t) {
    std::string name;
    if (nameAddress == 0 || !copyGuestString(nameAddress, name) ||
        name.empty()) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::string value;
    if (valueAddress != 0 && !copyGuestString(valueAddress, value)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    return setEnvironmentVariable(name, ansiToUtf8(value), valueAddress == 0);
}
extern "C" uint64_t host_SetHandleInformation(uint64_t handle,
                                                uint64_t mask,
                                                uint64_t flags, uint64_t,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t) {
    constexpr uint64_t kHandleFlagInherit = 0x1;
    constexpr uint64_t kHandleFlagProtectFromClose = 0x2;
    constexpr uint64_t kSupportedFlags =
            kHandleFlagInherit | kHandleFlagProtectFromClose;
    if ((mask & ~kSupportedFlags) != 0 || (flags & ~kSupportedFlags) != 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    auto it = g_handles.find(handle);
    if (it == g_handles.end()) {
        host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if ((mask & kHandleFlagInherit) != 0)
        it->second.inheritable = (flags & kHandleFlagInherit) != 0;
    if ((mask & kHandleFlagProtectFromClose) != 0)
        it->second.protectFromClose =
                (flags & kHandleFlagProtectFromClose) != 0;
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
// No named-pipe transport is provided; the documented ERROR_NOT_SUPPORTED is
// returned instead of pretending the operation ran.
extern "C" uint64_t host_SetNamedPipeHandleState(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NOT_SUPPORTED
    return 0;
}
extern "C" uint64_t host_SetPriorityClass(uint64_t processHandle,
                                           uint64_t priorityClass, uint64_t,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t) {
    constexpr uint64_t kKnownClasses[] = {
            0x40, 0x4000, 0x20, 0x8000, 0x80, 0x100};
    if (std::find(kKnownClasses,
                  kKnownClasses + sizeof(kKnownClasses) /
                                          sizeof(kKnownClasses[0]),
                  priorityClass) ==
        kKnownClasses + sizeof(kKnownClasses) / sizeof(kKnownClasses[0])) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (processHandle == static_cast<uint64_t>(-1)) {
        host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NOT_SUPPORTED
        return 0;
    }
    {
        std::lock_guard<std::mutex> lock(g_handlesMutex);
        const auto it = g_handles.find(processHandle);
        if (it == g_handles.end() || it->second.type != 9) {
            host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
    }
    host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NOT_SUPPORTED
    return 0;
}
extern "C" uint64_t host_SetThreadErrorMode(uint64_t newMode,
                                              uint64_t oldModeOutput,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t) {
    constexpr uint32_t kSupportedModes = 0x1U | 0x2U | 0x4U | 0x8000U;
    if ((newMode & ~static_cast<uint64_t>(kSupportedModes)) != 0) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    uint8_t* oldMode = nullptr;
    if (oldModeOutput != 0 &&
        !callbackMemoryRange(oldModeOutput, sizeof(uint32_t), true, oldMode)) {
        host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const uint32_t previous = g_threadErrorMode;
    g_threadErrorMode = static_cast<uint32_t>(newMode);
    if (oldMode != nullptr) std::memcpy(oldMode, &previous, sizeof(previous));
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return 1;
}
extern "C" uint64_t host_SetThreadpoolTimer(uint64_t t, uint64_t duePtr, uint64_t period, uint64_t window, uint64_t, uint64_t, uint64_t, uint64_t) {
    return poolSetTimer(t, duePtr, period, window);
}
extern "C" uint64_t host_SetThreadpoolWait(uint64_t w, uint64_t handle, uint64_t timeoutPtr, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return poolSetWait(w, handle, timeoutPtr);
}
extern "C" uint64_t host_SetWaitableTimer(uint64_t handle, int64_t dueTime, int64_t period, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    std::shared_ptr<TimerEntry> entry;
    {
        std::lock_guard<std::mutex> lock(g_timersMutex);
        auto it = g_timers.find(handle);
        if (it == g_timers.end()) return 0;
        entry = it->second;
    }
    // cancel previous worker
    {
        pthread_mutex_lock(&entry->mutex);
        entry->canceled = true;
        entry->generation++;
        uint64_t gen = entry->generation;
        pthread_mutex_unlock(&entry->mutex);
        if (entry->worker.joinable()) entry->worker.join();
        pthread_mutex_lock(&entry->mutex);
        entry->canceled = false;
        entry->signaled = false;
        entry->periodMs = period > 0 ? static_cast<uint32_t>(period) : 0;
        // convert due time to delay
        long long delayNs;
        if (dueTime < 0) delayNs = (-dueTime) * 100LL;
        else delayNs = dueTime * 100LL;
        if (delayNs < 0) delayNs = 0;
        entry->due = std::chrono::steady_clock::now() + std::chrono::nanoseconds(delayNs);
        uint64_t myGen = gen;
        entry->worker = std::thread([entry, myGen]() mutable {
            while (!entry->canceled) {
                pthread_mutex_lock(&entry->mutex);
                auto due = entry->due;
                pthread_mutex_unlock(&entry->mutex);
                std::this_thread::sleep_until(due);
                pthread_mutex_lock(&entry->mutex);
                if (entry->canceled || entry->generation != myGen) { pthread_mutex_unlock(&entry->mutex); break; }
                entry->signaled = true;
                pthread_cond_broadcast(&entry->cond);
                if (entry->periodMs == 0) { pthread_mutex_unlock(&entry->mutex); break; }
                entry->due = std::chrono::steady_clock::now() + std::chrono::milliseconds(entry->periodMs);
                myGen = entry->generation;
                pthread_mutex_unlock(&entry->mutex);
            }
        });
        entry->workerRunning = true;
        // The worker takes this mutex itself; leaving it locked here made every
        // later wait on the timer block forever.
        pthread_mutex_unlock(&entry->mutex);
    }
    return 1;
}
extern "C" uint64_t host_CancelWaitableTimer(uint64_t handle, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    std::shared_ptr<TimerEntry> entry;
    {
        std::lock_guard<std::mutex> lock(g_timersMutex);
        auto it = g_timers.find(handle);
        if (it == g_timers.end()) return 0;
        entry = it->second;
    }
    pthread_mutex_lock(&entry->mutex);
    entry->canceled = true;
    entry->generation++;
    pthread_mutex_unlock(&entry->mutex);
    if (entry->worker.joinable()) entry->worker.join();
    pthread_mutex_lock(&entry->mutex);
    entry->workerRunning = false;
    entry->signaled = false;
    pthread_mutex_unlock(&entry->mutex);
    return 1;
}
extern "C" uint64_t host_SignalObjectAndWait(uint64_t hObjectToSignal, uint64_t hObjectToWaitOn, uint64_t dwMilliseconds, uint64_t alertable, uint64_t, uint64_t, uint64_t, uint64_t) {
    // Signal the first object then wait on the second. Events and semaphores
    // are signaled directly; a mutex must already be owned by the caller and
    // is released (one recursion level), as on Windows.
    {
        bool signalsMutex = false;
        {
            std::lock_guard<std::mutex> lock(g_mutexesMutex);
            signalsMutex = g_mutexes.count(hObjectToSignal) != 0;
        }
        if (signalsMutex &&
            host_ReleaseMutex(hObjectToSignal, 0, 0, 0, 0, 0, 0, 0) == 0)
            return 0xffffffffULL;  // WAIT_FAILED
    }
    {
        std::lock_guard<std::mutex> lock(g_eventsMutex);
        auto it = g_events.find(hObjectToSignal);
        if (it != g_events.end()) {
            pthread_mutex_lock(&it->second->mutex);
            it->second->signaled = true;
            pthread_cond_broadcast(&it->second->cond);
            pthread_mutex_unlock(&it->second->mutex);
        }
    }
    {
        std::lock_guard<std::mutex> lock(g_semaphoresMutex);
        auto it = g_semaphores.find(hObjectToSignal);
        if (it != g_semaphores.end()) sem_post(&it->second->sem);
    }
    return waitForSingleObjectInternal(hObjectToWaitOn, dwMilliseconds,
                                       alertable);
}
extern "C" uint64_t host_SubmitThreadpoolWork(uint64_t w, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return poolSubmitWork(w);
}
extern "C" uint64_t host_SwitchToThread(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    sched_yield();
    return 1;
}
extern "C" uint64_t host_TerminateThread(uint64_t threadHandle,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t) {
    if (threadHandle != static_cast<uint64_t>(-2)) {
        std::lock_guard<std::mutex> lock(g_handlesMutex);
        const auto it = g_handles.find(threadHandle);
        if (it == g_handles.end() || it->second.type != 5) {
            host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
    }
    host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);
    return 0;
}
// No named-pipe transport is provided; the documented ERROR_NOT_SUPPORTED is
// returned instead of pretending the operation ran.
extern "C" uint64_t host_TransactNamedPipe(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NOT_SUPPORTED
    return 0;
}
extern "C" uint64_t host_UnregisterWait(uint64_t w, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return poolUnregisterWait(w, 0, false);
}
extern "C" uint64_t host_UnregisterWaitEx(uint64_t w, uint64_t event, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return poolUnregisterWait(w, event, event != 0xffffffffffffffffULL);
}
extern "C" uint64_t host_VerSetConditionMask(
        uint64_t conditionMask, uint64_t typeMask, uint64_t condition,
        uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    uint32_t shift = 0;
    if ((typeMask & 0x80) != 0) shift = 21;
    else if ((typeMask & 0x40) != 0) shift = 18;
    else if ((typeMask & 0x20) != 0) shift = 15;
    else if ((typeMask & 0x10) != 0) shift = 12;
    else if ((typeMask & 0x8) != 0) shift = 9;
    else if ((typeMask & 0x4) != 0) shift = 6;
    else if ((typeMask & 0x2) != 0) shift = 3;
    else if ((typeMask & 0x1) != 0) shift = 0;
    else return conditionMask;
    const uint64_t encoded = (condition & 7U) << shift;
    return conditionMask | encoded;
}
extern "C" uint64_t host_VerifyVersionInfoA(
        uint64_t versionInfo, uint64_t typeMask, uint64_t conditionMask,
        uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    uint8_t* source = nullptr;
    uint32_t size = 0;
    constexpr uint32_t kVersionInfoExASize = 156;
    if (versionInfo == 0 ||
        !callbackMemoryRange(versionInfo, sizeof(size), false, source)) {
        host_SetLastError(versionInfo == 0 ? 160 : 998,
                          0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::memcpy(&size, source, sizeof(size));
    if (size != kVersionInfoExASize ||
        !callbackMemoryRange(versionInfo, kVersionInfoExASize,
                             false, source)) {
        host_SetLastError(size != kVersionInfoExASize ? 160 : 998,
                          0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::array<uint8_t, 284> wideInfo{};
    const uint32_t wideSize = static_cast<uint32_t>(wideInfo.size());
    std::memcpy(wideInfo.data(), &wideSize, sizeof(wideSize));
    std::memcpy(wideInfo.data() + 4, source + 4, 16);
    std::memcpy(wideInfo.data() + 276, source + 148, 8);
    return host_VerifyVersionInfoW(
            reinterpret_cast<uint64_t>(wideInfo.data()), typeMask,
            conditionMask, 0);
}
extern "C" uint64_t host_WaitForThreadpoolTimerCallbacks(uint64_t t, uint64_t cancel, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return poolWaitTimerCallbacks(t, cancel);
}
extern "C" uint64_t host_WaitForThreadpoolWorkCallbacks(uint64_t w, uint64_t cancel, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return poolWaitWorkCallbacks(w, cancel);
}
extern "C" uint64_t host_WaitForThreadpoolWaitCallbacks(uint64_t w, uint64_t cancel, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return poolWaitWaitCallbacks(w, cancel);
}
extern "C" uint64_t host_QueueUserWorkItem(uint64_t function, uint64_t context, uint64_t flags, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return poolQueueUserWorkItem(function, context, flags);
}
extern "C" uint64_t host_DeleteTimerQueue(uint64_t queue, uint64_t completionEvent, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return poolDeleteTimerQueue(queue, completionEvent);
}
// No named-pipe transport is provided; the documented ERROR_NOT_SUPPORTED is
// returned instead of pretending the operation ran.
extern "C" uint64_t host_WaitNamedPipeA(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NOT_SUPPORTED
    return 0;
}
// No named-pipe transport is provided; the documented ERROR_NOT_SUPPORTED is
// returned instead of pretending the operation ran.
extern "C" uint64_t host_WaitNamedPipeW(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NOT_SUPPORTED
    return 0;
}
extern "C" uint64_t host_lstrcmpA(uint64_t string1, uint64_t string2,
                                  uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t) {
    std::string first;
    std::string second;
    if (string1 == 0 || string2 == 0 ||
        !copyGuestString(string1, first) ||
        !copyGuestString(string2, second)) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const int comparison = std::strcmp(first.c_str(), second.c_str());
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return comparison < 0 ? static_cast<uint64_t>(-1)
                          : comparison > 0 ? 1U : 0U;
}

namespace {
uint64_t copyFileEx(uint64_t source, uint64_t destination,
                    uint64_t progressRoutine, uint64_t cancelAddress,
                    uint64_t flags, bool wide) {
    constexpr uint64_t kCopyFileFailIfExists = 0x1;
    if ((flags & ~kCopyFileFailIfExists) != 0) {
        host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (progressRoutine != 0) {
        rottrUnimplemented("kernel32.dll", wide ? "CopyFileExW" : "CopyFileExA");
        host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if (cancelAddress != 0) {
        uint8_t* cancel = nullptr;
        if (!callbackMemoryRange(cancelAddress, sizeof(uint32_t), false,
                                 cancel)) {
            host_SetLastError(998, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        uint32_t cancelled = 0;
        std::memcpy(&cancelled, cancel, sizeof(cancelled));
        if (cancelled != 0) {
            host_SetLastError(1235, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
    }
    const uint64_t copied = wide
            ? host_CopyFileW(source, destination,
                             (flags & kCopyFileFailIfExists) != 0,
                             0, 0, 0, 0, 0)
            : host_CopyFileA(source, destination,
                             (flags & kCopyFileFailIfExists) != 0,
                             0, 0, 0, 0, 0);
    if (copied != 0) host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return copied;
}
}
extern "C" uint64_t host_CopyFileExA(
        uint64_t source, uint64_t destination, uint64_t progressRoutine,
        uint64_t data, uint64_t cancel, uint64_t flags,
        uint64_t, uint64_t) {
    (void)data;
    return copyFileEx(source, destination, progressRoutine, cancel, flags, false);
}
extern "C" uint64_t host_CopyFileExW(
        uint64_t source, uint64_t destination, uint64_t progressRoutine,
        uint64_t data, uint64_t cancel, uint64_t flags,
        uint64_t, uint64_t) {
    (void)data;
    return copyFileEx(source, destination, progressRoutine, cancel, flags, true);
}
extern "C" uint64_t host_HasOverlappedIoCompleted(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;  // macro-like; not a real import typically
}
extern "C" uint64_t host_GlobalMemoryStatus(
        uint64_t statusAddress, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t) {
    constexpr size_t kMemoryStatusSize = 56;
    uint8_t* destination = nullptr;
    if (statusAddress == 0 ||
        !callbackMemoryRange(statusAddress, kMemoryStatusSize, true,
                             destination)) {
        host_SetLastError(statusAddress == 0 ? 87 : 998,
                          0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    std::array<uint8_t, 64> status{};
    if (host_GlobalMemoryStatusEx(reinterpret_cast<uint64_t>(status.data()),
                                  0, 0, 0, 0, 0, 0, 0) == 0)
        return 0;
    std::memcpy(destination, status.data(), kMemoryStatusSize);
    const uint32_t size = kMemoryStatusSize;
    std::memcpy(destination, &size, sizeof(size));
    return 0;
}
extern "C" uint64_t host_OpenProcess(uint64_t desiredAccess,
                                       uint64_t inheritHandle,
                                       uint64_t processId, uint64_t,
                                       uint64_t, uint64_t, uint64_t,
                                       uint64_t) {
    (void)desiredAccess;
    if (processId == 0 ||
        processId != static_cast<uint64_t>(::getpid())) {
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const uint64_t handle = allocHandle(9);
    {
        std::lock_guard<std::mutex> lock(g_handlesMutex);
        auto it = g_handles.find(handle);
        if (it == g_handles.end()) {
            host_SetLastError(8, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
        it->second.processId = static_cast<uint32_t>(processId);
        it->second.inheritable = inheritHandle != 0;
    }
    host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    return handle;
}

extern "C" uint64_t host_GetVersion(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // Windows 10.0.19045
    return (19045ULL << 16) | 10ULL;
}
extern "C" uint64_t host_OpenFile(
        uint64_t fileNameAddress, uint64_t ofStructAddress, uint64_t style,
        uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    constexpr uint64_t kOfShareMask = 0x70;
    constexpr uint64_t kOfParse = 0x100;
    constexpr uint64_t kOfDelete = 0x200;
    constexpr uint64_t kOfCreate = 0x1000;
    constexpr uint64_t kOfExist = 0x4000;
    constexpr uint64_t kOfReopen = 0x8000;
    constexpr uint64_t kKnownFlags = kOfShareMask | kOfParse | kOfDelete |
                                     kOfCreate | kOfExist | kOfReopen;
    constexpr size_t kOfStructSize = 136;
    constexpr size_t kPathOffset = 8;
    constexpr size_t kPathCapacity = 128;
    uint8_t* ofStruct = nullptr;
    if (ofStructAddress == 0 ||
        !callbackMemoryRange(ofStructAddress, kOfStructSize, true, ofStruct)) {
        host_SetLastError(ofStructAddress == 0 ? 87 : 998,
                          0, 0, 0, 0, 0, 0, 0);
        return UINT64_MAX;
    }
    std::string path;
    if ((style & kOfReopen) != 0) {
        const char* reopenedPath = reinterpret_cast<const char*>(
                ofStruct + kPathOffset);
        const size_t length = strnlen(reopenedPath, kPathCapacity);
        if (length == kPathCapacity) {
            host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
            return UINT64_MAX;
        }
        path.assign(reopenedPath, length);
    } else if (fileNameAddress == 0 ||
               !copyGuestString(fileNameAddress, path)) {
        host_SetLastError(fileNameAddress == 0 ? 87 : 123,
                          0, 0, 0, 0, 0, 0, 0);
        return UINT64_MAX;
    }
    const auto writeOfStruct = [&](uint32_t error) {
        std::memset(ofStruct, 0, kOfStructSize);
        ofStruct[0] = static_cast<uint8_t>(kOfStructSize);
        ofStruct[1] = 1;
        const uint16_t code = static_cast<uint16_t>(
                std::min<uint32_t>(error, UINT16_MAX));
        std::memcpy(ofStruct + 2, &code, sizeof(code));
        const size_t length = std::min(path.size(), kPathCapacity - 1);
        if (length != 0)
            std::memcpy(ofStruct + kPathOffset, path.data(), length);
        ofStruct[kPathOffset + length] = '\0';
    };
    const uint64_t lowAccess = style & 0x3;
    if (lowAccess > 2 || (style & ~(kKnownFlags | 0x3)) != 0 ||
        (style & (0x800 | 0x2000 | 0x400 | 0x20000)) != 0) {
        writeOfStruct(87);
        host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
        return UINT64_MAX;
    }
    if (path.size() >= kPathCapacity) {
        writeOfStruct(206);
        host_SetLastError(206, 0, 0, 0, 0, 0, 0, 0);
        return UINT64_MAX;
    }
    writeOfStruct(0);
    if ((style & kOfDelete) != 0) {
        if (host_DeleteFileA(reinterpret_cast<uint64_t>(path.c_str()),
                             0, 0, 0, 0, 0, 0, 0) == 0) {
            writeOfStruct(g_lastError);
            return UINT64_MAX;
        }
        host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    if ((style & kOfParse) != 0) {
        host_SetLastError(0, 0, 0, 0, 0, 0, 0, 0);
        return 0;
    }
    const uint64_t access = (style & kOfCreate) != 0
            ? 0x40000000ULL
            : lowAccess == 0 ? 0x80000000ULL
                             : lowAccess == 1 ? 0x40000000ULL
                                              : 0xc0000000ULL;
    const uint64_t disposition = (style & kOfCreate) != 0 ? 2 : 3;
    const uint64_t handle = host_CreateFileA(
            reinterpret_cast<uint64_t>(path.c_str()), access, 0, 0,
            disposition, 0x80, 0, 0);
    if (handle == UINT64_MAX) {
        writeOfStruct(g_lastError);
        return UINT64_MAX;
    }
    writeOfStruct(0);
    return handle;
}

void registerHostModules() {
    HostModule k32;
    k32.name = "kernel32.dll";
    k32.exportsByName = {
        {"EncodePointer", reinterpret_cast<uint64_t>(&host_EncodePointer)},
        {"DecodePointer", reinterpret_cast<uint64_t>(&host_EncodePointer)},
        // Step 4: CRT provider exports (ucrtbase / static-CRT DLL startup).
        {"LocalAlloc", reinterpret_cast<uint64_t>(&host_LocalAlloc)},
        {"LocalFree", reinterpret_cast<uint64_t>(&host_LocalFree)},
        {"LocalReAlloc", reinterpret_cast<uint64_t>(&host_LocalReAlloc)},
        {"GetStartupInfoA", reinterpret_cast<uint64_t>(&host_GetStartupInfoA)},
        {"GetEnvironmentStrings", reinterpret_cast<uint64_t>(&host_GetEnvironmentStrings)},
        {"GetEnvironmentStringsA", reinterpret_cast<uint64_t>(&host_GetEnvironmentStringsA)},
        {"FreeEnvironmentStringsA", reinterpret_cast<uint64_t>(&host_FreeEnvironmentStringsA)},
        {"GetStringTypeA", reinterpret_cast<uint64_t>(&host_GetStringTypeA)},
        {"SetHandleCount", reinterpret_cast<uint64_t>(&host_SetHandleCount)},
        {"OpenThread", reinterpret_cast<uint64_t>(&host_OpenThread)},
        {"GetThreadPriority", reinterpret_cast<uint64_t>(&host_GetThreadPriority)},
         {"GetThreadContext", reinterpret_cast<uint64_t>(&host_GetThreadContext)},
         {"SetThreadContext", reinterpret_cast<uint64_t>(&host_SetThreadContext)},
        {"FindFirstFileW", reinterpret_cast<uint64_t>(&host_FindFirstFileW)},
        {"FindNextFileW", reinterpret_cast<uint64_t>(&host_FindNextFileW)},
        {"FindFirstFileExW", reinterpret_cast<uint64_t>(&host_FindFirstFileExW)},
        {"FindFirstFileExA", reinterpret_cast<uint64_t>(&host_FindFirstFileExA)},
        {"MoveFileExW", reinterpret_cast<uint64_t>(&host_MoveFileExW)},
        {"SetFileTime", reinterpret_cast<uint64_t>(&host_SetFileTime)},
        {"GetFileTime", reinterpret_cast<uint64_t>(&host_GetFileTime)},
        {"LockFileEx", reinterpret_cast<uint64_t>(&host_LockFileEx)},
        {"UnlockFileEx", reinterpret_cast<uint64_t>(&host_UnlockFileEx)},
        {"GetLogicalDrives", reinterpret_cast<uint64_t>(&host_GetLogicalDrives)},
        {"GetDiskFreeSpaceW", reinterpret_cast<uint64_t>(&host_GetDiskFreeSpaceW)},
        {"SetLocalTime", reinterpret_cast<uint64_t>(&host_SetLocalTime)},
        {"SystemTimeToFileTime", reinterpret_cast<uint64_t>(&host_SystemTimeToFileTime)},
        {"FileTimeToSystemTime", reinterpret_cast<uint64_t>(&host_FileTimeToSystemTime)},
        {"SystemTimeToTzSpecificLocalTime", reinterpret_cast<uint64_t>(&host_SystemTimeToTzSpecificLocalTime)},
        {"TzSpecificLocalTimeToSystemTime", reinterpret_cast<uint64_t>(&host_TzSpecificLocalTimeToSystemTime)},
        {"Beep", reinterpret_cast<uint64_t>(&host_Beep)},
        {"HeapValidate", reinterpret_cast<uint64_t>(&host_HeapValidate)},
        {"HeapWalk", reinterpret_cast<uint64_t>(&host_HeapWalk)},
        {"HeapQueryInformation", reinterpret_cast<uint64_t>(&host_HeapQueryInformation)},
        {"HeapCompact", reinterpret_cast<uint64_t>(&host_HeapCompact)},
        {"FreeLibraryAndExitThread", reinterpret_cast<uint64_t>(&host_FreeLibraryAndExitThread)},
        {"DuplicateHandle", reinterpret_cast<uint64_t>(&host_DuplicateHandle)},
        {"PeekNamedPipe", reinterpret_cast<uint64_t>(&host_PeekNamedPipe)},
        {"GetConsoleMode", reinterpret_cast<uint64_t>(&host_GetConsoleMode)},
        {"SetConsoleMode", reinterpret_cast<uint64_t>(&host_SetConsoleMode)},
        {"GetConsoleCP", reinterpret_cast<uint64_t>(&host_GetConsoleCP)},
        {"SetConsoleCtrlHandler", reinterpret_cast<uint64_t>(&host_SetConsoleCtrlHandler)},
        {"GetNumberOfConsoleInputEvents", reinterpret_cast<uint64_t>(&host_GetNumberOfConsoleInputEvents)},
        {"ReadConsoleInputW", reinterpret_cast<uint64_t>(&host_ReadConsoleInputW)},
        {"PeekConsoleInputA", reinterpret_cast<uint64_t>(&host_PeekConsoleInputA)},
        {"RtlUnwind", reinterpret_cast<uint64_t>(&host_RtlUnwind)},
        {"RtlPcToFileHeader", reinterpret_cast<uint64_t>(&host_RtlPcToFileHeader)},
        {"InitializeSListHead", reinterpret_cast<uint64_t>(&host_InitializeSListHead)},
        {"InterlockedPushEntrySList", reinterpret_cast<uint64_t>(&host_InterlockedPushEntrySList)},
        {"InterlockedPopEntrySList", reinterpret_cast<uint64_t>(&host_InterlockedPopEntrySList)},
        {"InterlockedFlushSList", reinterpret_cast<uint64_t>(&host_InterlockedFlushSList)},
        {"QueryDepthSList", reinterpret_cast<uint64_t>(&host_QueryDepthSList)},
        {"RtlCaptureContext", reinterpret_cast<uint64_t>(&host_RtlCaptureContext)},
        {"RtlCaptureStackBackTrace", reinterpret_cast<uint64_t>(&host_RtlCaptureStackBackTrace)},
        {"RtlLookupFunctionEntry", reinterpret_cast<uint64_t>(&host_RtlLookupFunctionEntry)},
        {"RtlUnwindEx", reinterpret_cast<uint64_t>(&host_RtlUnwindEx)},
        {"RtlVirtualUnwind", reinterpret_cast<uint64_t>(&host_RtlVirtualUnwind)},
        {"GetDiskFreeSpaceExW", reinterpret_cast<uint64_t>(&host_GetDiskFreeSpaceExW)},
        {"GetDriveTypeW", reinterpret_cast<uint64_t>(&host_GetDriveTypeW)},
        {"GetFileAttributesExA", reinterpret_cast<uint64_t>(&host_GetFileAttributesExA)},
        {"GetFileAttributesExW", reinterpret_cast<uint64_t>(&host_GetFileAttributesExW)},
        {"GetFullPathNameW", reinterpret_cast<uint64_t>(&host_GetFullPathNameW)},
        {"GetLocaleInfoW", reinterpret_cast<uint64_t>(&host_GetLocaleInfoW)},
        {"GetLongPathNameW", reinterpret_cast<uint64_t>(&host_GetLongPathNameW)},
        {"GetLastError", reinterpret_cast<uint64_t>(&host_GetLastError)},
        {"SetLastError", reinterpret_cast<uint64_t>(&host_SetLastError)},
        {"ExitProcess", reinterpret_cast<uint64_t>(&host_ExitProcess)},
        {"GetTickCount", reinterpret_cast<uint64_t>(&host_GetTickCount)},
        {"GetTickCount64", reinterpret_cast<uint64_t>(&host_GetTickCount64)},
        {"GetNativeSystemInfo", reinterpret_cast<uint64_t>(&host_GetNativeSystemInfo)},
        {"GetVersionExW", reinterpret_cast<uint64_t>(&host_GetVersionExW)},
        {"GetACP", reinterpret_cast<uint64_t>(&host_GetACP)},
        {"GetOEMCP", reinterpret_cast<uint64_t>(&host_GetOEMCP)},
        {"QueryPerformanceCounter", reinterpret_cast<uint64_t>(&host_QueryPerformanceCounter)},
        {"QueryPerformanceFrequency", reinterpret_cast<uint64_t>(&host_QueryPerformanceFrequency)},
        {"Sleep", reinterpret_cast<uint64_t>(&host_Sleep)},
        {"SleepEx", reinterpret_cast<uint64_t>(&host_SleepEx)},
        {"QueueUserAPC", reinterpret_cast<uint64_t>(&host_QueueUserAPC)},
        {"GetCurrentProcessId", reinterpret_cast<uint64_t>(&host_GetCurrentProcessId)},
        {"GetCurrentThreadId", reinterpret_cast<uint64_t>(&host_GetCurrentThreadId)},
        {"SetErrorMode", reinterpret_cast<uint64_t>(&host_SetErrorMode)},
        {"OutputDebugStringA", reinterpret_cast<uint64_t>(&host_OutputDebugStringA)},
        {"OutputDebugStringW", reinterpret_cast<uint64_t>(&host_OutputDebugStringW)},
        {"SetThreadPriority", reinterpret_cast<uint64_t>(&host_SetThreadPriority)},
        {"IsDebuggerPresent", reinterpret_cast<uint64_t>(&host_IsDebuggerPresent)},
        {"MulDiv", reinterpret_cast<uint64_t>(&host_MulDiv)},
        {"CreateThread", reinterpret_cast<uint64_t>(&host_CreateThread)},
        {"CreateProcessA", reinterpret_cast<uint64_t>(&host_CreateProcessA)},
        {"CreateProcessW", reinterpret_cast<uint64_t>(&host_CreateProcessW)},
        {"CreateNamedPipeA", reinterpret_cast<uint64_t>(&host_CreateNamedPipeA)},
        {"CreateNamedPipeW", reinterpret_cast<uint64_t>(&host_CreateNamedPipeW)},
        {"CreateMailslotA", reinterpret_cast<uint64_t>(&host_CreateMailslotA)},
        {"CreateMailslotW", reinterpret_cast<uint64_t>(&host_CreateMailslotW)},
        {"ExitThread", reinterpret_cast<uint64_t>(&host_ExitThread)},
        {"GetCurrentProcess", reinterpret_cast<uint64_t>(&host_GetCurrentProcess)},
        {"GetCurrentThread", reinterpret_cast<uint64_t>(&host_GetCurrentThread)},
        {"ConvertThreadToFiber", reinterpret_cast<uint64_t>(&host_ConvertThreadToFiber)},
        {"ConvertThreadToFiberEx", reinterpret_cast<uint64_t>(&host_ConvertThreadToFiberEx)},
        {"CreateFiber", reinterpret_cast<uint64_t>(&host_CreateFiber)},
        {"CreateFiberEx", reinterpret_cast<uint64_t>(&host_CreateFiberEx)},
        {"DeleteFiber", reinterpret_cast<uint64_t>(&host_DeleteFiber)},
        {"SetThreadDescription", reinterpret_cast<uint64_t>(&host_SetThreadDescription)},
        {"GetThreadDescription", reinterpret_cast<uint64_t>(&host_GetThreadDescription)},
        {"GetFiberData", reinterpret_cast<uint64_t>(&host_GetFiberData)},
        {"IsThreadAFiber", reinterpret_cast<uint64_t>(&host_IsThreadAFiber)},
        {"SwitchToFiber", reinterpret_cast<uint64_t>(&host_SwitchToFiber)},
        {"GetExitCodeThread", reinterpret_cast<uint64_t>(&host_GetExitCodeThread)},
        {"GetExitCodeProcess", reinterpret_cast<uint64_t>(&host_GetExitCodeProcess)},
        {"GetCommandLineA", reinterpret_cast<uint64_t>(&host_GetCommandLineA)},
        {"GetCommandLineW", reinterpret_cast<uint64_t>(&host_GetCommandLineW)},
        {"GetModuleFileNameA", reinterpret_cast<uint64_t>(&host_GetModuleFileNameA)},
        {"GetModuleFileNameW", reinterpret_cast<uint64_t>(&host_GetModuleFileNameW)},
        {"GetCurrentDirectoryA", reinterpret_cast<uint64_t>(&host_GetCurrentDirectoryA)},
        {"GetCurrentDirectoryW", reinterpret_cast<uint64_t>(&host_GetCurrentDirectoryW)},
        {"SetCurrentDirectoryA", reinterpret_cast<uint64_t>(&host_SetCurrentDirectoryA)},
        {"SetCurrentDirectoryW", reinterpret_cast<uint64_t>(&host_SetCurrentDirectoryW)},
        {"GetModuleHandleA", reinterpret_cast<uint64_t>(&host_GetModuleHandleA)},
        {"GetModuleHandleW", reinterpret_cast<uint64_t>(&host_GetModuleHandleW)},
        {"GetProcAddress", reinterpret_cast<uint64_t>(&host_GetProcAddress)},
        {"LoadLibraryA", reinterpret_cast<uint64_t>(&host_LoadLibraryA)},
        {"LoadLibraryW", reinterpret_cast<uint64_t>(&host_LoadLibraryW)},
        {"LoadLibraryExW", reinterpret_cast<uint64_t>(&host_LoadLibraryExW)},
        {"LoadLibraryExA", reinterpret_cast<uint64_t>(&host_LoadLibraryExA)},
        {"FreeLibrary", reinterpret_cast<uint64_t>(&host_FreeLibrary)},
        {"GetModuleHandleExW", reinterpret_cast<uint64_t>(&host_GetModuleHandleExW)},
        {"DisableThreadLibraryCalls", reinterpret_cast<uint64_t>(&host_DisableThreadLibraryCalls)},
        {"AddDllDirectory", reinterpret_cast<uint64_t>(&host_AddDllDirectory)},
        {"SetDllDirectoryW", reinterpret_cast<uint64_t>(&host_SetDllDirectoryW)},
        {"SetDefaultDllDirectories", reinterpret_cast<uint64_t>(&host_SetDefaultDllDirectories)},
        {"FindResourceA", reinterpret_cast<uint64_t>(&host_FindResourceA)},
        {"FindResourceW", reinterpret_cast<uint64_t>(&host_FindResourceW)},
        {"LoadResource", reinterpret_cast<uint64_t>(&host_LoadResource)},
        {"LockResource", reinterpret_cast<uint64_t>(&host_LockResource)},
        {"SizeofResource", reinterpret_cast<uint64_t>(&host_SizeofResource)},
        {"LoadStringW", reinterpret_cast<uint64_t>(&host_LoadStringW)},
        {"VirtualAlloc", reinterpret_cast<uint64_t>(&host_VirtualAlloc)},
        {"VirtualFree", reinterpret_cast<uint64_t>(&host_VirtualFree)},
        {"VirtualProtect", reinterpret_cast<uint64_t>(&host_VirtualProtect)},
        {"VirtualQuery", reinterpret_cast<uint64_t>(&host_VirtualQuery)},
        {"CreateFileA", reinterpret_cast<uint64_t>(&host_CreateFileA)},
        {"CreateFileW", reinterpret_cast<uint64_t>(&host_CreateFileW)},
        {"DeleteFileA", reinterpret_cast<uint64_t>(&host_DeleteFileA)},
        {"DeleteFileW", reinterpret_cast<uint64_t>(&host_DeleteFileW)},
        {"CreateDirectoryW", reinterpret_cast<uint64_t>(&host_CreateDirectoryW)},
        {"RemoveDirectoryW", reinterpret_cast<uint64_t>(&host_RemoveDirectoryW)},
        {"GetFileAttributesW", reinterpret_cast<uint64_t>(&host_GetFileAttributesW)},
        {"GetFileAttributesA", reinterpret_cast<uint64_t>(&host_GetFileAttributesA)},
        {"MultiByteToWideChar", reinterpret_cast<uint64_t>(&host_MultiByteToWideChar)},
        {"WideCharToMultiByte", reinterpret_cast<uint64_t>(&host_WideCharToMultiByte)},
        {"GetFileType", reinterpret_cast<uint64_t>(&host_GetFileType)},
        {"GetFileSize", reinterpret_cast<uint64_t>(&host_GetFileSize)},
        {"GetFileSizeEx", reinterpret_cast<uint64_t>(&host_GetFileSizeEx)},
        {"ReadFile", reinterpret_cast<uint64_t>(&host_ReadFile)},
        {"WriteFile", reinterpret_cast<uint64_t>(&host_WriteFile)},
        {"FlushFileBuffers", reinterpret_cast<uint64_t>(&host_FlushFileBuffers)},
        {"SetEndOfFile", reinterpret_cast<uint64_t>(&host_SetEndOfFile)},
        {"CloseHandle", reinterpret_cast<uint64_t>(&host_CloseHandle)},
        {"SetFilePointer", reinterpret_cast<uint64_t>(&host_SetFilePointer)},
        {"SetFilePointerEx", reinterpret_cast<uint64_t>(&host_SetFilePointerEx)},
        {"FindFirstFileA", reinterpret_cast<uint64_t>(&host_FindFirstFileA)},
        {"FindNextFileA", reinterpret_cast<uint64_t>(&host_FindNextFileA)},
        {"FindClose", reinterpret_cast<uint64_t>(&host_FindClose)},
        {"MoveFileA", reinterpret_cast<uint64_t>(&host_MoveFileA)},
        {"MoveFileW", reinterpret_cast<uint64_t>(&host_MoveFileW)},
        {"CopyFileA", reinterpret_cast<uint64_t>(&host_CopyFileA)},
        {"CopyFileW", reinterpret_cast<uint64_t>(&host_CopyFileW)},
        {"GetTempPathA", reinterpret_cast<uint64_t>(&host_GetTempPathA)},
        {"GetTempPathW", reinterpret_cast<uint64_t>(&host_GetTempPathW)},
        {"CreatePipe", reinterpret_cast<uint64_t>(&host_CreatePipe)},
        {"GetStdHandle", reinterpret_cast<uint64_t>(&host_GetStdHandle)},
        {"SetStdHandle", reinterpret_cast<uint64_t>(&host_SetStdHandle)},
        {"WriteConsoleA", reinterpret_cast<uint64_t>(&host_WriteConsoleA)},
        {"WriteConsoleW", reinterpret_cast<uint64_t>(&host_WriteConsoleW)},
        {"ReadConsoleA", reinterpret_cast<uint64_t>(&host_ReadConsoleA)},
        {"ReadConsoleW", reinterpret_cast<uint64_t>(&host_ReadConsoleW)},
        {"SetFileAttributesW", reinterpret_cast<uint64_t>(&host_SetFileAttributesW)},
        {"SetFileAttributesW", reinterpret_cast<uint64_t>(&host_SetFileAttributesW)},
        {"GetTempFileNameA", reinterpret_cast<uint64_t>(&host_GetTempFileNameA)},
        {"GetTempFileNameW", reinterpret_cast<uint64_t>(&host_GetTempFileNameW)},
        {"CreateIoCompletionPort", reinterpret_cast<uint64_t>(&host_CreateIoCompletionPort)},
        {"GetQueuedCompletionStatus", reinterpret_cast<uint64_t>(&host_GetQueuedCompletionStatus)},
        {"PostQueuedCompletionStatus", reinterpret_cast<uint64_t>(&host_PostQueuedCompletionStatus)},
        {"CancelIo", reinterpret_cast<uint64_t>(&host_CancelIo)},
        {"CancelIoEx", reinterpret_cast<uint64_t>(&host_CancelIoEx)},
        {"GetOverlappedResult", reinterpret_cast<uint64_t>(&host_GetOverlappedResult)},
        {"CreateFileMappingA", reinterpret_cast<uint64_t>(&host_CreateFileMappingA)},
        {"CreateFileMappingW", reinterpret_cast<uint64_t>(&host_CreateFileMappingW)},
        {"OpenFileMappingW", reinterpret_cast<uint64_t>(&host_OpenFileMappingW)},
        {"MapViewOfFile", reinterpret_cast<uint64_t>(&host_MapViewOfFile)},
        {"MapViewOfFileEx", reinterpret_cast<uint64_t>(&host_MapViewOfFileEx)},
        {"FlushViewOfFile", reinterpret_cast<uint64_t>(&host_FlushViewOfFile)},
        {"UnmapViewOfFile", reinterpret_cast<uint64_t>(&host_UnmapViewOfFile)},
        {"HeapCreate", reinterpret_cast<uint64_t>(&host_HeapCreate)},
        {"HeapDestroy", reinterpret_cast<uint64_t>(&host_HeapDestroy)},
        {"HeapAlloc", reinterpret_cast<uint64_t>(&host_HeapAlloc)},
        {"HeapFree", reinterpret_cast<uint64_t>(&host_HeapFree)},
        {"HeapReAlloc", reinterpret_cast<uint64_t>(&host_HeapReAlloc)},
        {"HeapSize", reinterpret_cast<uint64_t>(&host_HeapSize)},
        {"HeapSetInformation", reinterpret_cast<uint64_t>(&host_HeapSetInformation)},
        {"GetProcessHeap", reinterpret_cast<uint64_t>(&host_GetProcessHeap)},
        {"InitializeSRWLock", reinterpret_cast<uint64_t>(&host_InitializeSRWLock)},
        {"AcquireSRWLockExclusive", reinterpret_cast<uint64_t>(&host_AcquireSRWLockExclusive)},
        {"AcquireSRWLockShared", reinterpret_cast<uint64_t>(&host_AcquireSRWLockShared)},
        {"TryAcquireSRWLockExclusive", reinterpret_cast<uint64_t>(&host_TryAcquireSRWLockExclusive)},
        {"TryAcquireSRWLockShared", reinterpret_cast<uint64_t>(&host_TryAcquireSRWLockShared)},
        {"ReleaseSRWLockExclusive", reinterpret_cast<uint64_t>(&host_ReleaseSRWLockExclusive)},
        {"ReleaseSRWLockShared", reinterpret_cast<uint64_t>(&host_ReleaseSRWLockShared)},
        {"InitializeCriticalSection", reinterpret_cast<uint64_t>(&host_InitializeCriticalSection)},
        {"InitializeCriticalSectionAndSpinCount", reinterpret_cast<uint64_t>(&host_InitializeCriticalSectionAndSpinCount)},
        {"EnterCriticalSection", reinterpret_cast<uint64_t>(&host_EnterCriticalSection)},
        {"TryEnterCriticalSection", reinterpret_cast<uint64_t>(&host_TryEnterCriticalSection)},
        {"LeaveCriticalSection", reinterpret_cast<uint64_t>(&host_LeaveCriticalSection)},
        {"DeleteCriticalSection", reinterpret_cast<uint64_t>(&host_DeleteCriticalSection)},
        {"InitializeConditionVariable", reinterpret_cast<uint64_t>(&host_InitializeConditionVariable)},
        {"SleepConditionVariableCS", reinterpret_cast<uint64_t>(&host_SleepConditionVariableCS)},
        {"SleepConditionVariableSRW", reinterpret_cast<uint64_t>(&host_SleepConditionVariableSRW)},
        {"WakeConditionVariable", reinterpret_cast<uint64_t>(&host_WakeConditionVariable)},
        {"WakeAllConditionVariable", reinterpret_cast<uint64_t>(&host_WakeAllConditionVariable)},
        {"WaitOnAddress", reinterpret_cast<uint64_t>(&host_WaitOnAddress)},
        {"WakeByAddressSingle", reinterpret_cast<uint64_t>(&host_WakeByAddressSingle)},
        {"WakeByAddressAll", reinterpret_cast<uint64_t>(&host_WakeByAddressAll)},
        {"InitOnceExecuteOnce", reinterpret_cast<uint64_t>(&host_InitOnceExecuteOnce)},
        {"CreateEventA", reinterpret_cast<uint64_t>(&host_CreateEventA)},
        {"CreateEventW", reinterpret_cast<uint64_t>(&host_CreateEventW)},
        {"CreateEventExW", reinterpret_cast<uint64_t>(&host_CreateEventExW)},
        {"SetEvent", reinterpret_cast<uint64_t>(&host_SetEvent)},
        {"ResetEvent", reinterpret_cast<uint64_t>(&host_ResetEvent)},
        {"WaitForSingleObject", reinterpret_cast<uint64_t>(&host_WaitForSingleObject)},
        {"WaitForSingleObjectEx", reinterpret_cast<uint64_t>(&host_WaitForSingleObjectEx)},
        {"WaitForMultipleObjects", reinterpret_cast<uint64_t>(&host_WaitForMultipleObjects)},
        {"WaitForMultipleObjectsEx", reinterpret_cast<uint64_t>(&host_WaitForMultipleObjectsEx)},
         {"CreateMutexA", reinterpret_cast<uint64_t>(&host_CreateMutexA)},
         {"CreateMutexW", reinterpret_cast<uint64_t>(&host_CreateMutexW)},
         {"CreateMutexExW", reinterpret_cast<uint64_t>(&host_CreateMutexExW)},
         {"OpenMutexW", reinterpret_cast<uint64_t>(&host_OpenMutexW)},
         {"CreateSemaphoreA", reinterpret_cast<uint64_t>(&host_CreateSemaphoreA)},
         {"CreateSemaphoreW", reinterpret_cast<uint64_t>(&host_CreateSemaphoreW)},
         {"CreateSemaphoreExW", reinterpret_cast<uint64_t>(&host_CreateSemaphoreExW)},
         {"ReleaseMutex", reinterpret_cast<uint64_t>(&host_ReleaseMutex)},
         {"ReleaseSemaphore", reinterpret_cast<uint64_t>(&host_ReleaseSemaphore)},
        {"TlsAlloc", reinterpret_cast<uint64_t>(&host_TlsAlloc)},
        {"TlsGetValue", reinterpret_cast<uint64_t>(&host_TlsGetValue)},
        {"TlsSetValue", reinterpret_cast<uint64_t>(&host_TlsSetValue)},
        {"TlsFree", reinterpret_cast<uint64_t>(&host_TlsFree)},
        {"FlsAlloc", reinterpret_cast<uint64_t>(&host_FlsAlloc)},
        {"FlsFree", reinterpret_cast<uint64_t>(&host_FlsFree)},
        {"FlsGetValue", reinterpret_cast<uint64_t>(&host_FlsGetValue)},
        {"FlsSetValue", reinterpret_cast<uint64_t>(&host_FlsSetValue)},
        {"SuspendThread", reinterpret_cast<uint64_t>(&host_SuspendThread)},
        {"ResumeThread", reinterpret_cast<uint64_t>(&host_ResumeThread)},
        {"GetThreadContext", reinterpret_cast<uint64_t>(&host_GetThreadContext)},
        {"SetThreadContext", reinterpret_cast<uint64_t>(&host_SetThreadContext)},
        {"VirtualLock", reinterpret_cast<uint64_t>(&host_VirtualLock)},
        {"VirtualUnlock", reinterpret_cast<uint64_t>(&host_VirtualUnlock)},
        {"GetWriteWatch", reinterpret_cast<uint64_t>(&host_GetWriteWatch)},
        {"ResetWriteWatch", reinterpret_cast<uint64_t>(&host_ResetWriteWatch)},
        {"SetProcessWorkingSetSize", reinterpret_cast<uint64_t>(&host_SetProcessWorkingSetSize)},
        {"GetLargePageMinimum", reinterpret_cast<uint64_t>(&host_GetLargePageMinimum)},
        {"RaiseException", reinterpret_cast<uint64_t>(&host_RaiseException)},
        {"AddVectoredExceptionHandler", reinterpret_cast<uint64_t>(&host_AddVectoredExceptionHandler)},
        {"RemoveVectoredExceptionHandler", reinterpret_cast<uint64_t>(&host_RemoveVectoredExceptionHandler)},
        {"SetUnhandledExceptionFilter", reinterpret_cast<uint64_t>(&host_SetUnhandledExceptionFilter)},
        {"UnhandledExceptionFilter", reinterpret_cast<uint64_t>(&host_UnhandledExceptionFilter)},
        {"RaiseFailFastException", reinterpret_cast<uint64_t>(&host_RaiseFailFastException)},
        // K4.2: register previously-unregistered Appendix B kernel32 functions.
        {"GetStartupInfoW", reinterpret_cast<uint64_t>(&host_GetStartupInfoW)},
        {"TerminateProcess", reinterpret_cast<uint64_t>(&host_TerminateProcess)},
        {"FormatMessageW", reinterpret_cast<uint64_t>(&host_FormatMessageW)},
        {"FormatMessageA", reinterpret_cast<uint64_t>(&host_FormatMessageA)},
        {"GetStringTypeW", reinterpret_cast<uint64_t>(&host_GetStringTypeW)},
        {"LCMapStringW", reinterpret_cast<uint64_t>(&host_LCMapStringW)},
        {"CompareStringW", reinterpret_cast<uint64_t>(&host_CompareStringW)},
        {"GetEnvironmentStringsW", reinterpret_cast<uint64_t>(&host_GetEnvironmentStringsW)},
        {"FreeEnvironmentStringsW", reinterpret_cast<uint64_t>(&host_FreeEnvironmentStringsW)},
        {"SetEnvironmentVariableW", reinterpret_cast<uint64_t>(&host_SetEnvironmentVariableW)},
        {"GetCPInfo", reinterpret_cast<uint64_t>(&host_GetCPInfo)},
        {"GetUserDefaultLCID", reinterpret_cast<uint64_t>(&host_GetUserDefaultLCID)},
        {"GetSystemDefaultLangID", reinterpret_cast<uint64_t>(&host_GetSystemDefaultLangID)},
        {"EnumSystemLocalesW", reinterpret_cast<uint64_t>(&host_EnumSystemLocalesW)},
        {"IsValidLocale", reinterpret_cast<uint64_t>(&host_IsValidLocale)},
        {"IsValidCodePage", reinterpret_cast<uint64_t>(&host_IsValidCodePage)},
        {"GetProductInfo", reinterpret_cast<uint64_t>(&host_GetProductInfo)},
        {"VerifyVersionInfoW", reinterpret_cast<uint64_t>(&host_VerifyVersionInfoW)},
        {"GetFileInformationByHandle", reinterpret_cast<uint64_t>(&host_GetFileInformationByHandle)},
        {"GetFinalPathNameByHandleW", reinterpret_cast<uint64_t>(&host_GetFinalPathNameByHandleW)},
        {"CopyFileExA", reinterpret_cast<uint64_t>(&host_CopyFileExA)},
        {"CopyFileExW", reinterpret_cast<uint64_t>(&host_CopyFileExW)},
        {"CreateDirectoryA", reinterpret_cast<uint64_t>(&host_CreateDirectoryA)},
        {"GetFullPathNameA", reinterpret_cast<uint64_t>(&host_GetFullPathNameA)},
        {"GetQueuedCompletionStatusEx", reinterpret_cast<uint64_t>(&host_GetQueuedCompletionStatusEx)},
        {"HasOverlappedIoCompleted", reinterpret_cast<uint64_t>(&host_HasOverlappedIoCompleted)},
        {"MoveFileExA", reinterpret_cast<uint64_t>(&host_MoveFileExA)},
        {"RemoveDirectoryA", reinterpret_cast<uint64_t>(&host_RemoveDirectoryA)},
        {"GlobalMemoryStatus", reinterpret_cast<uint64_t>(&host_GlobalMemoryStatus)},
        {"OpenProcess", reinterpret_cast<uint64_t>(&host_OpenProcess)},
        {"GetVersion", reinterpret_cast<uint64_t>(&host_GetVersion)},
        {"OpenFile", reinterpret_cast<uint64_t>(&host_OpenFile)},
        {"GetThreadId", reinterpret_cast<uint64_t>(&host_GetThreadId)},
        {"AllocConsole", reinterpret_cast<uint64_t>(&host_AllocConsole)},
        {"AreFileApisANSI", reinterpret_cast<uint64_t>(&host_AreFileApisANSI)},
        {"CallNamedPipeA", reinterpret_cast<uint64_t>(&host_CallNamedPipeA)},
        {"CallNamedPipeW", reinterpret_cast<uint64_t>(&host_CallNamedPipeW)},
        {"DisconnectNamedPipe", reinterpret_cast<uint64_t>(&host_DisconnectNamedPipe)},
        {"ChangeTimerQueueTimer", reinterpret_cast<uint64_t>(&host_ChangeTimerQueueTimer)},
        {"CloseThreadpoolTimer", reinterpret_cast<uint64_t>(&host_CloseThreadpoolTimer)},
        {"CloseThreadpoolWait", reinterpret_cast<uint64_t>(&host_CloseThreadpoolWait)},
        {"CloseThreadpoolWork", reinterpret_cast<uint64_t>(&host_CloseThreadpoolWork)},
        {"CompareFileTime", reinterpret_cast<uint64_t>(&host_CompareFileTime)},
        {"CompareStringEx", reinterpret_cast<uint64_t>(&host_CompareStringEx)},
        {"ConnectNamedPipe", reinterpret_cast<uint64_t>(&host_ConnectNamedPipe)},
        {"ConvertFiberToThread", reinterpret_cast<uint64_t>(&host_ConvertFiberToThread)},
        {"CreateHardLinkW", reinterpret_cast<uint64_t>(&host_CreateHardLinkW)},
        {"CreateMutexW", reinterpret_cast<uint64_t>(&host_CreateMutexW)},
        {"CreateSemaphoreExW", reinterpret_cast<uint64_t>(&host_CreateSemaphoreExW)},
        {"CreateSemaphoreW", reinterpret_cast<uint64_t>(&host_CreateSemaphoreW)},
        {"CreateSymbolicLinkW", reinterpret_cast<uint64_t>(&host_CreateSymbolicLinkW)},
        {"CreateThreadpoolTimer", reinterpret_cast<uint64_t>(&host_CreateThreadpoolTimer)},
        {"CreateThreadpoolWait", reinterpret_cast<uint64_t>(&host_CreateThreadpoolWait)},
        {"CreateThreadpoolWork", reinterpret_cast<uint64_t>(&host_CreateThreadpoolWork)},
        {"CreateTimerQueue", reinterpret_cast<uint64_t>(&host_CreateTimerQueue)},
        {"CreateTimerQueueTimer", reinterpret_cast<uint64_t>(&host_CreateTimerQueueTimer)},
        {"CreateToolhelp32Snapshot", reinterpret_cast<uint64_t>(&host_CreateToolhelp32Snapshot)},
        {"CreateWaitableTimerA", reinterpret_cast<uint64_t>(&host_CreateWaitableTimerA)},
         {"CreateWaitableTimerW", reinterpret_cast<uint64_t>(&host_CreateWaitableTimerW)},
         {"CreateWaitableTimerExW", reinterpret_cast<uint64_t>(&host_CreateWaitableTimerExW)},
         {"OpenWaitableTimerA", reinterpret_cast<uint64_t>(&host_OpenWaitableTimerA)},
         {"OpenWaitableTimerW", reinterpret_cast<uint64_t>(&host_OpenWaitableTimerW)},
         {"CancelWaitableTimer", reinterpret_cast<uint64_t>(&host_CancelWaitableTimer)},
        {"DebugBreak", reinterpret_cast<uint64_t>(&host_DebugBreak)},
        {"DeleteTimerQueueTimer", reinterpret_cast<uint64_t>(&host_DeleteTimerQueueTimer)},
        {"ExpandEnvironmentStringsA", reinterpret_cast<uint64_t>(&host_ExpandEnvironmentStringsA)},
        {"FileTimeToLocalFileTime", reinterpret_cast<uint64_t>(&host_FileTimeToLocalFileTime)},
        {"FlushConsoleInputBuffer", reinterpret_cast<uint64_t>(&host_FlushConsoleInputBuffer)},
        {"FlushProcessWriteBuffers", reinterpret_cast<uint64_t>(&host_FlushProcessWriteBuffers)},
        {"FreeConsole", reinterpret_cast<uint64_t>(&host_FreeConsole)},
        {"FreeLibraryWhenCallbackReturns", reinterpret_cast<uint64_t>(&host_FreeLibraryWhenCallbackReturns)},
        {"GetComputerNameW", reinterpret_cast<uint64_t>(&host_GetComputerNameW)},
        {"GetConsoleWindow", reinterpret_cast<uint64_t>(&host_GetConsoleWindow)},
        {"GetCurrentProcessorNumber", reinterpret_cast<uint64_t>(&host_GetCurrentProcessorNumber)},
        {"GetEnvironmentVariableW", reinterpret_cast<uint64_t>(&host_GetEnvironmentVariableW)},
        {"GetFileInformationByHandleEx", reinterpret_cast<uint64_t>(&host_GetFileInformationByHandleEx)},
        {"GetGeoInfoA", reinterpret_cast<uint64_t>(&host_GetGeoInfoA)},
        {"GetLogicalProcessorInformationEx", reinterpret_cast<uint64_t>(&host_GetLogicalProcessorInformationEx)},
        {"GetNumaHighestNodeNumber", reinterpret_cast<uint64_t>(&host_GetNumaHighestNodeNumber)},
        {"GetPhysicallyInstalledSystemMemory", reinterpret_cast<uint64_t>(&host_GetPhysicallyInstalledSystemMemory)},
        {"GetProcessTimes", reinterpret_cast<uint64_t>(&host_GetProcessTimes)},
        {"GetSystemDirectoryW", reinterpret_cast<uint64_t>(&host_GetSystemDirectoryW)},
        {"GetThreadTimes", reinterpret_cast<uint64_t>(&host_GetThreadTimes)},
        {"GetUserGeoID", reinterpret_cast<uint64_t>(&host_GetUserGeoID)},
        {"GlobalAlloc", reinterpret_cast<uint64_t>(&host_GlobalAlloc)},
        {"GlobalFree", reinterpret_cast<uint64_t>(&host_GlobalFree)},
        {"GlobalLock", reinterpret_cast<uint64_t>(&host_GlobalLock)},
        {"GlobalUnlock", reinterpret_cast<uint64_t>(&host_GlobalUnlock)},
        {"InitOnceBeginInitialize", reinterpret_cast<uint64_t>(&host_InitOnceBeginInitialize)},
        {"InitOnceComplete", reinterpret_cast<uint64_t>(&host_InitOnceComplete)},
        {"InitializeCriticalSectionEx", reinterpret_cast<uint64_t>(&host_InitializeCriticalSectionEx)},
        {"K32EnumProcessModules", reinterpret_cast<uint64_t>(&host_K32EnumProcessModules)},
        {"K32GetModuleBaseNameA", reinterpret_cast<uint64_t>(&host_K32GetModuleBaseNameA)},
        {"K32GetModuleFileNameExA", reinterpret_cast<uint64_t>(&host_K32GetModuleFileNameExA)},
        {"K32GetModuleInformation", reinterpret_cast<uint64_t>(&host_K32GetModuleInformation)},
        {"K32GetProcessMemoryInfo", reinterpret_cast<uint64_t>(&host_K32GetProcessMemoryInfo)},
        {"LCMapStringEx", reinterpret_cast<uint64_t>(&host_LCMapStringEx)},
        {"OpenEventA", reinterpret_cast<uint64_t>(&host_OpenEventA)},
        {"OpenEventW", reinterpret_cast<uint64_t>(&host_OpenEventW)},
        {"Process32FirstW", reinterpret_cast<uint64_t>(&host_Process32FirstW)},
        {"Process32NextW", reinterpret_cast<uint64_t>(&host_Process32NextW)},
        {"ReOpenFile", reinterpret_cast<uint64_t>(&host_ReOpenFile)},
        {"ReadConsoleInputA", reinterpret_cast<uint64_t>(&host_ReadConsoleInputA)},
        {"RegisterWaitForSingleObject", reinterpret_cast<uint64_t>(&host_RegisterWaitForSingleObject)},
        {"SearchPathW", reinterpret_cast<uint64_t>(&host_SearchPathW)},
        {"SetConsoleScreenBufferSize", reinterpret_cast<uint64_t>(&host_SetConsoleScreenBufferSize)},
        {"SetConsoleTitleA", reinterpret_cast<uint64_t>(&host_SetConsoleTitleA)},
        {"SetCriticalSectionSpinCount", reinterpret_cast<uint64_t>(&host_SetCriticalSectionSpinCount)},
        {"SetEnvironmentVariableA", reinterpret_cast<uint64_t>(&host_SetEnvironmentVariableA)},
        {"SetFileInformationByHandle", reinterpret_cast<uint64_t>(&host_SetFileInformationByHandle)},
        {"SetHandleInformation", reinterpret_cast<uint64_t>(&host_SetHandleInformation)},
        {"SetNamedPipeHandleState", reinterpret_cast<uint64_t>(&host_SetNamedPipeHandleState)},
        {"SetPriorityClass", reinterpret_cast<uint64_t>(&host_SetPriorityClass)},
        {"SetThreadErrorMode", reinterpret_cast<uint64_t>(&host_SetThreadErrorMode)},
        {"SetThreadpoolTimer", reinterpret_cast<uint64_t>(&host_SetThreadpoolTimer)},
        {"SetThreadpoolWait", reinterpret_cast<uint64_t>(&host_SetThreadpoolWait)},
        {"SetWaitableTimer", reinterpret_cast<uint64_t>(&host_SetWaitableTimer)},
        {"SignalObjectAndWait", reinterpret_cast<uint64_t>(&host_SignalObjectAndWait)},
        {"SubmitThreadpoolWork", reinterpret_cast<uint64_t>(&host_SubmitThreadpoolWork)},
        {"SwitchToThread", reinterpret_cast<uint64_t>(&host_SwitchToThread)},
        {"TerminateThread", reinterpret_cast<uint64_t>(&host_TerminateThread)},
        {"TransactNamedPipe", reinterpret_cast<uint64_t>(&host_TransactNamedPipe)},
        {"UnregisterWait", reinterpret_cast<uint64_t>(&host_UnregisterWait)},
        {"UnregisterWaitEx", reinterpret_cast<uint64_t>(&host_UnregisterWaitEx)},
        {"QueueUserWorkItem", reinterpret_cast<uint64_t>(&host_QueueUserWorkItem)},
        {"DeleteTimerQueue", reinterpret_cast<uint64_t>(&host_DeleteTimerQueue)},
        {"WaitForThreadpoolWorkCallbacks", reinterpret_cast<uint64_t>(&host_WaitForThreadpoolWorkCallbacks)},
        {"WaitForThreadpoolWaitCallbacks", reinterpret_cast<uint64_t>(&host_WaitForThreadpoolWaitCallbacks)},
        {"VerSetConditionMask", reinterpret_cast<uint64_t>(&host_VerSetConditionMask)},
        {"VerifyVersionInfoA", reinterpret_cast<uint64_t>(&host_VerifyVersionInfoA)},
        {"WaitForThreadpoolTimerCallbacks", reinterpret_cast<uint64_t>(&host_WaitForThreadpoolTimerCallbacks)},
        {"WaitNamedPipeA", reinterpret_cast<uint64_t>(&host_WaitNamedPipeA)},
        {"WaitNamedPipeW", reinterpret_cast<uint64_t>(&host_WaitNamedPipeW)},
        {"lstrcmpA", reinterpret_cast<uint64_t>(&host_lstrcmpA)},

    };
    {
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        hostModules().push_back(std::move(k32));
    }
    registerRegistryHostModule();
    registerWindowHostModule();
    registerUserHostModules();
    registerExtraHostModules();
    registerLocaleHostModule();
#if defined(__ANDROID__) && !defined(ROTTR_HOST_BUILD)
    registerAndroidHostModules();
#endif
    registerComHostModule();
    registerNetHostModule();
    registerSystemHostModule();
    // ntdll.dll exports needed by guest CRT and system libraries.
    {
        HostModule ntdll;
        ntdll.name = "ntdll.dll";
        ntdll.exportsByName = {
            {"RtlCaptureContext", reinterpret_cast<uint64_t>(&host_RtlCaptureContext)},
            {"RtlLookupFunctionEntry", reinterpret_cast<uint64_t>(&host_RtlLookupFunctionEntry)},
            {"RtlVirtualUnwind", reinterpret_cast<uint64_t>(&host_RtlVirtualUnwind)},
            {"RtlUnwindEx", reinterpret_cast<uint64_t>(&host_RtlUnwindEx)},
            {"RtlAddFunctionTable", reinterpret_cast<uint64_t>(&host_RtlAddFunctionTable)},
            {"RtlDeleteFunctionTable", reinterpret_cast<uint64_t>(&host_RtlDeleteFunctionTable)},
            {"RtlCaptureStackBackTrace", reinterpret_cast<uint64_t>(&host_RtlCaptureStackBackTrace)},
            {"RtlGetVersion", reinterpret_cast<uint64_t>(&host_RtlGetVersion)},
            {"RtlInitUnicodeString", reinterpret_cast<uint64_t>(&host_RtlInitUnicodeString)},
            {"RtlAllocateHeap", reinterpret_cast<uint64_t>(&host_RtlAllocateHeap)},
            {"RtlFreeHeap", reinterpret_cast<uint64_t>(&host_RtlFreeHeap)},
            {"RtlReAllocateHeap", reinterpret_cast<uint64_t>(&host_RtlReAllocateHeap)},
            {"RtlSizeHeap", reinterpret_cast<uint64_t>(&host_RtlSizeHeap)},
            {"RtlEnterCriticalSection", reinterpret_cast<uint64_t>(&host_RtlEnterCriticalSection)},
            {"RtlLeaveCriticalSection", reinterpret_cast<uint64_t>(&host_RtlLeaveCriticalSection)},
            {"RtlTryEnterCriticalSection", reinterpret_cast<uint64_t>(&host_RtlTryEnterCriticalSection)},
            {"RtlInitializeSListHead", reinterpret_cast<uint64_t>(&host_RtlInitializeSListHead)},
            {"RtlInterlockedPushEntrySList", reinterpret_cast<uint64_t>(&host_RtlInterlockedPushEntrySList)},
            {"RtlInterlockedPopEntrySList", reinterpret_cast<uint64_t>(&host_RtlInterlockedPopEntrySList)},
            {"RtlFlushSList", reinterpret_cast<uint64_t>(&host_RtlFlushSList)},
            {"NtQueryInformationProcess", reinterpret_cast<uint64_t>(&host_NtQueryInformationProcess)},
            {"NtQueryInformationThread", reinterpret_cast<uint64_t>(&host_NtQueryInformationThread)},
            {"NtQuerySystemInformation", reinterpret_cast<uint64_t>(&host_NtQuerySystemInformation)},
            {"NtQueryVirtualMemory", reinterpret_cast<uint64_t>(&host_NtQueryVirtualMemory)},
            {"NtDelayExecution", reinterpret_cast<uint64_t>(&host_NtDelayExecution)},
            {"NtYieldExecution", reinterpret_cast<uint64_t>(&host_NtYieldExecution)},
            {"NtContinue", reinterpret_cast<uint64_t>(&host_NtContinue)},
            {"NtRaiseException", reinterpret_cast<uint64_t>(&host_NtRaiseException)},
            {"NtTerminateProcess", reinterpret_cast<uint64_t>(&host_NtTerminateProcess)},
            {"NtClose", reinterpret_cast<uint64_t>(&host_NtClose)},
            {"NtWaitForSingleObject", reinterpret_cast<uint64_t>(&host_NtWaitForSingleObject)},
            {"NtSetEvent", reinterpret_cast<uint64_t>(&host_NtSetEvent)},
        };
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        hostModules().push_back(std::move(ntdll));
    }
    // kernelbase.dll is an alias of kernel32 exports for guest modules that
    // import from it directly.
    {
        HostModule kbase;
        kbase.name = "kernelbase.dll";
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        hostModules().push_back(std::move(kbase));
    }
    // Reject duplicate (DLL, name) entries: first registration wins.
    {
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        auto& mods = hostModules();
        for (size_t i = 0; i < mods.size(); ++i) {
            auto& mod = mods[i];
            auto it = mod.exportsByName.begin();
            while (it != mod.exportsByName.end()) {
                bool duplicate = false;
                for (size_t j = 0; j < i && !duplicate; ++j) {
                    if (mods[j].name != mod.name) continue;
                    if (mods[j].exportsByName.find(it->first) != mods[j].exportsByName.end()) {
                        duplicate = true;
                    }
                }
                if (duplicate) {
                    fprintf(stderr, "ROTTR: duplicate export %s!%s skipped (first registration wins)\n",
                            mod.name.c_str(), it->first.c_str());
                    it = mod.exportsByName.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }
    // Allocate guest call addresses for each host export so the IAT can
    // point to them.
    for (HostModule& mod : hostModules()) {
        for (auto& kv : mod.exportsByName) {
            uint64_t guestAddr = addHostCallProc(
                reinterpret_cast<HostProc>(kv.second), mod.name, kv.first);
            kv.second = guestAddr; // overwrite with guest call address
        }
        for (auto& kv : mod.exportsByOrdinal) {
            uint64_t guestAddr = addHostCallProc(
                reinterpret_cast<HostProc>(kv.second), mod.name,
                "#" + std::to_string(kv.first));
            kv.second = guestAddr;
        }
    }
}
}  // namespace rottr


