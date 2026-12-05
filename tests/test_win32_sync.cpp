// Roadmap step 37: Implement events, mutexes, semaphores, critical sections,
// SRW locks, condition variables and waits.
// Pass: stress test runs with no deadlock and correct synchronization.
#include "rottr/x64_bridge.h"

#include <cstdio>
#include <cstdint>
#include <cstring>
#include <pthread.h>
#include <vector>
#include <atomic>
#include <chrono>
#include <thread>
#include <unistd.h>

extern "C" {
namespace rottr {
uint64_t host_InitializeCriticalSection(uint64_t csPtr, uint64_t,
                                        uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_K32EnumProcessModules(
        uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t);
uint64_t host_CreateIoCompletionPort(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_PostQueuedCompletionStatus(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_GetQueuedCompletionStatusEx(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_InitializeCriticalSectionEx(
        uint64_t csPtr, uint64_t spinCount, uint64_t flags, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_SetCriticalSectionSpinCount(
        uint64_t csPtr, uint64_t spinCount, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t);
uint64_t host_InitializeCriticalSectionAndSpinCount(
        uint64_t csPtr, uint64_t spinCount, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t);
uint64_t host_TryEnterCriticalSection(uint64_t csPtr, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t);
uint64_t host_EnterCriticalSection(uint64_t csPtr, uint64_t,
                                   uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_LeaveCriticalSection(uint64_t csPtr, uint64_t,
                                   uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_DeleteCriticalSection(uint64_t csPtr, uint64_t,
                                    uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_CreateEventA(uint64_t sa, uint64_t manualReset,
                           uint64_t initialState, uint64_t name,
                           uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_CreateEventW(uint64_t sa, uint64_t manualReset,
                           uint64_t initialState, uint64_t name,
                           uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_CreateEventExW(uint64_t sa, uint64_t name, uint64_t flags,
                             uint64_t desiredAccess, uint64_t, uint64_t,
                             uint64_t, uint64_t);
uint64_t host_SetEvent(uint64_t event, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_ResetEvent(uint64_t event, uint64_t, uint64_t, uint64_t,
                         uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_WaitForSingleObject(uint64_t handle, uint64_t timeout,
                                  uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t);
uint64_t host_WaitForSingleObjectEx(uint64_t handle, uint64_t timeout,
                                    uint64_t alertable, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t);
uint64_t host_GetLastError(uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_AllocConsole(uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_FreeConsole(uint64_t, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_GetConsoleWindow(uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_SetConsoleTitleA(uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_SetConsoleScreenBufferSize(uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t);
uint64_t host_ReadConsoleInputA(uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_FlushConsoleInputBuffer(uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t);
uint64_t host_ReadConsoleW(uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_IsDebuggerPresent(uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_MulDiv(uint64_t numerator, uint64_t multiplier,
                     uint64_t divisor, uint64_t, uint64_t, uint64_t,
                     uint64_t, uint64_t);
uint64_t host_CreateMutexA(uint64_t sa, uint64_t initialOwner,
                           uint64_t name, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_CreateMutexW(uint64_t sa, uint64_t initialOwner,
                           uint64_t name, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_CreateMutexExW(uint64_t sa, uint64_t name, uint64_t flags,
                             uint64_t access, uint64_t, uint64_t,
                             uint64_t, uint64_t);
uint64_t host_OpenMutexW(uint64_t access, uint64_t inherit,
                         uint64_t name, uint64_t, uint64_t, uint64_t,
                         uint64_t, uint64_t);
uint64_t host_CreateSemaphoreW(uint64_t sa, uint64_t initialCount,
                               uint64_t maxCount, uint64_t name,
                               uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_CreateSemaphoreExW(uint64_t sa, uint64_t initialCount,
                                 uint64_t maxCount, uint64_t name,
                                 uint64_t flags, uint64_t, uint64_t,
                                 uint64_t);
uint64_t host_CreateWaitableTimerA(uint64_t sa, uint64_t manualReset,
                                   uint64_t name, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t);
uint64_t host_CreateWaitableTimerW(uint64_t sa, uint64_t manualReset,
                                   uint64_t name, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t);
uint64_t host_CreateWaitableTimerExW(uint64_t sa, uint64_t name,
                                     uint64_t flags, uint64_t access,
                                     uint64_t, uint64_t, uint64_t,
                                     uint64_t);
uint64_t host_SetWaitableTimer(uint64_t timer, uint64_t dueTime,
                               uint64_t period, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t);
uint64_t host_CancelWaitableTimer(uint64_t timer, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t);
uint64_t host_OpenWaitableTimerA(uint64_t access, uint64_t inherit,
                                 uint64_t name, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t);
uint64_t host_OpenWaitableTimerW(uint64_t access, uint64_t inherit,
                                 uint64_t name, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t);
uint64_t host_SignalObjectAndWait(uint64_t signal, uint64_t wait,
                                  uint64_t timeout, uint64_t alertable,
                                  uint64_t, uint64_t, uint64_t,
                                  uint64_t);
uint64_t host_InitOnceBeginInitialize(uint64_t initOnce, uint64_t flags,
                                      uint64_t pendingPtr,
                                      uint64_t contextPtr, uint64_t,
                                      uint64_t, uint64_t, uint64_t);
uint64_t host_InitOnceComplete(uint64_t initOnce, uint64_t flags,
                               uint64_t context, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t);
uint64_t host_SwitchToThread(uint64_t, uint64_t, uint64_t, uint64_t,
                             uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_ReleaseMutex(uint64_t mutex, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t);
uint64_t host_CreateSemaphoreA(uint64_t sa, uint64_t initialCount,
                               uint64_t maxCount, uint64_t name,
                               uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_ReleaseSemaphore(uint64_t sem, uint64_t count,
                               uint64_t prevCount, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_CloseHandle(uint64_t handle, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t);
uint64_t host_InitializeSRWLock(uint64_t lockPtr, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t);
uint64_t host_AcquireSRWLockExclusive(uint64_t lockPtr, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t);
uint64_t host_AcquireSRWLockShared(uint64_t lockPtr, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t);
uint64_t host_TryAcquireSRWLockExclusive(uint64_t lockPtr, uint64_t,
                                         uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t);
uint64_t host_TryAcquireSRWLockShared(uint64_t lockPtr, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t);
uint64_t host_ReleaseSRWLockExclusive(uint64_t lockPtr, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t);
uint64_t host_ReleaseSRWLockShared(uint64_t lockPtr, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t);
uint64_t host_InitializeConditionVariable(uint64_t conditionPtr, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t);
uint64_t host_SleepConditionVariableCS(uint64_t conditionPtr, uint64_t csPtr,
                                       uint64_t timeout, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t);
uint64_t host_SleepConditionVariableSRW(uint64_t conditionPtr, uint64_t lockPtr,
                                        uint64_t timeout, uint64_t flags,
                                        uint64_t, uint64_t, uint64_t,
                                        uint64_t);
uint64_t host_WakeConditionVariable(uint64_t conditionPtr, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t);
uint64_t host_WakeAllConditionVariable(uint64_t conditionPtr, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t);
}  // namespace rottr
}

namespace {
[[maybe_unused]] bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}
bool moduleEnumerationWithoutRegistryFailsHonestly() {
    uint32_t needed = 0;
    const uint64_t result = rottr::host_K32EnumProcessModules(
            static_cast<uint64_t>(-1), 0, 0,
            reinterpret_cast<uint64_t>(&needed), 0, 0, 0, 0);
    return result == 0 &&
           rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 299;
}
bool completionPortBatchWorks() {
    const uint64_t port = rottr::host_CreateIoCompletionPort(
            UINT64_MAX, 0, 0, 0, 0, 0, 0, 0);
    if (port == 0) return false;
    alignas(8) uint8_t entries[64]{};
    uint32_t removed = 0;
    if (rottr::host_GetQueuedCompletionStatusEx(
                port, reinterpret_cast<uint64_t>(entries), 2,
                reinterpret_cast<uint64_t>(&removed), 0, 1, 0, 0) != 0 ||
        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) != 50 ||
        rottr::host_GetQueuedCompletionStatusEx(
                port, reinterpret_cast<uint64_t>(entries), 0,
                reinterpret_cast<uint64_t>(&removed), 0, 0, 0, 0) != 0 ||
        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) != 87)
        return false;
    if (rottr::host_PostQueuedCompletionStatus(
                port, 17, 0x1122334455667788ULL, 0x12345000,
                0, 0, 0, 0) == 0 ||
        rottr::host_PostQueuedCompletionStatus(
                port, 29, 0x8877665544332211ULL, 0x87654000,
                0, 0, 0, 0) == 0)
        return false;
    if (rottr::host_GetQueuedCompletionStatusEx(
                port, reinterpret_cast<uint64_t>(entries), 2,
                reinterpret_cast<uint64_t>(&removed), 0, 0, 0, 0) == 0 ||
        removed != 2)
        return false;
    uint64_t firstKey = 0, firstOverlapped = 0, firstStatus = 1;
    uint32_t firstBytes = 0;
    uint64_t secondKey = 0, secondOverlapped = 0;
    uint32_t secondBytes = 0;
    std::memcpy(&firstKey, entries, sizeof(firstKey));
    std::memcpy(&firstOverlapped, entries + 8, sizeof(firstOverlapped));
    std::memcpy(&firstStatus, entries + 16, sizeof(firstStatus));
    std::memcpy(&firstBytes, entries + 24, sizeof(firstBytes));
    std::memcpy(&secondKey, entries + 32, sizeof(secondKey));
    std::memcpy(&secondOverlapped, entries + 40, sizeof(secondOverlapped));
    std::memcpy(&secondBytes, entries + 56, sizeof(secondBytes));
    if (firstKey != 0x1122334455667788ULL ||
        firstOverlapped != 0x12345000 || firstStatus != 0 ||
        firstBytes != 17 || secondKey != 0x8877665544332211ULL ||
        secondOverlapped != 0x87654000 || secondBytes != 29)
        return false;
    if (rottr::host_PostQueuedCompletionStatus(
                port, 41, 0xabcdef, 0x76543000,
                0, 0, 0, 0) == 0)
        return false;
    removed = 0;
    if (rottr::host_GetQueuedCompletionStatusEx(
                port, reinterpret_cast<uint64_t>(entries), 2,
                reinterpret_cast<uint64_t>(&removed), 0, 0, 0, 0) == 0 ||
        removed != 1)
        return false;
    std::memcpy(&firstKey, entries, sizeof(firstKey));
    std::memcpy(&firstOverlapped, entries + 8, sizeof(firstOverlapped));
    std::memcpy(&firstBytes, entries + 24, sizeof(firstBytes));
    if (firstKey != 0xabcdef || firstOverlapped != 0x76543000 ||
        firstBytes != 41)
        return false;
    if (rottr::host_PostQueuedCompletionStatus(
                port, 53, 0xdeadbeef, 0x1234abcd,
                0, 0, 0, 0) == 0 ||
        rottr::host_GetQueuedCompletionStatusEx(
                port, 0, 2, reinterpret_cast<uint64_t>(&removed),
                0, 0, 0, 0) != 0 ||
        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) != 998)
        return false;
    if (rottr::host_GetQueuedCompletionStatusEx(
                port, reinterpret_cast<uint64_t>(entries), 2,
                reinterpret_cast<uint64_t>(&removed), 0, 0, 0, 0) == 0 ||
        removed != 1)
        return false;
    std::memcpy(&firstKey, entries, sizeof(firstKey));
    if (firstKey != 0xdeadbeef) return false;
    removed = UINT32_MAX;
    const bool timeout = rottr::host_GetQueuedCompletionStatusEx(
                                 port, reinterpret_cast<uint64_t>(entries), 2,
                                 reinterpret_cast<uint64_t>(&removed),
                                 0, 0, 0, 0) == 0 &&
                         removed == 0 &&
                         rottr::host_GetLastError(
                                 0, 0, 0, 0, 0, 0, 0, 0) == 258;
    const bool invalidPort = rottr::host_GetQueuedCompletionStatusEx(
                                     UINT64_MAX,
                                     reinterpret_cast<uint64_t>(entries), 2,
                                     reinterpret_cast<uint64_t>(&removed),
                                     0, 0, 0, 0) == 0 &&
                             rottr::host_GetLastError(
                                     0, 0, 0, 0, 0, 0, 0, 0) == 6;
    return timeout && invalidPort &&
           rottr::host_CloseHandle(port, 0, 0, 0, 0, 0, 0, 0) == 1;
}

bool unsupportedConsoleApisReportErrors() {
    const auto unsupported = [] { return rottr::host_GetLastError(
            0, 0, 0, 0, 0, 0, 0, 0) == 50; };
    if (rottr::host_AllocConsole(0, 0, 0, 0, 0, 0, 0, 0) != 0 ||
        !unsupported() ||
        rottr::host_FreeConsole(0, 0, 0, 0, 0, 0, 0, 0) != 0 ||
        !unsupported() ||
        rottr::host_SetConsoleTitleA(0, 0, 0, 0, 0, 0, 0, 0) != 0 ||
        !unsupported() ||
        rottr::host_SetConsoleScreenBufferSize(
                0, 0, 0, 0, 0, 0, 0, 0) != 0 ||
        !unsupported() ||
        rottr::host_ReadConsoleInputA(
                0, 0, 0, 0, 0, 0, 0, 0) != 0 ||
        !unsupported() ||
        rottr::host_FlushConsoleInputBuffer(
                0, 0, 0, 0, 0, 0, 0, 0) != 0 ||
        !unsupported())
        return false;
    // B2: ReadConsoleW has no input handle to read from, so it must fail with
    // ERROR_INVALID_HANDLE instead of claiming success with empty data.
    if (rottr::host_ReadConsoleW(0, 0, 0, 0, 0, 0, 0, 0) != 0 ||
        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) != 6)
        return false;
    return rottr::host_GetConsoleWindow(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
           rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 0;
}
}  // namespace

// Shared counter protected by a critical section.
static uint64_t g_counter = 0;
static uint64_t g_cs = 0x1000;
static uint64_t g_srwCounter = 0;
static uint64_t g_srwLock = 0x3000;

static void* worker(void* arg) {
    intptr_t iterations = (intptr_t)arg;
    for (int i = 0; i < iterations; ++i) {
        rottr::host_EnterCriticalSection(g_cs, 0, 0, 0, 0, 0, 0, 0);
        uint64_t v = g_counter;
        g_counter = v + 1;
        rottr::host_LeaveCriticalSection(g_cs, 0, 0, 0, 0, 0, 0, 0);
    }
    return nullptr;
}

static void* srwWorker(void* arg) {
    intptr_t iterations = (intptr_t)arg;
    for (int i = 0; i < iterations; ++i) {
        rottr::host_AcquireSRWLockExclusive(g_srwLock, 0, 0, 0, 0, 0, 0, 0);
        ++g_srwCounter;
        rottr::host_ReleaseSRWLockExclusive(g_srwLock, 0, 0, 0, 0, 0, 0, 0);
    }
    return nullptr;
}

struct SrwTryResults {
    uint64_t exclusive = 0;
    uint64_t shared = 0;
    uint64_t invalidRelease = 0;
};

struct ConditionWaitInfo {
    uint64_t condition = 0;
    uint64_t lock = 0;
    std::atomic<int>* ready = nullptr;
    uint64_t result = 0;
    bool useSrw = false;
    bool shared = false;
};

static void* conditionWaiter(void* arg) {
    auto* info = static_cast<ConditionWaitInfo*>(arg);
    if (info->useSrw) {
        if (info->shared)
            rottr::host_AcquireSRWLockShared(
                    info->lock, 0, 0, 0, 0, 0, 0, 0);
        else
            rottr::host_AcquireSRWLockExclusive(
                    info->lock, 0, 0, 0, 0, 0, 0, 0);
    } else {
        rottr::host_EnterCriticalSection(
                info->lock, 0, 0, 0, 0, 0, 0, 0);
    }
    ++(*info->ready);
    info->result = info->useSrw
            ? rottr::host_SleepConditionVariableSRW(
                      info->condition, info->lock, 1000,
                      info->shared ? 1 : 0, 0, 0, 0, 0)
            : rottr::host_SleepConditionVariableCS(
                      info->condition, info->lock, 1000, 0, 0, 0, 0, 0);
    if (info->useSrw) {
        if (info->shared)
            rottr::host_ReleaseSRWLockShared(
                    info->lock, 0, 0, 0, 0, 0, 0, 0);
        else
            rottr::host_ReleaseSRWLockExclusive(
                    info->lock, 0, 0, 0, 0, 0, 0, 0);
    } else {
        rottr::host_LeaveCriticalSection(
                info->lock, 0, 0, 0, 0, 0, 0, 0);
    }
    return nullptr;
}

static bool runConditionWaitCase(uint64_t condition, uint64_t lock,
                                 bool useSrw, bool shared, int waiterCount,
                                 bool wakeAll) {
    std::atomic<int> ready{0};
    std::vector<ConditionWaitInfo> infos(static_cast<size_t>(waiterCount));
    std::vector<pthread_t> threads(static_cast<size_t>(waiterCount));
    for (int i = 0; i < waiterCount; ++i) {
        infos[static_cast<size_t>(i)] = {
                condition, lock, &ready, 0, useSrw, shared};
        if (pthread_create(&threads[static_cast<size_t>(i)], nullptr,
                           conditionWaiter,
                           &infos[static_cast<size_t>(i)]) != 0)
            return false;
    }
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(2);
    while (ready.load() != waiterCount &&
           std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    if (ready.load() != waiterCount) return false;

    if (useSrw) {
        if (!rottr::host_AcquireSRWLockExclusive(
                    lock, 0, 0, 0, 0, 0, 0, 0))
            return false;
        if (wakeAll)
            rottr::host_WakeAllConditionVariable(
                    condition, 0, 0, 0, 0, 0, 0, 0);
        else
            rottr::host_WakeConditionVariable(
                    condition, 0, 0, 0, 0, 0, 0, 0);
        rottr::host_ReleaseSRWLockExclusive(lock, 0, 0, 0, 0, 0, 0, 0);
    } else {
        if (!rottr::host_EnterCriticalSection(
                    lock, 0, 0, 0, 0, 0, 0, 0))
            return false;
        if (wakeAll)
            rottr::host_WakeAllConditionVariable(
                    condition, 0, 0, 0, 0, 0, 0, 0);
        else
            rottr::host_WakeConditionVariable(
                    condition, 0, 0, 0, 0, 0, 0, 0);
        rottr::host_LeaveCriticalSection(lock, 0, 0, 0, 0, 0, 0, 0);
    }
    for (auto& thread : threads) pthread_join(thread, nullptr);
    for (const auto& info : infos)
        if (info.result != 1) return false;
    return true;
}

static void* trySrwWhileExclusive(void* arg) {
    auto* results = static_cast<SrwTryResults*>(arg);
    results->exclusive = rottr::host_TryAcquireSRWLockExclusive(
            g_srwLock, 0, 0, 0, 0, 0, 0, 0);
    if (results->exclusive)
        rottr::host_ReleaseSRWLockExclusive(
                g_srwLock, 0, 0, 0, 0, 0, 0, 0);
    results->shared = rottr::host_TryAcquireSRWLockShared(
            g_srwLock, 0, 0, 0, 0, 0, 0, 0);
    if (results->shared)
        rottr::host_ReleaseSRWLockShared(
                g_srwLock, 0, 0, 0, 0, 0, 0, 0);
    results->invalidRelease = rottr::host_ReleaseSRWLockExclusive(
            g_srwLock, 0, 0, 0, 0, 0, 0, 0);
    return nullptr;
}

struct DelayedEventSignal {
    uint64_t event;
};

static void* signalEventLater(void* arg) {
    const auto* signal = static_cast<DelayedEventSignal*>(arg);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    rottr::host_SetEvent(signal->event, 0, 0, 0, 0, 0, 0, 0);
    return nullptr;
}

struct DelayedSemaphoreRelease {
    uint64_t semaphore;
};

static void* releaseSemaphoreLater(void* arg) {
    const auto* release = static_cast<DelayedSemaphoreRelease*>(arg);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    rottr::host_ReleaseSemaphore(release->semaphore, 1, 0, 0, 0, 0, 0, 0);
    return nullptr;
}

struct MutexReleaseAttempt {
    uint64_t mutex;
    uint64_t result = 0;
};

static void* releaseMutexFromOtherThread(void* arg) {
    auto* attempt = static_cast<MutexReleaseAttempt*>(arg);
    attempt->result =
            rottr::host_ReleaseMutex(attempt->mutex, 0, 0, 0, 0, 0, 0, 0);
    return nullptr;
}

struct NamedWaitAttempt {
    uint64_t handle;
    uint64_t timeout;
    uint64_t result = ~0ULL;
};

static void* waitOnNamedHandle(void* arg) {
    auto* attempt = static_cast<NamedWaitAttempt*>(arg);
    attempt->result = rottr::host_WaitForSingleObject(
            attempt->handle, attempt->timeout, 0, 0, 0, 0, 0, 0);
    return nullptr;
}

int main() {
    if (!expect(moduleEnumerationWithoutRegistryFailsHonestly(),
                "module enumeration without a registry must report partial copy"))
        return 1;
    if (!expect(completionPortBatchWorks(),
                "GetQueuedCompletionStatusEx must dequeue completion batches") ||
        !expect(unsupportedConsoleApisReportErrors(),
                "unsupported console operations must expose platform errors"))
        return 1;
    if (!expect(rottr::host_IsDebuggerPresent(0, 0, 0, 0, 0, 0, 0, 0) == 0,
                "IsDebuggerPresent must report no Windows debugger") ||
        !expect(rottr::host_MulDiv(3, 1, 2, 0, 0, 0, 0, 0) == 2 &&
                        rottr::host_MulDiv(
                                static_cast<uint32_t>(-3), 1, 2, 0, 0, 0, 0,
                                0) == static_cast<uint32_t>(-2),
                "MulDiv must round positive and negative results to nearest") ||
        !expect(rottr::host_MulDiv(1, 1, 0, 0, 0, 0, 0, 0) == UINT32_MAX &&
                        rottr::host_MulDiv(
                                INT32_MAX, 2, 1, 0, 0, 0, 0, 0) == UINT32_MAX,
                "MulDiv must return -1 for zero divisors and overflow"))
        return 1;

    constexpr uint64_t csEx = 0x1ff0;
    if (!expect(rottr::host_InitializeCriticalSectionEx(
                        csEx, 4000, 0x01000000, 0, 0, 0, 0, 0) == 1,
                "InitializeCriticalSectionEx must accept the supported flag and succeed") ||
        !expect(rottr::host_SetCriticalSectionSpinCount(
                        csEx, 6000, 0, 0, 0, 0, 0, 0) == 4000 &&
                        rottr::host_SetCriticalSectionSpinCount(
                                csEx, 0, 0, 0, 0, 0, 0, 0) == 6000,
                "SetCriticalSectionSpinCount must update the value and return its previous value") ||
        !expect(rottr::host_EnterCriticalSection(csEx, 0, 0, 0, 0, 0, 0, 0) == 1 &&
                        rottr::host_EnterCriticalSection(
                                csEx, 0, 0, 0, 0, 0, 0, 0) == 1 &&
                        rottr::host_LeaveCriticalSection(
                                csEx, 0, 0, 0, 0, 0, 0, 0) == 1 &&
                        rottr::host_LeaveCriticalSection(
                                csEx, 0, 0, 0, 0, 0, 0, 0) == 1,
                "InitializeCriticalSectionEx must create a usable recursive critical section") ||
        !expect(rottr::host_DeleteCriticalSection(
                        csEx, 0, 0, 0, 0, 0, 0, 0) == 1,
                "InitializeCriticalSectionEx critical section must be deletable") ||
        !expect(rottr::host_InitializeCriticalSectionEx(
                        csEx, 0, 0x2, 0, 0, 0, 0, 0) == 0,
                "InitializeCriticalSectionEx must reject unsupported flags"))
        return 1;

    // R1.2: Windows code reuses stack addresses for critical sections without
    // always calling DeleteCriticalSection first. Reinitialization replaces
    // the old idle host entry instead of returning ERROR_INVALID_PARAMETER.
    constexpr uint64_t csReused = 0x2100;
    if (!expect(rottr::host_InitializeCriticalSectionEx(
                        csReused, 17, 0, 0, 0, 0, 0, 0) == 1,
                "first InitializeCriticalSectionEx at reused storage") ||
        !expect(rottr::host_InitializeCriticalSectionAndSpinCount(
                        csReused, 23, 0, 0, 0, 0, 0, 0) == 1,
                "InitializeCriticalSectionAndSpinCount must replace an idle entry") ||
        !expect(rottr::host_SetCriticalSectionSpinCount(
                        csReused, 0, 0, 0, 0, 0, 0, 0) == 23,
                "reinitialized critical section must retain its new spin count") ||
        !expect(rottr::host_InitializeCriticalSection(
                        csReused, 0, 0, 0, 0, 0, 0, 0) == 1,
                "InitializeCriticalSection must also replace an idle entry") ||
        !expect(rottr::host_SetCriticalSectionSpinCount(
                        csReused, 0, 0, 0, 0, 0, 0, 0) == 0,
                "plain reinitialization must reset the spin count") ||
        !expect(rottr::host_EnterCriticalSection(
                        csReused, 0, 0, 0, 0, 0, 0, 0) == 1 &&
                        rottr::host_LeaveCriticalSection(
                                csReused, 0, 0, 0, 0, 0, 0, 0) == 1 &&
                        rottr::host_DeleteCriticalSection(
                                csReused, 0, 0, 0, 0, 0, 0, 0) == 1,
                "reinitialized critical section must remain usable and deletable"))
        return 1;

    // ---- Slim reader/writer lock: shared/exclusive semantics and stress ----
    if (!expect(rottr::host_InitializeSRWLock(
                        g_srwLock, 0, 0, 0, 0, 0, 0, 0) != 0,
                "InitializeSRWLock must succeed") ||
        !expect(rottr::host_AcquireSRWLockShared(
                        g_srwLock, 0, 0, 0, 0, 0, 0, 0) != 0 &&
                        rottr::host_TryAcquireSRWLockShared(
                                g_srwLock, 0, 0, 0, 0, 0, 0, 0) != 0,
                "SRW locks must allow shared acquisition") ||
        !expect(rottr::host_TryAcquireSRWLockExclusive(
                        g_srwLock, 0, 0, 0, 0, 0, 0, 0) == 0,
                "SRW exclusive try must fail while a shared lock is held") ||
        !expect(rottr::host_ReleaseSRWLockShared(
                        g_srwLock, 0, 0, 0, 0, 0, 0, 0) != 0 &&
                        rottr::host_ReleaseSRWLockShared(
                                g_srwLock, 0, 0, 0, 0, 0, 0, 0) != 0,
                "SRW shared acquisitions must each be released"))
        return 1;

    if (!expect(rottr::host_AcquireSRWLockExclusive(
                        g_srwLock, 0, 0, 0, 0, 0, 0, 0) != 0,
                "SRW exclusive acquisition must succeed"))
        return 1;
    SrwTryResults tryResults;
    pthread_t srwTryThread;
    if (pthread_create(&srwTryThread, nullptr, trySrwWhileExclusive,
                       &tryResults) != 0)
        return 1;
    pthread_join(srwTryThread, nullptr);
    if (!expect(tryResults.exclusive == 0 && tryResults.shared == 0 &&
                        tryResults.invalidRelease == 0,
                "SRW try acquisitions and non-owner release must fail while another thread owns exclusive access") ||
        !expect(rottr::host_ReleaseSRWLockExclusive(
                        g_srwLock, 0, 0, 0, 0, 0, 0, 0) != 0,
                "SRW exclusive owner must release its lock"))
        return 1;

    // ---- Critical section: basic init/enter/leave/delete ----
    uint64_t cs_basic = 0x2000;
    if (!expect(rottr::host_InitializeCriticalSection(cs_basic, 0, 0, 0,
                                                      0, 0, 0, 0) != 0,
                "InitializeCriticalSection must succeed"))
        return 1;
    if (!expect(rottr::host_EnterCriticalSection(cs_basic, 0, 0, 0, 0, 0, 0, 0) != 0,
                "EnterCriticalSection must succeed"))
        return 1;
    if (!expect(rottr::host_LeaveCriticalSection(cs_basic, 0, 0, 0, 0, 0, 0, 0) != 0,
                "LeaveCriticalSection must succeed"))
        return 1;
    if (!expect(rottr::host_DeleteCriticalSection(cs_basic, 0, 0, 0,
                                                  0, 0, 0, 0) != 0,
                "DeleteCriticalSection must succeed"))
        return 1;

    constexpr uint64_t spinSection = 0x2008;
    if (!expect(rottr::host_InitializeCriticalSectionAndSpinCount(
                        spinSection, 4000, 0, 0, 0, 0, 0, 0) != 0 &&
                        rottr::host_TryEnterCriticalSection(
                                spinSection, 0, 0, 0, 0, 0, 0, 0) != 0 &&
                        rottr::host_TryEnterCriticalSection(
                                spinSection, 0, 0, 0, 0, 0, 0, 0) != 0,
                "spin-count initialization and recursive try-enter must work") ||
        !expect(rottr::host_LeaveCriticalSection(
                        spinSection, 0, 0, 0, 0, 0, 0, 0) != 0 &&
                        rottr::host_LeaveCriticalSection(
                                spinSection, 0, 0, 0, 0, 0, 0, 0) != 0,
                "try-enter recursion must be released"))
        return 1;
    rottr::host_DeleteCriticalSection(spinSection, 0, 0, 0, 0, 0, 0, 0);

    // ---- Stress test: initialize a fresh critical section ----
    if (!expect(rottr::host_InitializeCriticalSection(g_cs, 0, 0, 0,
                                                      0, 0, 0, 0) != 0,
                "InitializeCriticalSection for stress test must succeed"))
        return 1;

    // ---- Condition variables: timeout, critical sections, and SRW modes ----
    constexpr uint64_t kConditionOne = 0x4000;
    constexpr uint64_t kConditionAll = 0x4008;
    constexpr uint64_t kConditionSrwExclusive = 0x4010;
    constexpr uint64_t kConditionSrwShared = 0x4018;
    if (!expect(rottr::host_InitializeConditionVariable(
                        kConditionOne, 0, 0, 0, 0, 0, 0, 0) != 0 &&
                        rottr::host_InitializeConditionVariable(
                                kConditionAll, 0, 0, 0, 0, 0, 0, 0) != 0 &&
                        rottr::host_InitializeConditionVariable(
                                kConditionSrwExclusive, 0, 0, 0, 0, 0,
                                0, 0) != 0 &&
                        rottr::host_InitializeConditionVariable(
                                kConditionSrwShared, 0, 0, 0, 0, 0,
                                0, 0) != 0,
                "InitializeConditionVariable must succeed"))
        return 1;

    rottr::host_EnterCriticalSection(g_cs, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_EnterCriticalSection(g_cs, 0, 0, 0, 0, 0, 0, 0);
    const uint64_t timedWait = rottr::host_SleepConditionVariableCS(
            kConditionOne, g_cs, 1, 0, 0, 0, 0, 0);
    const uint64_t timeoutError =
            rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    const uint64_t firstLeave =
            rottr::host_LeaveCriticalSection(g_cs, 0, 0, 0, 0, 0, 0, 0);
    const uint64_t secondLeave =
            rottr::host_LeaveCriticalSection(g_cs, 0, 0, 0, 0, 0, 0, 0);
    if (!expect(timedWait == 0 && timeoutError == 1460 &&
                        firstLeave != 0 && secondLeave != 0,
                "timed condition wait must report timeout and restore recursive CS ownership") ||
        !expect(runConditionWaitCase(kConditionOne, g_cs, false, false, 1,
                                     false),
                "WakeConditionVariable must resume one CS waiter") ||
        !expect(runConditionWaitCase(kConditionAll, g_cs, false, false, 2,
                                     true),
                "WakeAllConditionVariable must resume all CS waiters") ||
        !expect(runConditionWaitCase(kConditionSrwExclusive, g_srwLock, true,
                                     false, 1, false),
                "condition waits must release and reacquire an exclusive SRW lock") ||
        !expect(runConditionWaitCase(kConditionSrwShared, g_srwLock, true,
                                     true, 2, true),
                "condition waits must release and reacquire shared SRW locks"))
        return 1;

    constexpr uint64_t kWaitObject0 = 0;
    constexpr uint64_t kWaitTimeout = 0x102;
    constexpr uint64_t kWaitFailed = 0xffffffffULL;

    // ---- Auto-reset event: timeout, signal, and one successful wait ----
    const uint64_t event = rottr::host_CreateEventA(0, 0, 0, 0, 0, 0, 0, 0);
    if (!expect(event != 0, "CreateEventA must succeed") ||
        !expect(rottr::host_WaitForSingleObject(event, 0, 0, 0, 0, 0, 0, 0) ==
                        kWaitTimeout,
                "unsignaled event must time out"))
        return 1;
    DelayedEventSignal delayedSignal{event};
    pthread_t signalThread;
    if (pthread_create(&signalThread, nullptr, signalEventLater,
                       &delayedSignal) != 0 ||
        !expect(rottr::host_WaitForSingleObject(event, 1000, 0, 0, 0, 0, 0, 0) ==
                        kWaitObject0,
                "finite event wait must wake after SetEvent"))
        return 1;
    pthread_join(signalThread, nullptr);
    if (!expect(rottr::host_WaitForSingleObject(event, 0, 0, 0, 0, 0, 0, 0) ==
                        kWaitTimeout,
                "auto-reset event must reset after a successful wait"))
        return 1;
    DelayedEventSignal infiniteSignal{event};
    if (pthread_create(&signalThread, nullptr, signalEventLater,
                       &infiniteSignal) != 0 ||
        !expect(rottr::host_WaitForSingleObject(event, 0xffffffffULL, 0, 0, 0,
                                                0, 0, 0) == kWaitObject0,
                "infinite event wait must wake after SetEvent"))
        return 1;
    pthread_join(signalThread, nullptr);

    // ---- Manual-reset event remains signaled until closed ----
    const uint64_t manualEvent =
            rottr::host_CreateEventA(0, 1, 0, 0, 0, 0, 0, 0);
    if (!expect(manualEvent != 0, "manual-reset event creation must succeed") ||
        !expect(rottr::host_SetEvent(manualEvent, 0, 0, 0, 0, 0, 0, 0) != 0,
                "SetEvent must succeed") ||
        !expect(rottr::host_WaitForSingleObject(manualEvent, 0, 0, 0, 0, 0, 0,
                                                0) == kWaitObject0 &&
                        rottr::host_WaitForSingleObject(manualEvent, 0, 0, 0, 0,
                                                        0, 0, 0) == kWaitObject0,
                "manual-reset event must remain signaled"))
        return 1;

    const uint64_t wideEvent =
            rottr::host_CreateEventW(0, 1, 1, 0, 0, 0, 0, 0);
    if (!expect(wideEvent != 0 &&
                        rottr::host_WaitForSingleObjectEx(
                                wideEvent, 0, 0, 0, 0, 0, 0, 0) ==
                                kWaitObject0,
                "CreateEventW and non-alertable WaitForSingleObjectEx must work") ||
        !expect(rottr::host_ResetEvent(wideEvent, 0, 0, 0, 0, 0, 0, 0) != 0 &&
                        rottr::host_WaitForSingleObject(
                                wideEvent, 0, 0, 0, 0, 0, 0, 0) ==
                                kWaitTimeout,
                "ResetEvent must clear a manual-reset event") ||
        !expect(rottr::host_WaitForSingleObjectEx(
                                wideEvent, 0, 1, 0, 0, 0, 0, 0) ==
                                kWaitTimeout,
                "alertable wait with no queued APC must time out"))
        return 1;

    const uint64_t eventEx =
            rottr::host_CreateEventExW(0, 0, 0x3, 0, 0, 0, 0, 0);
    if (!expect(eventEx != 0 &&
                        rottr::host_WaitForSingleObject(
                                eventEx, 0, 0, 0, 0, 0, 0, 0) ==
                                kWaitObject0,
                "CreateEventExW must map manual-reset and initially-signaled flags"))
        return 1;

    // ---- Mutex: ownership, recursion, and owner-only release ----
    const uint64_t mutex = rottr::host_CreateMutexA(0, 0, 0, 0, 0, 0, 0, 0);
    if (!expect(mutex != 0, "CreateMutexA must succeed") ||
        !expect(rottr::host_ReleaseMutex(mutex, 0, 0, 0, 0, 0, 0, 0) == 0,
                "ReleaseMutex must fail when the caller does not own it") ||
        !expect(rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 288,
                "unowned ReleaseMutex must set ERROR_NOT_OWNER") ||
        !expect(rottr::host_WaitForSingleObject(mutex, 0, 0, 0, 0, 0, 0, 0) ==
                        kWaitObject0,
                "unowned mutex must be acquirable") ||
        !expect(rottr::host_WaitForSingleObject(mutex, 0, 0, 0, 0, 0, 0, 0) ==
                        kWaitObject0,
                "mutex must be recursive for its owner") ||
        !expect(rottr::host_ReleaseMutex(mutex, 0, 0, 0, 0, 0, 0, 0) != 0 &&
                        rottr::host_ReleaseMutex(mutex, 0, 0, 0, 0, 0, 0, 0) !=
                                0,
                "owner must release each recursive acquisition"))
        return 1;

    const uint64_t initiallyOwnedMutex =
            rottr::host_CreateMutexA(0, 1, 0, 0, 0, 0, 0, 0);
    if (!expect(initiallyOwnedMutex != 0,
                "initially-owned mutex creation must succeed") ||
        !expect(rottr::host_ReleaseMutex(initiallyOwnedMutex, 0, 0, 0, 0, 0, 0,
                                         0) != 0,
                "initial owner must be able to release mutex"))
        return 1;

    if (!expect(rottr::host_WaitForSingleObject(mutex, 0, 0, 0, 0, 0, 0, 0) ==
                        kWaitObject0,
                "mutex must be acquirable before cross-thread ownership test"))
        return 1;
    MutexReleaseAttempt releaseAttempt{mutex};
    pthread_t releaseThread;
    if (pthread_create(&releaseThread, nullptr, releaseMutexFromOtherThread,
                       &releaseAttempt) != 0)
        return 1;
    pthread_join(releaseThread, nullptr);
    if (!expect(releaseAttempt.result == 0,
                "a non-owner thread must not release a mutex") ||
        !expect(rottr::host_ReleaseMutex(mutex, 0, 0, 0, 0, 0, 0, 0) != 0,
                "mutex owner must retain the ability to release it"))
        return 1;

    // ---- Semaphore: waits, counts, maximum, and finite timeout ----
    const uint64_t sem = rottr::host_CreateSemaphoreA(0, 0, 2, 0, 0, 0, 0, 0);
    if (!expect(sem != 0, "CreateSemaphoreA must succeed") ||
        !expect(rottr::host_CreateSemaphoreA(0, 3, 2, 0, 0, 0, 0, 0) == 0,
                "semaphore creation must reject initial count above maximum") ||
        !expect(rottr::host_WaitForSingleObject(sem, 0, 0, 0, 0, 0, 0, 0) ==
                        kWaitTimeout,
                "empty semaphore must time out"))
        return 1;
    if (!expect(rottr::host_WaitForSingleObject(sem, 20, 0, 0, 0, 0, 0, 0) ==
                        kWaitTimeout,
                "finite wait on an empty semaphore must time out"))
        return 1;
    uint32_t previousCount = 99;
    if (!expect(rottr::host_ReleaseSemaphore(
                        sem, 2, reinterpret_cast<uint64_t>(&previousCount),
                        0, 0, 0, 0, 0) != 0 &&
                        previousCount == 0,
                "ReleaseSemaphore must report the prior count") ||
        !expect(rottr::host_ReleaseSemaphore(sem, 1, 0, 0, 0, 0, 0, 0) == 0,
                "ReleaseSemaphore must reject a release above current capacity") ||
        !expect(rottr::host_WaitForSingleObject(sem, 0, 0, 0, 0, 0, 0, 0) ==
                        kWaitObject0 &&
                        rottr::host_WaitForSingleObject(sem, 0, 0, 0, 0, 0, 0,
                                                        0) == kWaitObject0,
                "semaphore count must permit the matching number of waits") ||
        !expect(rottr::host_WaitForSingleObject(sem, 0, 0, 0, 0, 0, 0, 0) ==
                        kWaitTimeout,
                "semaphore must be empty after consuming its count") ||
        !expect(rottr::host_ReleaseSemaphore(sem, 3, 0, 0, 0, 0, 0, 0) == 0,
                "ReleaseSemaphore must reject a count above its maximum"))
        return 1;
    DelayedSemaphoreRelease delayedRelease{sem};
    pthread_t semaphoreThread;
    if (pthread_create(&semaphoreThread, nullptr, releaseSemaphoreLater,
                       &delayedRelease) != 0 ||
        !expect(rottr::host_WaitForSingleObject(sem, 1000, 0, 0, 0, 0, 0, 0) ==
                        kWaitObject0,
                "finite semaphore wait must wake after a release"))
        return 1;
    pthread_join(semaphoreThread, nullptr);

    // ---- Stress test: multiple threads increment counter via critical section ----
    g_counter = 0;
    const int kThreads = 8;
    const int kIters = 50000;
    std::vector<pthread_t> threads(kThreads);
    for (int i = 0; i < kThreads; ++i) {
        if (pthread_create(&threads[i], nullptr, worker,
                           reinterpret_cast<void*>(kIters)) != 0) {
            std::fprintf(stderr, "FAIL: pthread_create\n");
            return 1;
        }
    }
    for (int i = 0; i < kThreads; ++i) {
        pthread_join(threads[i], nullptr);
    }
    uint64_t expected = static_cast<uint64_t>(kThreads) * kIters;
    if (!expect(g_counter == expected,
                "stress test counter must match expected value")) {
        std::fprintf(stderr, "  got %llu expected %llu\n",
                     (unsigned long long)g_counter,
                     (unsigned long long)expected);
        return 1;
    }

    std::vector<pthread_t> srwThreads(kThreads);
    for (int i = 0; i < kThreads; ++i) {
        if (pthread_create(&srwThreads[i], nullptr, srwWorker,
                           reinterpret_cast<void*>(kIters)) != 0)
            return 1;
    }
    for (int i = 0; i < kThreads; ++i) pthread_join(srwThreads[i], nullptr);
    if (!expect(g_srwCounter == expected,
                "SRW exclusive stress counter must match expected value"))
        return 1;

    // ---- S18: named objects, waitable timers, InitOnce, SignalObjectAndWait ----
    constexpr uint64_t kAlreadyExists = 183;
    constexpr uint64_t kFileNotFound = 2;
    constexpr uint64_t kInvalidParameter = 87;
    const auto widePtr = [](const char16_t* text) {
        return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(text));
    };

    // A named mutex created twice must be one object with new handles.
    const char16_t namedMutexName[] = u"Local\\ROTTR_S18_NamedMutex";
    const uint64_t namedMutex1 =
            rottr::host_CreateMutexW(0, 0, widePtr(namedMutexName), 0, 0, 0, 0,
                                     0);
    const uint64_t namedMutex2 =
            rottr::host_CreateMutexW(0, 0, widePtr(namedMutexName), 0, 0, 0, 0,
                                     0);
    if (!expect(namedMutex1 != 0 && namedMutex2 != 0 &&
                        namedMutex1 != namedMutex2,
                "CreateMutexW must return distinct handles for one name") ||
        !expect(rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kAlreadyExists,
                "second CreateMutexW must report ERROR_ALREADY_EXISTS"))
        return 1;
    const char16_t namedMutexLower[] = u"local\\rottr_s18_namedmutex";
    const uint64_t namedMutexCase =
            rottr::host_CreateMutexW(0, 0, widePtr(namedMutexLower), 0, 0, 0, 0,
                                     0);
    if (!expect(namedMutexCase != 0 &&
                        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                                kAlreadyExists,
                "object names must match case-insensitively"))
        return 1;
    const uint64_t openedMutex =
            rottr::host_OpenMutexW(0, 0, widePtr(namedMutexName), 0, 0, 0, 0,
                                   0);
    const char16_t missingMutexName[] = u"ROTTR_S18_NoSuchMutex";
    const uint64_t missingMutex =
            rottr::host_OpenMutexW(0, 0, widePtr(missingMutexName), 0, 0, 0, 0,
                                   0);
    if (!expect(openedMutex != 0, "OpenMutexW must open an existing name") ||
        !expect(missingMutex == 0 &&
                        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                                kFileNotFound,
                "OpenMutexW must fail with ERROR_FILE_NOT_FOUND for an unknown name"))
        return 1;

    // Ownership is shared between handles to the same named mutex.
    if (!expect(rottr::host_WaitForSingleObject(namedMutex1, 0, 0, 0, 0, 0, 0,
                                                0) == 0,
                "named mutex must be acquirable"))
        return 1;
    NamedWaitAttempt namedWait{openedMutex, 40};
    pthread_t namedThread;
    if (pthread_create(&namedThread, nullptr, waitOnNamedHandle, &namedWait) !=
        0)
        return 1;
    pthread_join(namedThread, nullptr);
    if (!expect(namedWait.result == kWaitTimeout,
                "a named mutex handle must observe the owner from another handle"))
        return 1;
    rottr::host_ReleaseMutex(namedMutex1, 0, 0, 0, 0, 0, 0, 0);
    namedWait = NamedWaitAttempt{openedMutex, 0};
    if (!expect(rottr::host_WaitForSingleObject(openedMutex, 0, 0, 0, 0, 0, 0,
                                                0) == 0,
                "released named mutex must become available to the other handle"))
        return 1;
    rottr::host_ReleaseMutex(openedMutex, 0, 0, 0, 0, 0, 0, 0);

    // CreateMutexExW takes ownership only when CREATE_MUTEX_INITIAL_OWNER is
    // set in flags.
    const char16_t exMutexName[] = u"ROTTR_S18_ExMutex";
    const uint64_t exMutex = rottr::host_CreateMutexExW(
            0, widePtr(exMutexName), 0x1, 0x1F0001, 0, 0, 0, 0);
    const uint64_t exMutexOther = rottr::host_CreateMutexW(
            0, 0, widePtr(exMutexName), 0, 0, 0, 0, 0);
    if (!expect(exMutex != 0 && exMutexOther != 0,
                "CreateMutexExW must create a usable named mutex"))
        return 1;
    NamedWaitAttempt exWait{exMutexOther, 40};
    pthread_t exThread;
    if (pthread_create(&exThread, nullptr, waitOnNamedHandle, &exWait) != 0)
        return 1;
    pthread_join(exThread, nullptr);
    if (!expect(exWait.result == kWaitTimeout,
                "CREATE_MUTEX_INITIAL_OWNER must make the caller the owner"))
        return 1;
    rottr::host_ReleaseMutex(exMutex, 0, 0, 0, 0, 0, 0, 0);
    exWait = NamedWaitAttempt{exMutexOther, 0};
    if (pthread_create(&exThread, nullptr, waitOnNamedHandle, &exWait) != 0)
        return 1;
    pthread_join(exThread, nullptr);
    if (!expect(exWait.result == 0,
                "the released Ex mutex must become available"))
        return 1;
    rottr::host_ReleaseMutex(exMutexOther, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_CloseHandle(exMutex, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_CloseHandle(exMutexOther, 0, 0, 0, 0, 0, 0, 0);

    // Named semaphore: one count, shared across handles.
    const char16_t namedSemaphoreName[] = u"ROTTR_S18_NamedSemaphore";
    const uint64_t namedSemaphore1 = rottr::host_CreateSemaphoreW(
            0, 1, 4, widePtr(namedSemaphoreName), 0, 0, 0, 0);
    const uint64_t namedSemaphore2 = rottr::host_CreateSemaphoreW(
            0, 1, 4, widePtr(namedSemaphoreName), 0, 0, 0, 0);
    if (!expect(namedSemaphore1 != 0 && namedSemaphore2 != 0 &&
                        namedSemaphore1 != namedSemaphore2,
                "CreateSemaphoreW must return distinct handles for one name") ||
        !expect(rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kAlreadyExists,
                "second CreateSemaphoreW must report ERROR_ALREADY_EXISTS") ||
        !expect(rottr::host_CreateSemaphoreExW(0, 1, 4, 0, 1, 0, 0, 0) == 0 &&
                        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                                kInvalidParameter,
                "CreateSemaphoreExW must reject reserved flags") ||
        !expect(rottr::host_WaitForSingleObject(namedSemaphore1, 0, 0, 0, 0, 0,
                                                0, 0) == 0,
                "named semaphore count must be acquirable") ||
        !expect(rottr::host_WaitForSingleObject(namedSemaphore2, 20, 0, 0, 0, 0,
                                                0, 0) == kWaitTimeout,
                "the count consumed through one handle must be gone for the other") ||
        !expect(rottr::host_ReleaseSemaphore(namedSemaphore2, 1, 0, 0, 0, 0, 0,
                                             0) != 0,
                "releasing through the second handle must succeed") ||
        !expect(rottr::host_WaitForSingleObject(namedSemaphore1, 0, 0, 0, 0, 0,
                                                0, 0) == 0,
                "the released count must be visible through the first handle"))
        return 1;

    // Waitable timer: an unset timer must honour a finite wait timeout.
    const uint64_t timer =
            rottr::host_CreateWaitableTimerW(0, 0, 0, 0, 0, 0, 0, 0);
    if (!expect(timer != 0, "CreateWaitableTimerW must succeed"))
        return 1;
    if (!expect(rottr::host_WaitForSingleObject(timer, 30, 0, 0, 0, 0, 0, 0) ==
                        kWaitTimeout,
                "an unsignaled waitable timer must time out, not block"))
        return 1;
    const auto timerStart = std::chrono::steady_clock::now();
    if (!expect(rottr::host_SetWaitableTimer(timer, -30000, 0, 0, 0, 0, 0,
                                             0) != 0,
                "SetWaitableTimer must accept a relative due time") ||
        !expect(rottr::host_WaitForSingleObject(timer, 1000, 0, 0, 0, 0, 0,
                                                0) == 0,
                "a fired waitable timer must signal its waiter"))
        return 1;
    const auto timerElapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                      std::chrono::steady_clock::now() - timerStart)
                                      .count();
    if (!expect(timerElapsed >= 2 && timerElapsed < 500,
                "the timer must fire after about its 3 ms due time"))
        return 1;
    if (!expect(rottr::host_WaitForSingleObject(timer, 0, 0, 0, 0, 0, 0, 0) ==
                        kWaitTimeout,
                "an auto-reset timer must clear after one wait"))
        return 1;

    // Manual reset is flag bit 0 of CreateWaitableTimerExW.
    const uint64_t manualTimer = rottr::host_CreateWaitableTimerExW(
            0, 0, 0x1, 0x1F0003, 0, 0, 0, 0);
    if (!expect(manualTimer != 0, "CreateWaitableTimerExW must succeed") ||
        !expect(rottr::host_SetWaitableTimer(manualTimer, -10000, 0, 0, 0, 0, 0,
                                             0) != 0,
                "SetWaitableTimer must set the manual-reset timer") ||
        !expect(rottr::host_WaitForSingleObject(manualTimer, 1000, 0, 0, 0, 0,
                                                0, 0) == 0,
                "manual-reset timer must signal") ||
        !expect(rottr::host_WaitForSingleObject(manualTimer, 0, 0, 0, 0, 0, 0,
                                                0) == 0,
                "CREATE_WAITABLE_TIMER_MANUAL_RESET must keep the timer signaled"))
        return 1;

    // Named timer: one object, several handles, and CancelWaitableTimer resets.
    const char16_t namedTimerName[] = u"ROTTR_S18_NamedTimer";
    const uint64_t namedTimer1 = rottr::host_CreateWaitableTimerW(
            0, 1, widePtr(namedTimerName), 0, 0, 0, 0, 0);
    const uint64_t namedTimer2 = rottr::host_CreateWaitableTimerW(
            0, 0, widePtr(namedTimerName), 0, 0, 0, 0, 0);
    const char16_t missingTimerName[] = u"ROTTR_S18_NoSuchTimer";
    if (!expect(namedTimer1 != 0 && namedTimer2 != 0 &&
                        namedTimer1 != namedTimer2,
                "CreateWaitableTimerW must return distinct handles for one name") ||
        !expect(rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kAlreadyExists,
                "second CreateWaitableTimerW must report ERROR_ALREADY_EXISTS") ||
        !expect(rottr::host_OpenWaitableTimerW(
                        0, 0, widePtr(missingTimerName), 0, 0, 0, 0, 0) == 0 &&
                        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                                kFileNotFound,
                "OpenWaitableTimerW must fail for an unknown name") ||
        !expect(rottr::host_SetWaitableTimer(namedTimer1, -10000, 0, 0, 0, 0, 0,
                                             0) != 0,
                "the named timer must be settable") ||
        !expect(rottr::host_WaitForSingleObject(namedTimer2, 1000, 0, 0, 0, 0,
                                                0, 0) == 0,
                "the other handle of a named timer must see the same signal") ||
        !expect(rottr::host_CancelWaitableTimer(namedTimer1, 0, 0, 0, 0, 0, 0,
                                                0) != 0,
                "CancelWaitableTimer must succeed") ||
        !expect(rottr::host_WaitForSingleObject(namedTimer2, 20, 0, 0, 0, 0, 0,
                                                0) == kWaitTimeout,
                "CancelWaitableTimer must clear the signal for every handle"))
        return 1;

    // Closing the last timer handle must invalidate it (no leaked entry).
    if (!expect(rottr::host_CloseHandle(timer, 0, 0, 0, 0, 0, 0, 0) != 0,
                "closing a waitable timer must succeed") ||
        !expect(rottr::host_WaitForSingleObject(timer, 0, 0, 0, 0, 0, 0, 0) ==
                        kWaitFailed,
                "a closed waitable timer handle must be invalid"))
        return 1;

    // InitOnceBeginInitialize/Complete: one initializer, shared context.
    uint64_t initOnce = 0;
    uint32_t initOncePending = 99;
    uint64_t initOnceContext = 0;
    if (!expect(rottr::host_InitOnceBeginInitialize(
                        reinterpret_cast<uint64_t>(&initOnce), 0,
                        reinterpret_cast<uint64_t>(&initOncePending),
                        reinterpret_cast<uint64_t>(&initOnceContext), 0, 0, 0,
                        0) == 1 &&
                        initOncePending == 1,
                "the first InitOnceBeginInitialize must elect the initializer") ||
        !expect(rottr::host_InitOnceComplete(
                        reinterpret_cast<uint64_t>(&initOnce), 0, 0xABCD, 0, 0,
                        0, 0, 0) == 1,
                "InitOnceComplete must succeed for the elected initializer"))
        return 1;
    initOncePending = 99;
    initOnceContext = 0;
    if (!expect(rottr::host_InitOnceBeginInitialize(
                        reinterpret_cast<uint64_t>(&initOnce), 0,
                        reinterpret_cast<uint64_t>(&initOncePending),
                        reinterpret_cast<uint64_t>(&initOnceContext), 0, 0, 0,
                        0) == 1 &&
                        initOncePending == 0 && initOnceContext == 0xABCD,
                "later callers must get fPending = FALSE and the stored context") ||
        !expect(rottr::host_InitOnceComplete(
                        reinterpret_cast<uint64_t>(&initOnce), 0, 0x1, 0, 0, 0,
                        0, 0) == 0 &&
                        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                                kInvalidParameter,
                "InitOnceComplete must reject a second completion") ||
        !expect(rottr::host_InitOnceBeginInitialize(
                        reinterpret_cast<uint64_t>(&initOnce), 0x2, 0,
                        reinterpret_cast<uint64_t>(&initOnceContext), 0, 0, 0,
                        0) == 1 &&
                        initOnceContext == 0xABCD,
                "INIT_ONCE_CHECK_ONLY must report the stored context"))
        return 1;
    uint64_t freshInitOnce = 0;
    if (!expect(rottr::host_InitOnceBeginInitialize(
                        reinterpret_cast<uint64_t>(&freshInitOnce), 0x2, 0, 0,
                        0, 0, 0, 0) == 0 &&
                        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                                kInvalidParameter,
                "INIT_ONCE_CHECK_ONLY must fail before initialization"))
        return 1;

    // Concurrent InitOnce callers: exactly one initializes, the other waits.
    {
        uint64_t sharedInitOnce = 0;
        std::atomic<int> initializers{0};
        std::atomic<int> contextSeen{0};
        const auto initWorker = [&]() {
            uint32_t pending = 0;
            uint64_t context = 0;
            if (!rottr::host_InitOnceBeginInitialize(
                        reinterpret_cast<uint64_t>(&sharedInitOnce), 0,
                        reinterpret_cast<uint64_t>(&pending),
                        reinterpret_cast<uint64_t>(&context), 0, 0, 0, 0))
                return;
            if (pending != 0) {
                ++initializers;
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                rottr::host_InitOnceComplete(
                        reinterpret_cast<uint64_t>(&sharedInitOnce), 0, 0x4321,
                        0, 0, 0, 0, 0);
                return;
            }
            if (context == 0x4321) ++contextSeen;
        };
        std::thread first(initWorker);
        std::thread second(initWorker);
        first.join();
        second.join();
        if (!expect(initializers == 1,
                    "exactly one InitOnce caller may run the initializer") ||
            !expect(contextSeen == 1,
                    "the waiting InitOnce caller must observe the completed context"))
            return 1;
    }

    // SignalObjectAndWait: releases the owned mutex, signals the event, waits.
    const uint64_t signalEvent =
            rottr::host_CreateEventA(0, 1, 0, 0, 0, 0, 0, 0);
    const uint64_t signalMutex =
            rottr::host_CreateMutexA(0, 1, 0, 0, 0, 0, 0, 0);
    if (!expect(signalEvent != 0 && signalMutex != 0,
                "SignalObjectAndWait setup must succeed") ||
        !expect(rottr::host_SignalObjectAndWait(signalMutex, signalEvent, 40,
                                                0, 0, 0, 0, 0) ==
                        kWaitTimeout,
                "SignalObjectAndWait must wait on the second object") ||
        !expect(rottr::host_SetEvent(signalEvent, 0, 0, 0, 0, 0, 0, 0) != 0,
                "the signal object must be signallable") ||
        !expect(rottr::host_SetEvent(signalEvent, 0, 0, 0, 0, 0, 0, 0) != 0,
                "setting a manual-reset event again must succeed"))
        return 1;
    // The mutex was released by the call above, so this acquires it at once.
    if (!expect(rottr::host_WaitForSingleObject(signalMutex, 0, 0, 0, 0, 0, 0,
                                                0) == 0,
                "SignalObjectAndWait must release the mutex it signals"))
        return 1;
    if (!expect(rottr::host_SignalObjectAndWait(signalMutex, signalEvent, 0, 0,
                                                0, 0, 0, 0) == 0,
                "SignalObjectAndWait must return the wait result"))
        return 1;
    rottr::host_ReleaseMutex(signalMutex, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_CloseHandle(signalEvent, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_CloseHandle(signalMutex, 0, 0, 0, 0, 0, 0, 0);

    if (!expect(rottr::host_SwitchToThread(0, 0, 0, 0, 0, 0, 0, 0) != 0,
                "SwitchToThread must yield and report success"))
        return 1;

    rottr::host_CloseHandle(namedMutex1, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_CloseHandle(namedMutex2, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_CloseHandle(namedMutexCase, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_CloseHandle(openedMutex, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_CloseHandle(namedSemaphore1, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_CloseHandle(namedSemaphore2, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_CloseHandle(manualTimer, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_CloseHandle(namedTimer1, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_CloseHandle(namedTimer2, 0, 0, 0, 0, 0, 0, 0);

    // ---- ReleaseMutex / ReleaseSemaphore (reported missing by the device) ----
    // These implementations existed but were never registered, so the guest
    // import resolver reported them missing during image mapping.
    {
        rottr::registerHostModules();
        if (!expect(rottr::resolveHostExport("kernel32.dll", "ReleaseMutex", 0,
                                             false) != 0 &&
                            rottr::resolveHostExport(
                                    "kernel32.dll", "ReleaseSemaphore", 0,
                                    false) != 0,
                    "ReleaseMutex and ReleaseSemaphore must resolve from kernel32.dll"))
            return 1;

        const uint64_t countSem = rottr::host_CreateSemaphoreW(
                0, 1, 4, 0, 0, 0, 0, 0);
        uint32_t previous = 0xdeadbeefU;
        if (!expect(countSem != 0, "CreateSemaphoreW must return a handle") ||
            !expect(rottr::host_ReleaseSemaphore(
                            countSem, 2,
                            reinterpret_cast<uint64_t>(&previous), 0, 0, 0, 0,
                            0) == 1,
                    "ReleaseSemaphore must succeed below the maximum count") ||
            !expect(previous == 1,
                    "ReleaseSemaphore must report the previous count"))
            return 1;
        for (int i = 0; i < 3; ++i) {
            if (!expect(rottr::host_WaitForSingleObject(
                                countSem, 0, 0, 0, 0, 0, 0, 0) == kWaitObject0,
                        "each released count must be waitable"))
                return 1;
        }
        if (!expect(rottr::host_WaitForSingleObject(countSem, 0, 0, 0, 0, 0, 0,
                                                    0) == kWaitTimeout,
                    "a drained semaphore must time out") ||
            !expect(rottr::host_ReleaseSemaphore(
                            countSem, 5, 0, 0, 0, 0, 0, 0) == 0,
                    "ReleaseSemaphore must refuse to exceed the maximum count") ||
            !expect(rottr::host_ReleaseSemaphore(
                            countSem, 0xffff, 0, 0, 0, 0, 0, 0) == 0,
                    "ReleaseSemaphore must refuse an over-maximum release"))
            return 1;
        rottr::host_CloseHandle(countSem, 0, 0, 0, 0, 0, 0, 0);

        const uint64_t ownedMutex = rottr::host_CreateMutexW(0, 1, 0, 0, 0, 0, 0,
                                                             0);
        if (!expect(ownedMutex != 0,
                    "CreateMutexW must return an initially-owned handle") ||
            !expect(rottr::host_ReleaseMutex(ownedMutex, 0, 0, 0, 0, 0, 0, 0) ==
                            1,
                    "ReleaseMutex must release a mutex owned by this thread") ||
            !expect(rottr::host_ReleaseMutex(ownedMutex, 0, 0, 0, 0, 0, 0, 0) ==
                            0 &&
                            rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                                    288,
                    "releasing an unowned mutex must fail with ERROR_NOT_OWNER") ||
            !expect(rottr::host_ReleaseMutex(0x1234, 0, 0, 0, 0, 0, 0, 0) == 0,
                    "releasing an invalid mutex handle must fail"))
            return 1;
        rottr::host_CloseHandle(ownedMutex, 0, 0, 0, 0, 0, 0, 0);
    }

    // ---- Cleanup ----
    rottr::host_DeleteCriticalSection(g_cs, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_CloseHandle(event, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_CloseHandle(manualEvent, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_CloseHandle(wideEvent, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_CloseHandle(eventEx, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_CloseHandle(mutex, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_CloseHandle(initiallyOwnedMutex, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_CloseHandle(sem, 0, 0, 0, 0, 0, 0, 0);

    if (!expect(rottr::host_WaitForSingleObject(event, 0, 0, 0, 0, 0, 0, 0) ==
                        kWaitFailed,
                "closed synchronization handle must be invalid"))
        return 1;

    std::printf("OK (counter=%llu)\n", (unsigned long long)g_counter);
    return 0;
}
