// Roadmap step S27: WinHTTP/WinINet data path through a fake in-process bridge.
// Pass: with a fake backend installed, open/connect/request/send/receive/read/
// query-headers/close all succeed and the bridge sees the expected calls;
// without the bridge (Android HttpURLConnection unavailable on host) every call
// fails with a documented network error instead of fabricating a response.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "rottr/http_bridge.h"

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
uint64_t host_WinHttpReceiveResponse(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_WinHttpCloseHandle(uint64_t, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_GetLastError(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t);
}  // namespace rottr
}

namespace {

constexpr uint32_t kErrorInternetInvalidHandle = 12018u;
constexpr uint32_t kErrorInternetCannotConnect = 12029u;

bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

}  // namespace

namespace {

struct CallLog {
    std::vector<std::string> calls;
    long long nextHandle = 0x1000ull;
    std::string response = "OK-body";
    size_t readPos = 0;
};

}  // namespace

int main() {
    int failures = 0;

    // --- Without any bridge: every call must fail documented, never success. ---
    rottr::httpBridgeClearFakeBackend();
    if (!expect(rottr::host_WinHttpOpen(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                    rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kErrorInternetCannotConnect,
                "bridge-unavailable WinHttpOpen must fail"))
        ++failures;
    if (!expect(rottr::host_WinHttpCloseHandle(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                    rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kErrorInternetInvalidHandle,
                "bridge-unavailable WinHttpCloseHandle must fail"))
        ++failures;
    if (!expect(rottr::host_WinHttpSendRequest(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                    rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kErrorInternetCannotConnect,
                "bridge-unavailable WinHttpSendRequest must fail"))
        ++failures;

    // --- Fake backend: full data path succeeds. ---
    CallLog log;
    rottr::FakeHttpBackend backend;
    backend.open = [&](std::string, int, std::string, std::string, int) {
        log.calls.push_back("open");
        return log.nextHandle++;
    };
    backend.connect = [&](long long, std::string, int) {
        log.calls.push_back("connect");
        return log.nextHandle++;
    };
    backend.openUrl = [&](long long, std::string, int) {
        log.calls.push_back("openUrl");
        return log.nextHandle++;
    };
    backend.openRequest = [&](long long, std::string, std::string, std::string,
                              std::string, std::vector<std::string>, int) {
        log.calls.push_back("openRequest");
        return log.nextHandle++;
    };
    backend.sendRequest = [&](long long, std::string, std::vector<uint8_t>) {
        log.calls.push_back("sendRequest");
        return true;
    };
    backend.receiveResponse = [&](long long) {
        log.calls.push_back("receiveResponse");
        return true;
    };
    backend.queryDataAvailable = [&](long long, uint32_t& available) {
        log.calls.push_back("queryDataAvailable");
        available = static_cast<uint32_t>(log.response.size());
        return true;
    };
    backend.readData = [&](long long, void* buffer, size_t length) {
        log.calls.push_back("readData");
        size_t remaining = log.response.size() - log.readPos;
        size_t count = std::min(length, remaining);
        if (count > 0) {
            std::memcpy(buffer, log.response.data() + log.readPos, count);
            log.readPos += count;
        }
        return static_cast<int>(count);
    };
    backend.queryHeaders = [&](long long, int, std::string, std::string& value) {
        log.calls.push_back("queryHeaders");
        value = "200";
        return true;
    };
    backend.closeHandle = [&](long long) {
        log.calls.push_back("closeHandle");
        return true;
    };
    rottr::httpBridgeSetFakeBackend(backend);

    if (!expect(rottr::httpBridgeHasFakeBackend(), "fake backend installed"))
        ++failures;

    // Bridge level.
    uint32_t available = 0;
    if (!expect(rottr::httpBridgeOpen("ua", 0, "", "", 0) != 0, "bridge open"))
        ++failures;
    if (!expect(rottr::httpBridgeConnect(1, "example.com", 443) != 0,
                "bridge connect"))
        ++failures;
    if (!expect(rottr::httpBridgeOpenUrl(1, "https://example.com/", 0) != 0,
                "bridge openUrl"))
        ++failures;
    if (!expect(rottr::httpBridgeOpenRequest(2, "GET", "/", "1.1", "", {}, 0) != 0,
                "bridge openRequest"))
        ++failures;
    uint8_t readBuf[16] = {};
    if (!expect(rottr::httpBridgeSendRequest(3, "X-Test: 1", {}) == true,
                "bridge sendRequest"))
        ++failures;
    if (!expect(rottr::httpBridgeReceiveResponse(3) == true,
                "bridge receiveResponse"))
        ++failures;
    if (!expect(rottr::httpBridgeQueryDataAvailable(3, available) == true &&
                    available == log.response.size(),
                "bridge queryDataAvailable"))
        ++failures;
    if (!expect(rottr::httpBridgeReadData(3, readBuf, sizeof(readBuf)) > 0,
                "bridge readData"))
        ++failures;
    std::string headersOut;
    if (!expect(rottr::httpBridgeQueryHeaders(3, 19, "", headersOut) == true &&
                    headersOut == "200",
                "bridge queryHeaders"))
        ++failures;
    if (!expect(rottr::httpBridgeCloseHandle(3) == true, "bridge closeHandle"))
        ++failures;

    // Host thin layer (functions that do not write to guest memory).
    if (!expect(rottr::host_WinHttpOpen(0, 0, 0, 0, 0, 0, 0, 0) != 0,
                "host WinHttpOpen"))
        ++failures;
    if (!expect(rottr::host_WinHttpOpenRequest(1, 0, 0, 0, 0, 0, 0, 0) != 0,
                "host WinHttpOpenRequest"))
        ++failures;
    if (!expect(rottr::host_WinHttpSendRequest(1, 0, 0, 0, 0, 0, 0, 0) == 1,
                "host WinHttpSendRequest"))
        ++failures;
    if (!expect(rottr::host_WinHttpReceiveResponse(1, 0, 0, 0, 0, 0, 0, 0) == 1,
                "host WinHttpReceiveResponse"))
        ++failures;
    if (!expect(rottr::host_WinHttpCloseHandle(1, 0, 0, 0, 0, 0, 0, 0) == 1,
                "host WinHttpCloseHandle"))
        ++failures;

    // Expected call sequence observed by the bridge.
    const std::vector<std::string> expected = {
        "open", "connect", "openUrl", "openRequest", "sendRequest",
        "receiveResponse", "queryDataAvailable", "readData", "queryHeaders",
        "closeHandle", "open", "openRequest", "sendRequest",
        "receiveResponse", "closeHandle",
    };
    if (!expect(log.calls == expected, "bridge saw expected call sequence")) {
        std::fprintf(stderr, "  got %zu calls\n", log.calls.size());
        for (size_t i = 0; i < log.calls.size(); ++i)
            std::fprintf(stderr, "  %zu: %s\n", i, log.calls[i].c_str());
        ++failures;
    }

    rottr::httpBridgeClearFakeBackend();
    if (!expect(!rottr::httpBridgeHasFakeBackend(), "fake backend cleared"))
        ++failures;

    if (failures != 0) {
        std::fprintf(stderr, "FAIL: %d checks failed\n", failures);
        return 1;
    }
    std::printf("s27: fake-bridge data path succeeds; bridge unavailable fails\n");
    return 0;
}
