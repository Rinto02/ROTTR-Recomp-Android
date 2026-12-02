#include "rottr/x64_bridge.h"
#include "rottr/win32_host.h"

#include <cstdio>

namespace {
bool expect(bool c, const char* m) { if (!c) std::fprintf(stderr, "FAIL: %s\n", m); return c; }
}

int main() {
    rottr::ensureHostModulesRegistered();
    const char* names[] = {"GetUserNameA", "GetUserNameW", "OpenProcessToken",
        "GetTokenInformation", "LookupAccountSidA", "LookupAccountSidW",
        "CryptAcquireContextA", "CryptAcquireContextW", "CryptGenRandom",
        "CryptReleaseContext", "RegisterEventSourceA", "RegisterEventSourceW",
        "ReportEventA", "ReportEventW", "DeregisterEventSource",
        "RegOpenKeyExW", "RegQueryValueExW"};
    for (const char* n : names) {
        if (!expect(rottr::resolveHostExport("advapi32.dll", n, 0, false) != 0,
                    n)) return 1;
    }
    // GetUserNameA must also resolve (moved/added to advapi32).
    std::puts("OK");
    return 0;
}
