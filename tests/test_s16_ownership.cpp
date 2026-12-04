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
    builder.raw(0x200, {0x31, 0xc0, 0xc3});
    return builder.build();
}

}  // namespace

int main() {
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

    if (!expect(registry.callEntryPoints(cpu, guest),
                "DllMain failure in an ownership module must not stop boot"))
        return 1;

    const std::string line = rottr::ownershipGateLine();
    if (!expect(line.find("HG-1: ownership check could not be satisfied "
                          "legitimately (steam_api64.dll: DllMain returned FALSE "
                          "for DLL_PROCESS_ATTACH)") != std::string::npos,
                "the gate line must name the module and its actual DllMain result")) {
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
    if (!expect(session.finish(report), "write the boot report")) return 1;
    std::ifstream stream(session.reportPath());
    const std::string text((std::istreambuf_iterator<char>(stream)),
                           std::istreambuf_iterator<char>());
    if (!expect(text.find("\"ownership_gate\":") != std::string::npos &&
                        text.find("HG-1: ownership check") != std::string::npos,
                "the boot report must carry the HG-1 gate line")) {
        std::fprintf(stderr, "  report=\"%s\"\n", text.c_str());
        return 1;
    }

    rottr_guest_release(memory);
    std::printf("OK\n");
    return 0;
}
