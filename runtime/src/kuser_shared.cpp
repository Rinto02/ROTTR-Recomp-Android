#include "rottr/kuser_shared.h"

#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

namespace rottr {
namespace {

constexpr uint64_t kFileTimeEpochOffsetSeconds = 11644473600ULL;  // 1601 -> 1970
// The tick count is published in milliseconds: TickCountLow * multiplier >> 24.
constexpr uint32_t kTickCountMultiplier = 1U << 24U;

struct KsystemTime {
    uint32_t lowPart;
    int32_t high1Time;
    int32_t high2Time;
};

// Writes a KSYSTEM_TIME the way the kernel does: both high halves carry the
// same value so a reader that samples them around the low part can detect a
// torn read.
void storeKsystemTime(uint8_t* page, uint64_t offset, uint64_t value100ns) {
    KsystemTime time{};
    time.lowPart = static_cast<uint32_t>(value100ns & 0xffffffffULL);
    time.high1Time = static_cast<int32_t>(value100ns >> 32U);
    time.high2Time = time.high1Time;
    std::memcpy(page + offset, &time, sizeof(time));
}

// Uptime in 100 ns units. /proc/uptime is the boot-relative clock Windows
// reports here; the process start time is the fallback when it is unreadable.
uint64_t uptime100ns() {
    if (FILE* file = std::fopen("/proc/uptime", "re")) {
        double seconds = 0.0;
        const int read = std::fscanf(file, "%lf", &seconds);
        std::fclose(file);
        if (read == 1 && seconds >= 0.0)
            return static_cast<uint64_t>(seconds * 10000000.0);
    }
    static const auto start = std::chrono::steady_clock::now();
    const auto elapsed = std::chrono::steady_clock::now() - start;
    return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count() /
            100);
}

uint64_t fileTime100ns() {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const auto seconds =
            std::chrono::duration_cast<std::chrono::seconds>(now).count();
    const auto remainder =
            std::chrono::duration_cast<std::chrono::nanoseconds>(now -
                    std::chrono::seconds(seconds)).count();
    return (static_cast<uint64_t>(seconds) + kFileTimeEpochOffsetSeconds) *
                   10000000ULL +
           static_cast<uint64_t>(remainder / 100);
}

void refreshTimes(uint8_t* page, size_t size) {
    if (page == nullptr || size < kuser_shared::kTimeZoneBias + 12) return;
    const uint64_t uptime = uptime100ns();
    const uint32_t tickCount = static_cast<uint32_t>(uptime / 10000ULL);
    std::memcpy(page + kuser_shared::kTickCountLow, &tickCount,
                sizeof(tickCount));
    storeKsystemTime(page, kuser_shared::kInterruptTime, uptime);
    storeKsystemTime(page, kuser_shared::kSystemTime, fileTime100ns());
    // UTC: the bias is zero and the id names the UTC zone.
    storeKsystemTime(page, kuser_shared::kTimeZoneBias, 0);
}

template <typename T>
void writeValue(uint8_t* page, size_t size, uint64_t offset, T value) {
    if (page == nullptr || offset + sizeof(T) > size) return;
    std::memcpy(page + offset, &value, sizeof(T));
}

std::mutex g_pageMutex;
std::thread g_updater;
std::atomic<bool> g_updaterStop{false};
std::atomic<uint64_t> g_pageAddress{0};
std::atomic<size_t> g_pageSize{0};

void stopUpdater() {
    g_updaterStop.store(true, std::memory_order_release);
    if (g_updater.joinable()) g_updater.join();
    g_updaterStop.store(false, std::memory_order_release);
}

void startUpdater() {
    g_updater = std::thread([] {
        while (!g_updaterStop.load(std::memory_order_acquire)) {
            refreshKuserSharedData();
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
    });
}

}  // namespace

void kuserSharedDataInit(void* pagePointer, size_t size) {
    uint8_t* page = static_cast<uint8_t*>(pagePointer);
    if (page == nullptr || size < kuser_shared::kProcessorFeatures + 64) return;
    std::memset(page, 0, size);

    const uint32_t multiplier = kTickCountMultiplier;
    writeValue(page, size, kuser_shared::kTickCountMultiplier, multiplier);

    // IMAGE_FILE_MACHINE_AMD64, then the Windows volume and directory.
    const uint16_t machine = 0x8664;
    writeValue(page, size, kuser_shared::kImageNumberLow, machine);
    writeValue(page, size, kuser_shared::kImageNumberHigh,
               static_cast<uint16_t>(0));

    static constexpr char16_t kSystemRoot[] = u"C:\\Windows";
    for (size_t i = 0; i < sizeof(kSystemRoot) / sizeof(kSystemRoot[0]); ++i) {
        const uint16_t unit = static_cast<uint16_t>(kSystemRoot[i]);
        writeValue(page, size, kuser_shared::kNtSystemRoot + i * 2U, unit);
    }

    writeValue(page, size, kuser_shared::kMaxStackTraceDepth, uint32_t{0});
    writeValue(page, size, kuser_shared::kCryptoExponent, uint32_t{0});
    writeValue(page, size, kuser_shared::kTimeZoneId, uint32_t{0});
    // No large-page support on this host, and GetLargePageMinimum agrees.
    writeValue(page, size, kuser_shared::kLargePageMinimum, uint32_t{0});
    writeValue(page, size, kuser_shared::kAitSamplingValue, uint32_t{0});
    writeValue(page, size, kuser_shared::kAppCompatFlag, uint32_t{0});

    writeValue(page, size, kuser_shared::kNtBuildNumber, uint32_t{19045});
    writeValue(page, size, kuser_shared::kNtProductType, uint32_t{1});  // WinNt
    writeValue(page, size, kuser_shared::kProductTypeIsValid, uint8_t{1});
    writeValue(page, size, kuser_shared::kNativeProcessorArchitecture,
               static_cast<uint16_t>(9));  // PROCESSOR_ARCHITECTURE_AMD64
    writeValue(page, size, kuser_shared::kNtMajorVersion, uint32_t{10});
    writeValue(page, size, kuser_shared::kNtMinorVersion, uint32_t{0});
    // ProcessorFeatures stays zero: IsProcessorFeaturePresent advertises no
    // feature until the executor implements it.

    // Values the kernel keeps constant on 64-bit Windows.
    writeValue(page, size, kuser_shared::kReserved1, uint32_t{0x7FFEFFFF});
    writeValue(page, size, kuser_shared::kReserved3, uint32_t{0x80000000});
    writeValue(page, size, kuser_shared::kAlternativeArchitecture, uint32_t{0});
    writeValue(page, size, kuser_shared::kSuiteMask, uint32_t{0});
    writeValue(page, size, kuser_shared::kKdDebuggerEnabled, uint8_t{0});

    const long pages = sysconf(_SC_PHYS_PAGES);
    writeValue(page, size, kuser_shared::kNumberOfPhysicalPages,
               static_cast<uint32_t>(pages > 0 ? pages : 0));

    refreshTimes(page, size);
}

void kuserSharedDataRefresh(void* pagePointer, size_t size) {
    refreshTimes(static_cast<uint8_t*>(pagePointer), size);
}

void setKuserSharedDataPage(uint64_t address, size_t size) {
    std::lock_guard<std::mutex> lock(g_pageMutex);
    g_pageAddress.store(address, std::memory_order_release);
    g_pageSize.store(size, std::memory_order_release);
    const bool wantUpdater = address != 0 && size != 0;
    const bool running = g_updater.joinable();
    if (wantUpdater && !running) {
        g_updaterStop.store(false, std::memory_order_release);
        startUpdater();
    } else if (!wantUpdater && running) {
        stopUpdater();
    }
}

void refreshKuserSharedData() {
    const uint64_t address = g_pageAddress.load(std::memory_order_acquire);
    const size_t size = g_pageSize.load(std::memory_order_acquire);
    if (address == 0 || size == 0) return;
    refreshTimes(reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(address)),
                 size);
}

bool kuserSharedDataUpdaterRunning() {
    std::lock_guard<std::mutex> lock(g_pageMutex);
    return g_updater.joinable();
}

}  // namespace rottr
