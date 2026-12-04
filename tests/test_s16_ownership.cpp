// S16: a failed Steam/EOS ownership gate is reported as HG-1, never faked.
#include "rottr/boot_report.h"
#include "rottr/guest_mem.h"
#include "rottr/pe_loader.h"
#include "rottr/x64_runtime.h"

#include "pe_fixture.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace pe_fixture;

namespace rottr {
extern "C" uint64_t host_SetLastError(uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t);
}

namespace {
bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

std::vector<uint8_t> ownershipDll() {
    Builder builder(0x140000000ULL, 0x5000, 0x4000);
    builder.dll(true);
    builder.entry(0x1000);
    builder.section(".text", 0x1000, 0x400, 0x200, 0x400, 0x60000020U);
    builder.section(".idata", 0x2000, 0x800, 0x400, 0x800, 0xc0000040U);
    builder.raw(0x200, {0xff, 0x15, 0xfa, 0x12, 0x00, 0x00,
                        0x31, 0xc0, 0xc3});
    put<uint32_t>(builder.file, 0x400, 0x2100U);
    put<uint32_t>(builder.file, 0x40c, 0x2200U);
    put<uint32_t>(builder.file, 0x410, 0x2300U);
    text(builder.file, 0x600, "kernel32.dll");
    put<uint64_t>(builder.file, 0x500, 0x2400U);
    put<uint64_t>(builder.file, 0x508, 0ULL);
    put<uint16_t>(builder.file, 0x800, 0U);
    text(builder.file, 0x802, "FailProbe");
    put<uint64_t>(builder.file, 0x700, 0ULL);
    builder.directory(1, 0x2000, 20);
    return builder.build();
}

uint64_t failingApi(uint64_t, uint64_t, uint64_t, uint64_t,
                    uint64_t, uint64_t, uint64_t, uint64_t) {
    rottr::host_SetLastError(5, 0, 0, 0, 0, 0, 0, 0);
    return 0;
}

}  // namespace

