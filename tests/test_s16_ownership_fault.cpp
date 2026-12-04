#include "rottr/boot_report.h"
#include "rottr/guest_mem.h"
#include "rottr/pe_loader.h"
#include "rottr/x64_runtime.h"

#include "pe_fixture.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

std::vector<uint8_t> faultingOwnershipDll() {
    pe_fixture::Builder builder(0x140000000ULL, 0x5000, 0x4000);
    builder.dll(true);
    builder.entry(0x1000);
    builder.section(".text", 0x1000, 0x400, 0x200, 0x400, 0x60000020U);
    builder.raw(0x200, {0x0f, 0x0b});
    return builder.build();
}

}  // namespace

int main() {
    constexpr size_t kGuestSize = 32ULL << 20U;
    rottr_guest_mem* memory = rottr_guest_reserve(kGuestSize);
    if (!expect(memory != nullptr, "reserve guest memory")) return 1;

    const uintptr_t guestBase =
            reinterpret_cast<uintptr_t>(rottr_guest_base(memory));
    rottr_mem_result guestRegion{};
    if (!expect(rottr_guest_translate(memory, guestBase, kGuestSize,
                                      &guestRegion) == 1,
                "translate guest memory") ||
        !expect(rottr_guest_commit_pages(memory, guestBase + 0xff000U,
                                         ROTTR_GUEST_PAGE_SIZE) == 0,
                "commit callback stack"))
        return 1;

    rottr::X64GuestMemory guest{
            guestBase, static_cast<uint8_t*>(guestRegion.host), kGuestSize,
            true, true};
    rottr::PeModuleRegistry registry(memory);
    const std::vector<uint8_t> bytes = faultingOwnershipDll();
    registry.setFileOpener([&](const std::string& name,
                               std::vector<uint8_t>& output) {
        if (name != "steamclient64.dll") return false;
        output = bytes;
        return true;
    });
    std::string error;
    if (!expect(registry.loadModule("steamclient64.dll", &error) != nullptr,
                "load ownership DLL with an executor fault"))
        return 1;

    rottr_cpu cpu{};
    rottr_cpu_reset(&cpu, 0, guestBase + 0xff800U);
    if (!expect(!registry.callEntryPoints(cpu, guest),
                "an executor fault must fail ownership-DLL initialization") ||
        !expect(registry.failedModuleName() == "steamclient64.dll",
                "the failed ownership module must be identified") ||
        !expect(rottr::ownershipGateLine().empty(),
                "an executor fault must not be reported as a gate rejection"))
        return 1;

    rottr::X64StopReason reason = rottr::X64StopReason::Halted;
    uint64_t rip = 0;
    uint64_t faultAddress = 0;
    if (!expect(rottr::lastX64StopReason(reason, rip, faultAddress) &&
                        reason == rottr::X64StopReason::UnsupportedInstruction,
                "the boot failure must retain the executor's stop reason"))
        return 1;

    rottr_guest_release(memory);
    std::puts("OK");
    return 0;
}
