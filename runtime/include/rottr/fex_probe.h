#pragma once

// S32: runtime probe for an external FEXCore core.
//
// The CPU backend interface (x64_cpu_backend.h) is build-time selected. This
// probe answers a different, honest question at run time: is a FEXCore shared
// library present in this process, and is this build linked against the
// adapter? On the phone the answer goes into the boot report so a "FEXCore is
// slow" claim can be checked against what actually ran.
//
// The probe never claims a core is usable: finding the library only means it
// can be loaded, not that guest memory is registered or thread state is
// bridged.

#include <string>

namespace rottr {

struct FexCoreProbe {
    bool libraryFound = false;  // dlopen succeeded
    std::string libraryPath;    // resolved path ("" when not found)
    std::string detail;         // loader error or the reason it is unusable
};

// Looks for a FEXCore library: ROTTR_FEXCORE_PATH, then the usual sonames.
FexCoreProbe probeFexCore();

// One boot-report line naming the active CPU backend and the probe result:
// "S32: CPU backend=x64_exec executor external=no fexcore_library=none ..."
void logFexProbe();

}  // namespace rottr