int main() {
    rottr::HostModule testKernel;
    testKernel.name = "kernel32.dll";
    testKernel.exportsByName["FailProbe"] =
            reinterpret_cast<uint64_t>(&failingApi);
    rottr::registerHostModule(testKernel);
    rottr_guest_mem* memory = rottr_guest_reserve(32ULL << 20U);
    if (!expect(memory != nullptr, "guest reserve")) return 1;

    const std::vector<uint8_t> bytes = ownershipDll();
    rottr::PeModuleRegistry registry(memory);
    registry.setFileOpener([&](const std::string& name,
                               std::vector<uint8_t>& output) {
        if (name != "steam_api64.dll") return false;
        output = bytes;
        return true;
    });
    std::string error;
    rottr::PeImage* image = registry.loadModule("steam_api64.dll", &error);
    if (!expect(image != nullptr, "load synthetic steam_api64.dll")) {
        std::fprintf(stderr, "  %s\n", error.c_str());
        return 1;
    }

    const uintptr_t guestBase =
            reinterpret_cast<uintptr_t>(rottr_guest_base(memory));
    constexpr size_t guestSize = 32ULL << 20U;
    rottr_mem_result guestRegion{};
    if (!expect(rottr_guest_translate(memory, guestBase, guestSize,
                                      &guestRegion) == 1,
                "guest region must translate") ||
        !expect(rottr_guest_commit_pages(memory, guestBase + 0xff000U,
                                         ROTTR_GUEST_PAGE_SIZE) == 0,
                "guest stack page must commit"))
        return 1;
    rottr::X64GuestMemory guest{
            guestBase, static_cast<uint8_t*>(guestRegion.host), guestSize,
            true, true};

    rottr_cpu cpu{};
    rottr_cpu_reset(&cpu, 0, guestBase + 0xff800U);
    cpu.gsBase = guestBase + 0xff000U;

    if (!expect(registry.callEntryPoints(cpu, guest),
                "DllMain failure in an ownership module must not stop boot"))
        return 1;

    const std::string line = rottr::ownershipGateLine();
    if (!expect(line.find("HG-1: ownership check could not be satisfied "
                          "legitimately (steam_api64.dll: DllMain returned FALSE "
                          "for DLL_PROCESS_ATTACH after kernel32.dll!FailProbe "
                          "returned 0x0 (GetLastError=0x5)") != std::string::npos,
                "the gate line must name the API error preceding the real DllMain result")) {
        std::fprintf(stderr, "  gate=\"%s\"\n", line.c_str());
        return 1;
    }

    uint64_t steamInit = 0;
    const rottr::PeImportRequest request{
            "steam_api64.dll", "SteamAPI_Init", 0, false, 0};
    if (!expect(!registry.resolveImport(request, steamInit) && steamInit == 0,
                "SteamAPI_Init must stay unresolved; the gate is not emulated"))
        return 1;

    const char* root = std::getenv("ROTTR_TEST_TMP");
    const std::string directory =
            std::string(root ? root : "/tmp") + "/rottr_s16_report";
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
    std::filesystem::create_directories(directory, ignored);
    rottr::BootReportSession session(directory);
    if (!expect(session.ready(), session.error().c_str())) return 1;
    rottr::BootReportData report;
    report.stopReason = "test";
    report.ownershipGate = line;
    rottr_cpu reportCpu = cpu;
    reportCpu.rip = image->base() + 0x1000U;
    rottr::captureBootReportGuestState(report, reportCpu, guest, registry);
    if (!expect(report.hasGuestState &&
                        report.ripModuleRva ==
                                "steam_api64.dll!0x0000000000001000" &&
                        report.opcodeByteCount >= 6 &&
                        report.opcodeBytes[0] == 0xff &&
                        report.opcodeBytes[1] == 0x15 &&
                        report.opcodeBytes[2] == 0xfa &&
                        report.opcodeBytes[3] == 0x12,
                "unsupported-instruction diagnostics must capture module RVA and exact opcode bytes"))
        return 1;
    rottr::captureFailedDllEntryApiCalls(report);
    bool capturedFailProbe = false;
    for (const rottr::ApiCallRecord& call : report.failedDllEntryApiCalls) {
        if (call.module == "kernel32.dll" && call.function == "FailProbe" &&
            call.result == 0) {
            capturedFailProbe = true;
            break;
        }
    }
    if (!expect(capturedFailProbe,
                "capture the failed DllMain's last host API call with its return value"))
        return 1;
    if (!expect(report.failedDllEntryApiCalls.size() <= 16,
                "failed DllMain trace must be bounded to the last 16 calls"))
        return 1;
    if (!expect(session.finish(report), "write the boot report")) return 1;
    std::ifstream stream(session.reportPath());
    const std::string text((std::istreambuf_iterator<char>(stream)),
                           std::istreambuf_iterator<char>());
    if (!expect(text.find("\"ownership_gate\":") != std::string::npos &&
                        text.find("HG-1: ownership check") != std::string::npos &&
                        text.find("kernel32.dll!FailProbe returned 0x0 "
                                  "(GetLastError=0x5)") != std::string::npos,
                "the boot report must carry the failing API and error code") ||
        !expect(text.find("\"failed_dll_entry_api_calls\": [") != std::string::npos &&
                        text.find("\"module\":\"kernel32.dll\",\"function\":\"FailProbe\"") != std::string::npos &&
                        text.find("\"return\":\"0x0000000000000000\"") != std::string::npos,
                "the boot report must serialize the failed DllMain API name and return value") ||
        !expect(text.find("steam_api64.dll!0x0000000000001000") != std::string::npos,
                "the boot report must serialize the unsupported-instruction module RVA") ||
        !expect(text.find("\"ff\",\"15\",\"fa\",\"12\"") != std::string::npos,
                "the boot report must serialize the exact unsupported-instruction bytes")) {
        std::fprintf(stderr, "  report=\"%s\"\n", text.c_str());
        return 1;
    }

    rottr_guest_release(memory);
    std::printf("OK\n");
    return 0;
}
