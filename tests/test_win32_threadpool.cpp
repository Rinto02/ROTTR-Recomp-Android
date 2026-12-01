// S19: thread pools, timer queues and wait registration.
// Pass: guest machine-code callbacks run on pool/timer paths, waits return
// their results and every pool shuts down cleanly (and can restart).
#include "rottr/guest_mem.h"
#include "rottr/win32_host.h"
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <atomic>
#include <chrono>
#include <thread>

extern "C" {
namespace rottr {
uint64_t host_CreateThreadpoolWork(uint64_t callback, uint64_t context,
                                   uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t);
uint64_t host_SubmitThreadpoolWork(uint64_t work, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_WaitForThreadpoolWorkCallbacks(uint64_t work, uint64_t cancel,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t, uint64_t);
uint64_t host_CloseThreadpoolWork(uint64_t work, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_CreateThreadpoolTimer(uint64_t callback, uint64_t context,
                                    uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t);
uint64_t host_SetThreadpoolTimer(uint64_t timer, uint64_t duePtr,
                                 uint64_t period, uint64_t window,
                                 uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_WaitForThreadpoolTimerCallbacks(uint64_t timer, uint64_t cancel,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t);
uint64_t host_CloseThreadpoolTimer(uint64_t timer, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t);
uint64_t host_CreateThreadpoolWait(uint64_t callback, uint64_t context,
                                   uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t);
uint64_t host_SetThreadpoolWait(uint64_t wait, uint64_t handle,
                                uint64_t timeoutPtr, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t);
uint64_t host_CloseThreadpoolWait(uint64_t wait, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_QueueUserWorkItem(uint64_t function, uint64_t context,
                                uint64_t flags, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t);
uint64_t host_CreateTimerQueue(uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_CreateTimerQueueTimer(uint64_t newTimer, uint64_t queue,
                                    uint64_t callback, uint64_t parameter,
                                    uint64_t due, uint64_t period,
                                    uint64_t flags, uint64_t);
uint64_t host_ChangeTimerQueueTimer(uint64_t queue, uint64_t timer,
                                    uint64_t due, uint64_t period, uint64_t,
                                    uint64_t, uint64_t, uint64_t);
uint64_t host_DeleteTimerQueueTimer(uint64_t queue, uint64_t timer,
                                    uint64_t completionEvent, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_DeleteTimerQueue(uint64_t queue, uint64_t completionEvent,
                               uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t);
uint64_t host_RegisterWaitForSingleObject(uint64_t newWait, uint64_t handle,
                                          uint64_t callback, uint64_t context,
                                          uint64_t timeout, uint64_t flags,
                                          uint64_t, uint64_t);
uint64_t host_UnregisterWaitEx(uint64_t wait, uint64_t completionEvent,
                               uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t);
uint64_t host_CreateEventA(uint64_t sa, uint64_t manualReset,
                           uint64_t initialState, uint64_t name, uint64_t,
                           uint64_t, uint64_t, uint64_t);
uint64_t host_SetEvent(uint64_t event, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t);
uint64_t host_ResetEvent(uint64_t event, uint64_t, uint64_t, uint64_t,
                         uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_CloseHandle(uint64_t handle, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t);
}  // namespace rottr
}

namespace {
[[maybe_unused]] bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}
}  // namespace

// Guest data area inside the executable page: counters live here so the guest
// loads and stores them like the real game would.
struct GuestPage {
    uint8_t* page = nullptr;
    uint64_t codeContextInRdx = 0;
    uint64_t codeContextInRcx = 0;
    uint32_t* counters = nullptr;

    bool build() {
        page = static_cast<uint8_t*>(rottr_VirtualAlloc(
                nullptr, 0x2000,
                ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                ROTTR_PAGE_EXECUTE_READWRITE));
        if (page == nullptr) return false;
        // inc dword [rdx]; ret  -- PTP_WORK / PTP_TIMER / PTP_WAIT callbacks
        const uint8_t viaRdx[] = {0x8B, 0x02, 0xFF, 0xC0, 0x89, 0x02, 0xC3};
        // inc dword [rcx]; ret  -- QueueUserWorkItem / timer queue callbacks
        const uint8_t viaRcx[] = {0x8B, 0x01, 0xFF, 0xC0, 0x89, 0x01, 0xC3};
        std::memcpy(page, viaRdx, sizeof(viaRdx));
        std::memcpy(page + 0x20, viaRcx, sizeof(viaRcx));
        codeContextInRdx = reinterpret_cast<uint64_t>(page);
        codeContextInRcx = reinterpret_cast<uint64_t>(page + 0x20);
        counters = reinterpret_cast<uint32_t*>(page + 0x1000);
        std::memset(counters, 0, 0x1000);
        return true;
    }

    uint64_t counterAddress(int index) const {
        return reinterpret_cast<uint64_t>(counters + index);
    }
    volatile uint32_t* counter(int index) const { return counters + index; }
    void release() {
        if (page != nullptr) rottr_VirtualFree(page, 0, ROTTR_MEM_RELEASE);
        page = nullptr;
    }
};

static bool waitForCount(volatile uint32_t* counter, uint32_t target,
                         int timeoutMs = 3000) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        if (*counter >= target) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return *counter >= target;
}

int main() {
    GuestPage guest;
    if (!expect(guest.build(), "guest code page must be allocatable"))
        return 1;

    // ---- threadpool work: submit twice, wait, close ----
    const uint64_t workCounter = guest.counterAddress(0);
    if (!expect(workCounter != 0, "work counter address"))
        return 1;
    const uint64_t work = rottr::host_CreateThreadpoolWork(
            guest.codeContextInRdx, workCounter, 0, 0, 0, 0, 0, 0);
    if (!expect(work != 0, "CreateThreadpoolWork must succeed") ||
        !expect(rottr::host_CreateThreadpoolWork(0, 0, 0, 0, 0, 0, 0, 0) == 0,
                "CreateThreadpoolWork must reject a null callback"))
        return 1;
    // Submit one at a time: the callback increments a plain guest word, so two
    // concurrent submissions could lose an update.
    for (uint32_t round = 1; round <= 2; ++round) {
        if (!expect(rottr::host_SubmitThreadpoolWork(work, 0, 0, 0, 0, 0, 0,
                                                     0) != 0,
                    "SubmitThreadpoolWork must accept the work object") ||
            !expect(rottr::host_WaitForThreadpoolWorkCallbacks(
                            work, 0, 0, 0, 0, 0, 0, 0) != 0,
                    "WaitForThreadpoolWorkCallbacks must succeed") ||
            !expect(*guest.counter(0) == round,
                    "each submitted work callback must run exactly once"))
            return 1;
    }
    if (!expect(rottr::host_CloseThreadpoolWork(work, 0, 0, 0, 0, 0, 0, 0) != 0,
                "CloseThreadpoolWork must succeed"))
        return 1;

    // ---- QueueUserWorkItem ----
    const uint64_t itemCount = guest.counterAddress(1);
    if (!expect(rottr::host_QueueUserWorkItem(guest.codeContextInRcx, itemCount,
                                              0, 0, 0, 0, 0, 0) != 0,
                "QueueUserWorkItem must succeed") ||
        !expect(waitForCount(guest.counter(1), 1),
                "the queued work item must run"))
        return 1;

    // ---- threadpool timer: fires, then cancels ----
    const uint64_t timerCount = guest.counterAddress(2);
    int64_t relativeDue = -10000;  // 1 ms, relative FILETIME units
    const uint64_t timer = rottr::host_CreateThreadpoolTimer(
            guest.codeContextInRdx, timerCount, 0, 0, 0, 0, 0, 0);
    if (!expect(timer != 0, "CreateThreadpoolTimer must succeed") ||
        !expect(rottr::host_SetThreadpoolTimer(
                        timer, reinterpret_cast<uint64_t>(&relativeDue), 10, 0,
                        0, 0, 0, 0) != 0,
                "SetThreadpoolTimer must arm the timer") ||
        !expect(waitForCount(guest.counter(2), 3),
                "the periodic threadpool timer must fire repeatedly"))
        return 1;
    if (!expect(rottr::host_SetThreadpoolTimer(timer, 0, 0, 0, 0, 0, 0, 0) !=
                        0,
                "SetThreadpoolTimer(NULL due time) must cancel"))
        return 1;
    if (!expect(rottr::host_WaitForThreadpoolTimerCallbacks(timer, 1, 0, 0, 0,
                                                            0, 0, 0) != 0,
                "WaitForThreadpoolTimerCallbacks must succeed"))
        return 1;
    const uint32_t timerCountAfterCancel = *guest.counter(2);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    if (!expect(*guest.counter(2) == timerCountAfterCancel,
                "a canceled threadpool timer must stop firing"))
        return 1;
    if (!expect(rottr::host_CloseThreadpoolTimer(timer, 0, 0, 0, 0, 0, 0, 0) !=
                        0,
                "CloseThreadpoolTimer must succeed"))
        return 1;

    // ---- threadpool wait: fires when the event signals ----
    const uint64_t waitCount = guest.counterAddress(3);
    const uint64_t waitEvent =
            rottr::host_CreateEventA(0, 1, 0, 0, 0, 0, 0, 0);
    const uint64_t poolWait = rottr::host_CreateThreadpoolWait(
            guest.codeContextInRdx, waitCount, 0, 0, 0, 0, 0, 0);
    if (!expect(waitEvent != 0 && poolWait != 0,
                "threadpool wait setup must succeed") ||
        !expect(rottr::host_SetThreadpoolWait(poolWait, waitEvent, 0, 0, 0, 0,
                                              0, 0) != 0,
                "SetThreadpoolWait must arm the wait") ||
        !expect(rottr::host_SetEvent(waitEvent, 0, 0, 0, 0, 0, 0, 0) != 0,
                "signaling the waited-on event must succeed") ||
        !expect(waitForCount(guest.counter(3), 1),
                "the threadpool wait callback must run when the event signals"))
        return 1;
    if (!expect(rottr::host_SetThreadpoolWait(poolWait, 0, 0, 0, 0, 0, 0, 0) !=
                        0,
                "SetThreadpoolWait(NULL handle) must disarm") ||
        !expect(rottr::host_CloseThreadpoolWait(poolWait, 0, 0, 0, 0, 0, 0,
                                                0) != 0,
                "CloseThreadpoolWait must succeed"))
        return 1;

    // ---- timer queue ----
    uint64_t queueTimer = 0;
    const uint64_t queueCount = guest.counterAddress(4);
    const uint64_t queue = rottr::host_CreateTimerQueue(0, 0, 0, 0, 0, 0, 0, 0);
    if (!expect(queue != 0, "CreateTimerQueue must succeed") ||
        !expect(rottr::host_CreateTimerQueueTimer(
                        reinterpret_cast<uint64_t>(&queueTimer), queue,
                        guest.codeContextInRcx, queueCount, 0, 10, 0, 0) != 0,
                "CreateTimerQueueTimer must succeed") ||
        !expect(queueTimer != 0, "CreateTimerQueueTimer must report the timer") ||
        !expect(waitForCount(guest.counter(4), 2),
                "the timer queue timer must fire repeatedly"))
        return 1;
    if (!expect(rottr::host_ChangeTimerQueueTimer(queue, queueTimer, 0, 5, 0, 0,
                                                  0, 0) != 0,
                "ChangeTimerQueueTimer must succeed") ||
        !expect(rottr::host_DeleteTimerQueueTimer(queue, queueTimer, 0, 0, 0, 0,
                                                  0, 0) != 0,
                "DeleteTimerQueueTimer must succeed"))
        return 1;
    if (!expect(rottr::host_DeleteTimerQueue(queue, 0, 0, 0, 0, 0, 0, 0) != 0,
                "DeleteTimerQueue must succeed"))
        return 1;

    // ---- RegisterWaitForSingleObject + UnregisterWaitEx completion ----
    const uint64_t registeredCount = guest.counterAddress(5);
    const uint64_t autoEvent =
            rottr::host_CreateEventA(0, 0, 0, 0, 0, 0, 0, 0);
    const uint64_t completion =
            rottr::host_CreateEventA(0, 1, 0, 0, 0, 0, 0, 0);
    uint64_t registeredWait = 0;
    if (!expect(autoEvent != 0 && completion != 0,
                "register-wait events must be created") ||
        !expect(rottr::host_RegisterWaitForSingleObject(
                        reinterpret_cast<uint64_t>(&registeredWait), autoEvent,
                        guest.codeContextInRcx, registeredCount,
                        0xffffffffULL, 0, 0, 0) != 0,
                "RegisterWaitForSingleObject must succeed") ||
        !expect(registeredWait != 0,
                "RegisterWaitForSingleObject must report the wait") ||
        !expect(rottr::host_SetEvent(autoEvent, 0, 0, 0, 0, 0, 0, 0) != 0 &&
                        waitForCount(guest.counter(5), 1),
                "the registered callback must run when the event signals"))
        return 1;
    if (!expect(
                rottr::host_UnregisterWaitEx(registeredWait, completion, 0, 0, 0,
                                             0, 0, 0) != 0,
                "UnregisterWaitEx must succeed") ||
        !expect(rottr::host_SetEvent(completion, 0, 0, 0, 0, 0, 0, 0) != 0,
                "the completion event must be usable"))
        return 1;
    rottr::host_CloseHandle(completion, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_CloseHandle(autoEvent, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_CloseHandle(waitEvent, 0, 0, 0, 0, 0, 0, 0);

    // ---- clean shutdown, then a restart still runs callbacks ----
    if (!expect(rottr::shutdownGuestThreadPools(),
                "shutdownGuestThreadPools must report success"))
        return 1;
    const uint64_t restartCount = guest.counterAddress(6);
    if (!expect(rottr::host_QueueUserWorkItem(guest.codeContextInRcx,
                                              restartCount, 0, 0, 0, 0, 0,
                                              0) != 0,
                "the pool must accept work after a shutdown") ||
        !expect(waitForCount(guest.counter(6), 1),
                "the pool must restart and run the work"))
        return 1;
    rottr::shutdownGuestThreadPools();
    if (!expect(rottr::host_QueueUserWorkItem(0, 0, 0, 0, 0, 0, 0, 0) == 0,
                "QueueUserWorkItem must reject a null function"))
        return 1;

    std::printf("OK (work=%u timers=%u waits=%u queue=%u registered=%u)\n",
                static_cast<unsigned>(*guest.counter(0)),
                static_cast<unsigned>(*guest.counter(2)),
                static_cast<unsigned>(*guest.counter(3)),
                static_cast<unsigned>(*guest.counter(4)),
                static_cast<unsigned>(*guest.counter(5)));
    guest.release();
    return 0;
}
