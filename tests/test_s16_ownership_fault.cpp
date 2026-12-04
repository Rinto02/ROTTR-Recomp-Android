#include "rottr/boot_report.h"
#include "rottr/guest_mem.h"
#include "rottr/pe_loader.h"
#include "rottr/x64_bridge.h"
#include "rottr/x64_runtime.h"

#include "pe_fixture.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

uint64_t tracedHostApi(uint64_t rcx, uint64_t rdx, uint64_t r8, uint64_t r9,
                       uint64_t, uint64_t, uint64_t, uint64_t) {
    return rcx ^ rdx ^ r8 ^ r9;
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
    rottr::resetApiCallRing();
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

    const uint64_t hostApi = rottr::addHostCallProc(
            tracedHostApi, "kernel32.dll", "TraceProbe");
    cpu.gpr[2] = 0x22;
    cpu.gpr[8] = 0x44;
    cpu.gpr[9] = 0x88;
    constexpr uint64_t kTraceCalls = 20;
    uint64_t result = 0;
    for (uint64_t i = 0; i < kTraceCalls; ++i) {
        cpu.gpr[1] = 0x11 + i;
        if (!expect(rottr::callHostProc(hostApi, cpu, guest, result) &&
                            result == ((0x11 + i) ^ 0x22 ^ 0x44 ^ 0x88),
                    "seed the API trace with named calls, arguments and returns"))
            return 1;
    }
    const uint64_t expectedResult = 0x24 ^ 0x22 ^ 0x44 ^ 0x88;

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

    rottr::BootReportData report;
    rottr::captureFailedDllEntryApiCalls(report);
    if (!expect(report.failedDllEntryApiCalls.size() == 16 &&
                        report.failedDllEntryApiCalls[0].module == "kernel32.dll" &&
                        report.failedDllEntryApiCalls[0].function == "TraceProbe" &&
                        report.failedDllEntryApiCalls[0].arguments[0] == 0x15 &&
                        report.failedDllEntryApiCalls[0].arguments[1] == 0x22 &&
                        report.failedDllEntryApiCalls[0].sequence == 5 &&
                        report.failedDllEntryApiCalls.back().arguments[0] == 0x24 &&
                        report.failedDllEntryApiCalls.back().result == expectedResult,
                "failure snapshot must preserve the API name, arguments and result"))
        return 1;

    const char* root = std::getenv("ROTTR_TEST_TMP");
    const std::string directory =
            std::string(root ? root : "/tmp") + "/rottr_s16_fault_report";
    std::error_code ignored;
    std::filesystem::create_directories(directory, ignored);
    rottr::BootReportSession reportSession(directory);
    if (!expect(reportSession.ready(), reportSession.error().c_str()) ||
        !expect(reportSession.finish(report), "write the failure API report"))
        return 1;
    std::ifstream reportStream(reportSession.reportPath());
    const std::string reportText((std::istreambuf_iterator<char>(reportStream)),
                                 std::istreambuf_iterator<char>());
    if (!expect(reportText.find("\"failed_dll_entry_api_calls\": [{"
                                "\"module\":\"kernel32.dll\","
                                "\"function\":\"TraceProbe\"") !=
                        std::string::npos &&
                        reportText.find("\"arguments\":[\"0x0000000000000015\","
                                        "\"0x0000000000000022\"") !=
                                std::string::npos &&
                        reportText.find("\"return\":\"0x00000000000000ca\"") !=
                                std::string::npos,
                "boot report must serialize the failed-entry API trace")) {
        std::fprintf(stderr, "  report=\"%s\"\n", reportText.c_str());
        return 1;
    }

    rottr_guest_release(memory);
    std::puts("OK");
    return 0;
}
