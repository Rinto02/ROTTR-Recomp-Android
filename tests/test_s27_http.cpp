// Roadmap step S27: WinHTTP/WinINet/MSWSok offline behavior.
// Pass: network calls without the Android HttpURLConnection bridge fail with
// documented Windows errors instead of fabricating responses or hanging.
#include <cstdint>
#include <cstdio>

extern "C" {
namespace rottr {
uint64_t host_WinHttpOpen(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t);
uint64_t host_WinHttpConnect(uint64_t, uint64_t, uint64_t, uint64_t,
                             uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_WinHttpOpenRequest(uint64_t, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_WinHttpSendRequest(uint64_t, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_WinHttpQueryDataAvailable(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_WinHttpCloseHandle(uint64_t, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_InternetOpenA(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                            uint64_t, uint64_t, uint64_t);
uint64_t host_TransmitFile(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t);
uint64_t host_GetLastError(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t);
}  // namespace rottr
}

namespace {
constexpr uint32_t kErrorCallNotImplemented = 120u;
constexpr uint32_t kErrorInternetInvalidUrl = 12005u;
constexpr uint32_t kErrorInternetInvalidParameter = 87u;
constexpr uint32_t kErrorInternetInvalidHandle = 12018u;
constexpr uint32_t kErrorInternetCannotConnect = 12029u;

bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}
}  // namespace

int main() {
    int failures = 0;

    if (!expect(rottr::host_WinHttpOpen(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                    rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kErrorInternetCannotConnect,
                "WinHttpOpen must fail offline"))
        ++failures;

    if (!expect(rottr::host_WinHttpConnect(1, 0, 80, 0, 0, 0, 0, 0) == 0 &&
                    rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kErrorInternetInvalidUrl,
                "WinHttpConnect must fail with invalid URL offline"))
        ++failures;

    if (!expect(rottr::host_WinHttpOpenRequest(1, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                    rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kErrorInternetCannotConnect,
                "WinHttpOpenRequest must fail offline"))
        ++failures;

    if (!expect(rottr::host_WinHttpSendRequest(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                    rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kErrorInternetCannotConnect,
                "WinHttpSendRequest must fail offline"))
        ++failures;

    if (!expect(rottr::host_WinHttpQueryDataAvailable(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                    rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kErrorInternetInvalidParameter,
                "WinHttpQueryDataAvailable must reject null output"))
        ++failures;

    if (!expect(rottr::host_WinHttpCloseHandle(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                    rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kErrorInternetInvalidHandle,
                "WinHttpCloseHandle must fail on invalid handle"))
        ++failures;

    if (!expect(rottr::host_InternetOpenA(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                    rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kErrorInternetCannotConnect,
                "InternetOpenA must fail offline"))
        ++failures;

    if (!expect(rottr::host_TransmitFile(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                    rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kErrorCallNotImplemented,
                "TransmitFile must be explicitly unimplemented"))
        ++failures;

    if (failures != 0) {
        std::fprintf(stderr, "FAIL: %d checks failed\n", failures);
        return 1;
    }
    std::printf("s27: offline WinHTTP/WinINet/MSWSok calls fail documented\n");
    return 0;
}
