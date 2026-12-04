// S33: the DXVK load probe must report the real loader state, and the boot
// report must carry that state as JSON instead of transient log text.
#include "rottr/boot_report.h"
#include "rottr/dxvk_probe.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <unistd.h>

namespace {

bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

std::string readFile(const std::string& path) {
    std::ifstream stream(path);
    return std::string((std::istreambuf_iterator<char>(stream)),
                       std::istreambuf_iterator<char>());
}

bool contains(const std::string& text, const char* needle) {
    return text.find(needle) != std::string::npos;
}

}  // namespace

int main() {
    // 1. The loader probe never claims a library it cannot see.
    const rottr::DxvkLibraryProbe probe = rottr::probeDxvkLibraries();
#if defined(ROTTR_HAVE_DXVK)
    if (!expect(probe.builtIn, "a DXVK build must report built_in")) return 1;
    if (!expect(probe.d3d11Loaded, "D3D11 must be mapped in a DXVK build")) return 1;
    if (!expect(probe.dxgiLoaded, "DXGI must be mapped in a DXVK build")) return 1;
    if (!expect(!probe.d3d11Path.empty(), "D3D11 library path must be reported"))
        return 1;
#else
    if (!expect(!probe.builtIn, "a host build without DXVK must report built_in=false"))
        return 1;
    if (!expect(!probe.d3d11Loaded && !probe.dxgiLoaded,
                "an absent library must stay not-loaded"))
        return 1;
    if (!expect(!probe.detail.empty(), "an absent library must explain itself"))
        return 1;
#endif
    std::printf("probe: built_in=%d d3d11=%d dxgi=%d detail=\"%s\"\n",
                probe.builtIn ? 1 : 0, probe.d3d11Loaded ? 1 : 0,
                probe.dxgiLoaded ? 1 : 0, probe.detail.c_str());
#if !defined(ROTTR_HAVE_DXVK)
    const rottr::DxvkDeviceCreationProbe deviceProbe =
            rottr::probeDxvkDeviceCreation();
    if (!expect(!deviceProbe.attempted && !deviceProbe.succeeded &&
                        !deviceProbe.detail.empty(),
                "a host build without DXVK must not claim a D3D11 device attempt"))
        return 1;
#endif

    // 2. Probe state and probe log lines reach the report as JSON.
    const char* root = std::getenv("ROTTR_TEST_TMP");
    const std::string directory =
            std::string(root ? root : "/tmp") + "/rottr_s33_probe";
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
    std::filesystem::create_directories(directory, ignored);

    rottr::recordDxvkLibraryProbe(probe);
    rottr::logDxvkDeviceCreationStart();
    rottr::logDxvkDeviceCreationResult(true, 0);

    rottr::BootReportSession session(directory);
    if (!expect(session.ready(), session.error().c_str())) return 1;
    std::FILE* unimplementedLog = std::tmpfile();
    const int savedStderr = dup(STDERR_FILENO);
    if (!expect(unimplementedLog != nullptr && savedStderr >= 0,
                "capture the unimplemented API log"))
        return 1;
    if (!expect(dup2(fileno(unimplementedLog), STDERR_FILENO) >= 0,
                "redirect the unimplemented API log"))
        return 1;
    rottr::rottrUnimplemented("test.dll", "missing_api");
    rottr::rottrUnimplemented("test.dll", "missing_api");
    rottr::rottrUnimplemented("other.dll", "other_api");
    std::fflush(stderr);
    if (!expect(dup2(savedStderr, STDERR_FILENO) >= 0,
                "restore stderr after unimplemented API calls"))
        return 1;
    close(savedStderr);
    std::rewind(unimplementedLog);
    std::string unimplementedText;
    char logLine[128];
    while (std::fgets(logLine, sizeof(logLine), unimplementedLog) != nullptr)
        unimplementedText += logLine;
    std::fclose(unimplementedLog);
    if (!expect(unimplementedText ==
                        "UNIMPL test.dll!missing_api\n"
                        "UNIMPL other.dll!other_api\n",
                "UNIMPL calls must be logged once each on separate lines")) {
        std::fprintf(stderr, "  log=\"%s\"\n", unimplementedText.c_str());
        return 1;
    }
    rottr::BootReportData report;
    report.stopReason = "test";
    if (!expect(session.finish(report), "write the boot report")) return 1;

    const std::string text = readFile(session.reportPath());
    if (!expect(!text.empty() && text.front() == '{',
                "the report must start as JSON, not probe text")) {
        std::fprintf(stderr, "  report=\"%s\"\n", text.c_str());
        return 1;
    }
    if (!expect(!contains(text, "DXVK_PROBE:"),
                "probe lines must not be written raw into the JSON file")) {
        std::fprintf(stderr, "  report=\"%s\"\n", text.c_str());
        return 1;
    }
    if (!expect(contains(text, "\"dxvk\":") &&
                        contains(text, "\"library_probe_recorded\": true") &&
                        contains(text, "\"d3d11_error\":") &&
                        contains(text, "\"dxgi_error\":"),
                "the report must carry library paths, errors and the probe result")) {
        std::fprintf(stderr, "  report=\"%s\"\n", text.c_str());
        return 1;
    }
    if (!expect(contains(text, "\"device_creation_attempted\": true") &&
                        contains(text, "\"device_creation_succeeded\": true") &&
                        contains(text, "\"device_creation_hr\": "
                                       "\"0x0000000000000000\""),
                "a successful device creation must be reported with hr=0"))
        return 1;
    if (!expect(contains(text, "\"probe_log\":") &&
                        contains(text, "DXVK libraries:") &&
                        contains(text, "D3D11 device creation SUCCEEDED"),
                "the probe log must keep the load and creation lines"))
        return 1;
    if (!expect(contains(text,
                         "\"unimplemented_called\": [\"test.dll!missing_api\","
                         "\"other.dll!other_api\"]"),
                "the report must record each called UNIMPL function only once")) {
        std::fprintf(stderr, "  report=\"%s\"\n", text.c_str());
        return 1;
    }

    // 3. A later failure replaces the recorded outcome instead of keeping the
    //    earlier success.
    rottr::logDxvkDeviceCreationResult(false, 0x8007000Eu);
    const std::string failedDirectory = directory + "_failed";
    std::filesystem::remove_all(failedDirectory, ignored);
    std::filesystem::create_directories(failedDirectory, ignored);
    rottr::BootReportSession failedSession(failedDirectory);
    if (!expect(failedSession.ready(), failedSession.error().c_str())) return 1;
    if (!expect(failedSession.finish(report), "write the failed boot report"))
        return 1;
    const std::string failed = readFile(failedSession.reportPath());
    if (!expect(contains(failed, "\"device_creation_succeeded\": false") &&
                        contains(failed, "\"device_creation_hr\": "
                                         "\"0x000000008007000e\""),
                "a failed device creation must be reported with its HRESULT")) {
        std::fprintf(stderr, "  report=\"%s\"\n", failed.c_str());
        return 1;
    }
    if (!expect(failed.back() == '}' || failed.back() == '\n',
                "the report must be closed JSON"))
        return 1;

    std::printf("OK\n");
    return 0;
}
