#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace rottr {

// S27: the WinHTTP/WinINet host functions use the Android Java
// HttpURLConnection bridge. The hook is initialized on a Java thread after
// JNI_OnLoad-style startup, because FindClass from a native worker cannot see
// application classes. Nothing here fabricates a server response.
bool httpBridgeInitialize(void* jniEnv);
bool httpBridgeAvailable();
int httpBridgeLastError();

long long httpBridgeOpen(const std::string& userAgent, int accessType,
                         const std::string& proxy,
                         const std::string& proxyBypass, int flags);
long long httpBridgeConnect(long long session, const std::string& serverName,
                            int port);
long long httpBridgeOpenUrl(long long session, const std::string& url,
                            int flags);
long long httpBridgeOpenRequest(long long connect, const std::string& verb,
                                const std::string& objectName,
                                const std::string& version,
                                const std::string& referrer,
                                const std::vector<std::string>& acceptTypes,
                                int flags);
bool httpBridgeSendRequest(long long request, const std::string& headers,
                           const std::vector<uint8_t>& body);
bool httpBridgeReceiveResponse(long long request);
bool httpBridgeQueryDataAvailable(long long request, uint32_t& available);
int httpBridgeReadData(long long request, void* buffer, size_t length);
bool httpBridgeQueryHeaders(long long request, int infoLevel,
                            const std::string& name, std::string& value);
bool httpBridgeCloseHandle(long long handle);

// Test-only: an in-process fake HTTP backend. Production Android uses
// HttpURLConnection via JNI; this is installed only by host-side tests so the
// data path (open, connect, request, send, read, close) can be exercised
// without the Java bridge. An unset backend leaves every call failing with a
// documented network error.
struct FakeHttpBackend {
    std::function<long long(std::string, int, std::string, std::string, int)> open;
    std::function<long long(long long, std::string, int)> connect;
    std::function<long long(long long, std::string, int)> openUrl;
    std::function<long long(long long, std::string, std::string, std::string,
                            std::string, std::vector<std::string>, int)>
        openRequest;
    std::function<bool(long long, std::string, std::vector<uint8_t>)> sendRequest;
    std::function<bool(long long)> receiveResponse;
    std::function<bool(long long, uint32_t&)> queryDataAvailable;
    std::function<int(long long, void*, size_t)> readData;
    std::function<bool(long long, int, std::string, std::string&)> queryHeaders;
    std::function<bool(long long)> closeHandle;
};

// Installs or clears the test-only fake backend. Returns whether a backend is
// currently installed.
void httpBridgeSetFakeBackend(const FakeHttpBackend& backend);
void httpBridgeClearFakeBackend();
bool httpBridgeHasFakeBackend();

}  // namespace rottr
