#include "rottr/x64_runtime.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

namespace {
bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

bool waitFor(const std::atomic<bool>& value) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(1);
    while (!value.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    return value.load(std::memory_order_acquire);
}
}  // namespace

int main() {
    std::atomic<bool> ready{false};
    std::atomic<bool> finish{false};
    std::atomic<uint64_t> iterations{0};
    std::thread guest([&] {
        rottr::registerGuestThreadSafepoint();
        ready.store(true, std::memory_order_release);
        while (!finish.load(std::memory_order_acquire)) {
            iterations.fetch_add(1, std::memory_order_relaxed);
            rottr::guestThreadSafepoint();
        }
        rottr::unregisterGuestThreadSafepoint();
    });

    if (!expect(waitFor(ready), "guest worker registered")) {
        finish.store(true, std::memory_order_release);
        guest.join();
        return 1;
    }
    if (!expect(rottr::stopTheWorld(1000), "all guest threads reach safe points")) {
        rottr::startTheWorld();
        finish.store(true, std::memory_order_release);
        guest.join();
        return 1;
    }

    const uint64_t pausedAt = iterations.load(std::memory_order_relaxed);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const bool stayedPaused =
            iterations.load(std::memory_order_relaxed) == pausedAt;
    rottr::startTheWorld();
    const auto resumedDeadline = std::chrono::steady_clock::now() +
                                 std::chrono::seconds(1);
    while (iterations.load(std::memory_order_relaxed) == pausedAt &&
           std::chrono::steady_clock::now() < resumedDeadline)
        std::this_thread::yield();
    const bool resumed = iterations.load(std::memory_order_relaxed) > pausedAt;
    finish.store(true, std::memory_order_release);
    guest.join();

    return expect(stayedPaused, "guest execution remains parked while paused") &&
                   expect(resumed, "guest execution continues after resume")
            ? 0
            : 1;
}
