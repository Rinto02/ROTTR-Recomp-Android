// S32: runtime probe for an external FEXCore core.
//
// Reports whether a FEXCore library can be loaded and whether this build was
// compiled with the adapter (ROTTR_CPU_BACKEND=fex). It does not run guest
// code and never reports a core as active unless the dispatcher really is
// forwarding to it.
#include "rottr/fex_probe.h"

#include "rottr/boot_report.h"
#include "rottr/x64_cpu_backend.h"

#include <cstdlib>
#include <dlfcn.h>
#include <string>

namespace rottr {

namespace {

// FEXCore ships as libFEXCore.so; the Android build may rename it.
const char* const kCandidateLibraries[] = {
    "libFEXCore.so",
    "libfexcore.so",
    "libFEXCore.so.1",
};

}  // namespace

FexCoreProbe probeFexCore() {
    FexCoreProbe probe;
    std::string loaderError;

    std::string override;
    if (const char* configured = std::getenv("ROTTR_FEXCORE_PATH"))
        override = configured;

    for (const char* candidate : kCandidateLibraries) {
        const std::string path = candidate;
        void* handle = ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (handle == nullptr) {
            const char* error = ::dlerror();
            if (error != nullptr) loaderError = error;
            continue;
        }
        probe.libraryFound = true;
        probe.libraryPath = path;
        ::dlclose(handle);
        break;
    }

    if (!probe.libraryFound && !override.empty()) {
        void* handle = ::dlopen(override.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (handle != nullptr) {
            probe.libraryFound = true;
            probe.libraryPath = override;
            ::dlclose(handle);
        } else {
            const char* error = ::dlerror();
            if (error != nullptr) loaderError = error;
        }
    }

    if (!probe.libraryFound) {
        probe.detail = loaderError.empty() ? "no FEXCore library found"
                                           : loaderError;
        return probe;
    }
    if (!hasExternalCpuBackend()) {
        probe.detail = "library loaded but this build has no FEXCore adapter "
                       "(build with ROTTR_CPU_BACKEND=fex)";
        return probe;
    }
    probe.detail = "adapter linked; guest memory registration is not "
                   "implemented, so the adapter refuses to run";
    return probe;
}

void logFexProbe() {
#ifdef ROTTR_BUILD_SHA
    logBootReport("BUILD: commit " ROTTR_BUILD_SHA);
#endif
    const FexCoreProbe probe = probeFexCore();
    std::string line = "S32: CPU backend=";
    line += cpuBackendName(activeCpuBackend());
    line += hasExternalCpuBackend() ? " external=yes" : " external=no";
    line += " fexcore_library=";
    line += probe.libraryFound ? probe.libraryPath : "none";
    if (!probe.detail.empty()) {
        line += " detail=\"";
        line += probe.detail;
        line += "\"";
    }
    logBootReport(line.c_str());
}

}  // namespace rottr
