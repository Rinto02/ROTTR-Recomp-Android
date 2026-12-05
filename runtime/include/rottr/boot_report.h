#pragma once

#include "rottr/dxvk_probe.h"
#include "rottr/pe_loader.h"
#include "rottr/x64_bridge.h"
#include "rottr/x64_runtime.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <signal.h>
#include <string>
#include <vector>

namespace rottr {

struct BootReportModule {
    std::string name;
    uint64_t base = 0;
    uint64_t size = 0;
};

struct BootReportData {
    std::string stopReason = "startup_failed";
    std::string detail;
    bool hasGuestState = false;
    rottr_cpu cpu{};
    uint64_t instructionsExecuted = 0;
    bool hasExitCode = false;
    uint32_t exitCode = 0;
    uint64_t faultAddress = 0;
    std::string ripModuleRva;
    // A1: the last 32 guest RIPs of the stopped thread as module!rva (or
    // unmapped_guest!<rip>), oldest first. A jump into garbage then shows in the
    // boot report which code made the jump.
    std::vector<std::string> recentGuestRips;
    std::array<uint8_t, 15> opcodeBytes{};
    size_t opcodeByteCount = 0;
    std::vector<std::string> unresolvedImportsHit;
    std::vector<std::string> unimplementedCalled;
    std::vector<ApiCallRecord> failedDllEntryApiCalls;
    std::vector<BootReportModule> modules;
    std::string vulkanState = "not sampled";
    // S16: HG-1 line when the Steam/EOS ownership check cannot run. Never
    // filled by bypassing the check; only by reporting that it is unavailable.
    std::string ownershipGate;
};

// S16: true for the modules that implement the Steam or Epic ownership check.
bool isOwnershipCheckModule(const std::string& moduleName);
// Records the HG-1 line once, naming the module and why it could not run.
void noteOwnershipGateUnavailable(const std::string& moduleName,
                                  const std::string& reason);
// The recorded HG-1 line, or an empty string when the gate was not reached.
std::string ownershipGateLine();

void captureBootReportGuestState(BootReportData& report,
                                 const rottr_cpu& cpu,
                                 const X64GuestMemory& memory,
                                 const PeModuleRegistry& modules);
void captureFailedDllEntryApiCalls(BootReportData& report);
void updateBootReportInstructionCount(uint64_t executed);
void updateBootReportVulkanState(bool initialized, uint64_t presentedFrames);
void logBootReport(const char* message);
void rottrUnimplemented(const char* dll, const char* fn);

// S33: DXVK load probe lines (kept in the boot report's probe_log section).
// Records the loader result once; later calls replace it with current data.
void recordDxvkLibraryProbe(const DxvkLibraryProbe& probe);
// Records the D3D11 device-creation attempt and its HRESULT.
void recordDxvkDeviceCreation(bool success, uint32_t hr);
void logDxvkLoadStart();
void logDxvkRendererInitResult(bool success);
void logDxvkSwapchainCreationStart();
void logDxvkSwapchainCreationResult(bool success);
void logDxvkDeviceCreationStart();
void logDxvkDeviceCreationResult(bool success, uint32_t hr);
void logDxvkProbeComplete();

class BootReportSession {
public:
    explicit BootReportSession(const std::string& directory);
    ~BootReportSession();

    BootReportSession(const BootReportSession&) = delete;
    BootReportSession& operator=(const BootReportSession&) = delete;

    bool ready() const { return reportFd_ >= 0; }
    const std::string& error() const { return error_; }
    const std::string& reportPath() const { return reportPath_; }
    bool finish(const BootReportData& report);
    void beginGuestExecution(const rottr_cpu& cpu,
                             const X64GuestMemory& memory,
                             const PeModuleRegistry& modules);
    void endGuestExecution();

private:
    void closeSession();

    int reportFd_ = -1;
    int actionsFd_ = -1;
    std::string reportPath_;
    std::string error_;
    bool written_ = false;
    bool handlersInstalled_ = false;
    bool oldSignalStackSaved_ = false;
    size_t installedSignalCount_ = 0;
    struct sigaction oldActions_[4]{};
    stack_t oldSignalStack_{};
};

}  // namespace rottr
