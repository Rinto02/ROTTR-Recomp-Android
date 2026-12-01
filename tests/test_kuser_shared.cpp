// S14: guest-visible KUSER_SHARED_DATA at the fixed Windows address.
// A guest program reads 0x7FFE0000 without calling any host API, so the page
// must be mapped at that exact address and its clock fields must move.
#include "rottr/guest_mem.h"
#include "rottr/kuser_shared.h"
#include "rottr/x64_exec.h"
#include "rottr/x64_runtime.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

namespace {
bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

template <typename T>
T readField(const std::vector<uint8_t>& page, uint64_t offset) {
    T value{};
    std::memcpy(&value, page.data() + offset, sizeof(T));
    return value;
}
}

int main() {
    using namespace rottr::kuser_shared;

    // ---- Field layout and fixed values ----
    std::vector<uint8_t> page(kPageSize, 0xaa);
    rottr::kuserSharedDataInit(page.data(), page.size());
    if (!expect(readField<uint32_t>(page, kTickCountMultiplier) == (1U << 24U),
                "TickCountMultiplier must publish a millisecond tick"))
        return 1;
    if (!expect(readField<uint16_t>(page, kImageNumberLow) == 0x8664,
                "ImageNumberLow must be IMAGE_FILE_MACHINE_AMD64"))
        return 1;
    if (!expect(readField<uint32_t>(page, kNtMajorVersion) == 10 &&
                        readField<uint32_t>(page, kNtMinorVersion) == 0 &&
                        readField<uint32_t>(page, kNtBuildNumber) == 19045,
                "OS version fields must hold the reported Windows version"))
        return 1;
    if (!expect(readField<uint16_t>(page, kNativeProcessorArchitecture) == 9,
                "NativeProcessorArchitecture must be AMD64"))
        return 1;
    if (!expect(readField<uint32_t>(page, kReserved1) == 0x7ffe0000U + 0xffffU &&
                        readField<uint32_t>(page, kReserved3) == 0x80000000U,
                "the deprecated user/system range fields must be constant"))
        return 1;

    if (!expect(std::memcmp(page.data() + kNtSystemRoot, u"C:\\Windows",
                            sizeof(u"C:\\Windows")) == 0,
                "NtSystemRoot must hold C:\\Windows at 0x030"))
        return 1;
    bool featuresClear = true;
    for (size_t i = 0; i < 64; ++i)
        featuresClear = featuresClear && page[kProcessorFeatures + i] == 0;
    if (!expect(featuresClear,
                "ProcessorFeatures must stay clear until a feature is implemented"))
        return 1;

    // ---- Refresh advances the clock ----
    const uint32_t tickBefore = readField<uint32_t>(page, kTickCountLow);
    const uint64_t systemBefore = readField<uint64_t>(page, kSystemTime);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    rottr::kuserSharedDataRefresh(page.data(), page.size());
    const uint32_t tickAfter = readField<uint32_t>(page, kTickCountLow);
    const uint64_t systemAfter = readField<uint64_t>(page, kSystemTime);
    if (!expect(tickAfter > tickBefore,
                "TickCountLow must advance between refreshes") ||
        !expect(systemAfter > systemBefore,
                "SystemTime must advance between refreshes"))
        return 1;

    // ---- Guest code reads the page at its fixed address ----
    rottr_guest_mem* memory = rottr_guest_reserve(16ULL << 30U);
    if (!expect(memory != nullptr, "guest memory reservation must succeed"))
        return 1;
    const uintptr_t base = reinterpret_cast<uintptr_t>(rottr_guest_base(memory));
    void* sharedData = rottr_guest_reserve_region(
            memory, reinterpret_cast<void*>(kBaseAddress), kPageSize);
    void* code = rottr_guest_reserve_region(
            memory, reinterpret_cast<void*>(base + 0x10000), ROTTR_GUEST_PAGE_SIZE);
    if (!expect(sharedData != nullptr && code != nullptr,
                "the page at 0x7FFE0000 and a code page must be reserved")) {
        rottr_guest_release(memory);
        return 1;
    }
    if (!expect(rottr_guest_commit_pages(memory, kBaseAddress, kPageSize) == 0 &&
                        rottr_guest_commit_pages(
                                memory,
                                reinterpret_cast<uintptr_t>(code),
                                ROTTR_GUEST_PAGE_SIZE) == 0,
                "both pages must be committed")) {
        rottr_guest_release(memory);
        return 1;
    }
    if (!expect(rottr_guest_write(memory, kBaseAddress, page.data(),
                                  page.size()) == 0,
                "the page must be writable at 0x7FFE0000"))
        return 1;

    // mov r8, 0x7FFE0000; mov rax, [r8+0x26C]; mov rcx, [r8]; hlt
    const uint8_t readProgram[] = {
        0x49,0xb8,0x00,0x00,0xfe,0x7f,0x00,0x00,0x00,0x00,
        0x49,0x8b,0x80,0x6c,0x02,0x00,0x00,
        0x49,0x8b,0x08,
        0xf4
    };
    if (!expect(rottr_guest_write(memory, reinterpret_cast<uintptr_t>(code),
                                  readProgram, sizeof(readProgram)) == 0,
                "the guest program must be written"))
        return 1;

    const rottr::X64GuestMemory guest{
            base, static_cast<uint8_t*>(rottr_guest_base(memory)),
            16ULL << 30U, true, true, memory};
    rottr_cpu cpu{};
    rottr_cpu_reset(&cpu, reinterpret_cast<uintptr_t>(code),
                    base + 0x20000U);
    auto result = rottr::runX64Exec(cpu, guest, 8);
    if (!expect(result.reason == rottr::X64StopReason::Halted,
                "guest code must read KUSER_SHARED_DATA and halt") ||
        !expect(cpu.gpr[0] == 10,
                "guest code must read NtMajorVersion through 0x7FFE0000")) {
        rottr_guest_release(memory);
        return 1;
    }

    // ---- The updater keeps the guest-visible tick count moving ----
    rottr::setKuserSharedDataPage(kBaseAddress, kPageSize);
    if (!expect(rottr::kuserSharedDataUpdaterRunning(),
                "registering the page must start its updater"))
        return 1;
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    rottr_cpu_reset(&cpu, reinterpret_cast<uintptr_t>(code), base + 0x20000U);
    result = rottr::runX64Exec(cpu, guest, 8);
    const uint64_t firstTick = cpu.gpr[1];
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    rottr_cpu_reset(&cpu, reinterpret_cast<uintptr_t>(code), base + 0x20000U);
    result = rottr::runX64Exec(cpu, guest, 8);
    if (!expect(cpu.gpr[1] > firstTick,
                "guest-visible TickCountLow must advance without an API call")) {
        rottr::setKuserSharedDataPage(0, 0);
        rottr_guest_release(memory);
        return 1;
    }

    rottr::setKuserSharedDataPage(0, 0);
    rottr_guest_release(memory);
    std::puts("OK");
    return 0;
}
