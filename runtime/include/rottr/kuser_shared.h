// Guest-visible KUSER_SHARED_DATA page (0x7FFE0000).
//
// Windows maps a read-only page at a fixed address that user code reads
// directly for the tick count, system time, time-zone bias and OS version.
// Guest code reaches it without calling an API, so the executor cannot
// translate it: the guest memory backend maps the page at that exact address
// and this module keeps the fields current.

#pragma once

#include <cstddef>
#include <cstdint>

namespace rottr {

// Field offsets of KUSER_SHARED_DATA on Windows 10 x64 (0x720-byte struct).
namespace kuser_shared {
constexpr uint64_t kBaseAddress = 0x7ffe0000ULL;
constexpr uint64_t kPageSize = 0x1000;

constexpr uint64_t kTickCountLow = 0x000;         // ULONG
constexpr uint64_t kTickCountMultiplier = 0x004;  // ULONG
constexpr uint64_t kInterruptTime = 0x008;        // KSYSTEM_TIME (12 bytes)
constexpr uint64_t kSystemTime = 0x014;           // KSYSTEM_TIME
constexpr uint64_t kTimeZoneBias = 0x020;         // KSYSTEM_TIME
constexpr uint64_t kImageNumberLow = 0x02c;       // USHORT
constexpr uint64_t kImageNumberHigh = 0x02e;      // USHORT
constexpr uint64_t kNtSystemRoot = 0x030;         // WCHAR[260]
constexpr uint64_t kMaxStackTraceDepth = 0x238;   // ULONG
constexpr uint64_t kCryptoExponent = 0x23c;       // ULONG
constexpr uint64_t kTimeZoneId = 0x240;           // ULONG
constexpr uint64_t kLargePageMinimum = 0x244;     // ULONG
constexpr uint64_t kAitSamplingValue = 0x248;     // ULONG
constexpr uint64_t kAppCompatFlag = 0x24c;        // ULONG
constexpr uint64_t kNtBuildNumber = 0x260;        // ULONG
constexpr uint64_t kNtProductType = 0x264;        // NT_PRODUCT_TYPE
constexpr uint64_t kProductTypeIsValid = 0x268;   // BOOLEAN
constexpr uint64_t kNativeProcessorArchitecture = 0x26a;  // USHORT
constexpr uint64_t kNtMajorVersion = 0x26c;       // ULONG
constexpr uint64_t kNtMinorVersion = 0x270;       // ULONG
constexpr uint64_t kProcessorFeatures = 0x274;    // BOOLEAN[64]
constexpr uint64_t kReserved1 = 0x2b4;            // ULONG (0x7FFEFFFF)
constexpr uint64_t kReserved3 = 0x2b8;            // ULONG (0x80000000)
constexpr uint64_t kAlternativeArchitecture = 0x2c0;  // ULONG
constexpr uint64_t kSuiteMask = 0x2d0;            // ULONG
constexpr uint64_t kKdDebuggerEnabled = 0x2d4;    // BOOLEAN
constexpr uint64_t kNumberOfPhysicalPages = 0x2e8;  // ULONG
}  // namespace kuser_shared

// Writes every fixed field plus the current clock into `page`. `size` must be
// at least kuser_shared::kProcessorFeatures + 64 bytes.
void kuserSharedDataInit(void* page, size_t size);

// Updates only the time fields (tick count, interrupt time, system time and
// time-zone bias).
void kuserSharedDataRefresh(void* page, size_t size);

// Registers the guest page so refreshKuserSharedData() keeps it current. A
// zero address stops the updater. Safe to call repeatedly.
void setKuserSharedDataPage(uint64_t address, size_t size);

// Advances the registered page now, if any.
void refreshKuserSharedData();

// True while an updater thread is running for a registered page.
bool kuserSharedDataUpdaterRunning();

}  // namespace rottr
