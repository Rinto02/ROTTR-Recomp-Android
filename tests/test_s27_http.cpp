// Roadmap step S27: WinHTTP/WinINet/MSWSok offline behavior.
// Pass: network calls without the Android HttpURLConnection bridge fail with
// documented Windows errors instead of fabricating responses or hanging.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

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
uint64_t host_WSARecvEx(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                        uint64_t, uint64_t, uint64_t);
uint64_t host_WSAGetLastError(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t);
uint64_t host_GetLastError(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t);
uint64_t host_SetLastError(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t);
}  // namespace rottr
}

namespace {
constexpr uint32_t kErrorInternetInvalidUrl = 12005u;
constexpr uint32_t kErrorInternetInvalidParameter = 87u;
constexpr uint32_t kErrorInternetInvalidHandle = 12018u;
constexpr uint32_t kErrorInternetCannotConnect = 12029u;
constexpr uint32_t kWsaEnotsock = 10038u;
constexpr uint32_t kWsaEfault = 10014u;
constexpr uint32_t kWsaEinval = 10022u;
constexpr uint32_t kWsaEopnotsupp = 10045u;
constexpr uint32_t kMsgPartial = 0x8000u;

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

    uint32_t recvFlags = 0xdeadbeefu;
    if (!expect(rottr::host_WSARecvEx(
                        ~0ULL, 0, 0, reinterpret_cast<uint64_t>(&recvFlags), 0,
                        0, 0, 0) == ~0ULL &&
                    rottr::host_WSAGetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kWsaEnotsock &&
                    recvFlags == 0,
                "WSARecvEx must report invalid sockets through WSAGetLastError"))
        ++failures;
    if (!expect(rottr::host_WSARecvEx(0, 0, 1, 0, 0, 0, 0, 0) == ~0ULL &&
                    rottr::host_WSAGetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kWsaEfault,
                "WSARecvEx must reject a null buffer or flags pointer"))
        ++failures;
    char oneByte = 0;
    if (!expect(rottr::host_WSARecvEx(
                        0, reinterpret_cast<uint64_t>(&oneByte), 1,
                        reinterpret_cast<uint64_t>(&recvFlags), 0, 0, 0, 0) ==
                        ~0ULL &&
                    rottr::host_WSAGetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kWsaEnotsock,
                "WSARecvEx must map an ordinary non-socket descriptor"))
        ++failures;

    const int receiver = ::socket(AF_INET, SOCK_DGRAM, 0);
    const int sender = ::socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in localAddress{};
    localAddress.sin_family = AF_INET;
    localAddress.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const bool bound = receiver >= 0 &&
                       ::bind(receiver, reinterpret_cast<sockaddr*>(&localAddress),
                              sizeof(localAddress)) == 0;
    socklen_t localAddressLength = sizeof(localAddress);
    const bool addressReady =
            bound && ::getsockname(receiver,
                                   reinterpret_cast<sockaddr*>(&localAddress),
                                   &localAddressLength) == 0;
    constexpr char datagram[] = "packet";
    const bool sent =
            sender >= 0 && addressReady &&
            ::sendto(sender, datagram, sizeof(datagram), 0,
                     reinterpret_cast<sockaddr*>(&localAddress),
                     sizeof(localAddress)) == static_cast<ssize_t>(sizeof(datagram));
    char shortBuffer[2] = {};
    recvFlags = 0;
    const uint64_t received =
            addressReady && sent
                    ? rottr::host_WSARecvEx(
                              static_cast<uint64_t>(receiver),
                              reinterpret_cast<uint64_t>(shortBuffer),
                              sizeof(shortBuffer),
                              reinterpret_cast<uint64_t>(&recvFlags), 0, 0, 0, 0)
                    : ~0ULL;
    if (!expect(addressReady && sent && received == sizeof(shortBuffer) &&
                    recvFlags == kMsgPartial &&
                    std::memcmp(shortBuffer, datagram, sizeof(shortBuffer)) == 0,
                "WSARecvEx must report truncated datagrams with MSG_PARTIAL")) {
        ++failures;
    }
    if (receiver >= 0) ::close(receiver);
    if (sender >= 0) ::close(sender);

    int streamSockets[2] = {-1, -1};
    const bool streamReady =
            ::socketpair(AF_UNIX, SOCK_STREAM, 0, streamSockets) == 0;
    constexpr char streamData[] = "stream";
    const bool streamSent =
            streamReady &&
            ::send(streamSockets[1], streamData, sizeof(streamData), 0) ==
                    static_cast<ssize_t>(sizeof(streamData));
    char streamBuffer[sizeof(streamData)] = {};
    recvFlags = 0xffffffffu;
    const uint64_t streamReceived =
            streamSent
                    ? rottr::host_WSARecvEx(
                              static_cast<uint64_t>(streamSockets[0]),
                              reinterpret_cast<uint64_t>(streamBuffer),
                              sizeof(streamBuffer),
                              reinterpret_cast<uint64_t>(&recvFlags), 0, 0, 0, 0)
                    : ~0ULL;
    if (!expect(streamReady && streamSent &&
                    streamReceived == sizeof(streamData) && recvFlags == 0 &&
                    std::memcmp(streamBuffer, streamData, sizeof(streamData)) == 0,
                "WSARecvEx must receive stream data without MSG_PARTIAL"))
        ++failures;
    if (streamReady &&
        !expect(rottr::host_WSARecvEx(
                            static_cast<uint64_t>(streamSockets[0]),
                            reinterpret_cast<uint64_t>(streamBuffer), 0,
                            reinterpret_cast<uint64_t>(&recvFlags), 0, 0, 0, 0) ==
                        ~0ULL &&
                    rottr::host_WSAGetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kWsaEinval,
                "WSARecvEx must reject zero-length stream receives"))
        ++failures;
    if (streamReady) {
        ::close(streamSockets[0]);
        ::close(streamSockets[1]);
    }

    rottr::host_SetLastError(2468, 0, 0, 0, 0, 0, 0, 0);
    if (!expect(rottr::host_TransmitFile(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                    rottr::host_WSAGetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kWsaEopnotsupp &&
                    rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 2468,
                "TransmitFile must fail through Winsock without altering Win32 error"))
        ++failures;

    if (failures != 0) {
        std::fprintf(stderr, "FAIL: %d checks failed\n", failures);
        return 1;
    }
    std::printf("s27: offline WinHTTP/WinINet/MSWSok calls fail documented\n");
    return 0;
}
