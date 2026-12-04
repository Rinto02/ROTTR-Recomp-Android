// Roadmap step 44: Add the network and system APIs the game calls.
// Pass: offline calls return documented errors without hanging.
#include <array>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>

extern "C" {
namespace rottr {
uint64_t host_WSAStartup(uint64_t version, uint64_t data, uint64_t, uint64_t,
                         uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_WSACleanup(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                         uint64_t, uint64_t);
uint64_t host_WSAGetLastError(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t);
uint64_t host_WSASetLastError(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t);
uint64_t host_socket(uint64_t family, uint64_t type, uint64_t protocol, uint64_t,
                     uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_closesocket(uint64_t socket, uint64_t, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t);
uint64_t host_connect(uint64_t socket, uint64_t address, uint64_t length, uint64_t,
                      uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_WSAEventSelect(uint64_t socket, uint64_t event, uint64_t events,
                             uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_WSAEnumNetworkEvents(uint64_t socket, uint64_t event,
                                   uint64_t networkEvents, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t);
uint64_t host_WSAWaitForMultipleEvents(uint64_t count, uint64_t events,
                                       uint64_t waitAll, uint64_t timeout,
                                       uint64_t alertable, uint64_t, uint64_t,
                                       uint64_t);
uint64_t host_WSASend(uint64_t socket, uint64_t buffers, uint64_t count,
                      uint64_t sent, uint64_t flags, uint64_t overlapped,
                      uint64_t completion, uint64_t);
uint64_t host___WSAFDIsSet(uint64_t socket, uint64_t fdSet, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_select(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                     uint64_t, uint64_t);
uint64_t host_recv(uint64_t socket, uint64_t buffer, uint64_t length, uint64_t flags,
                   uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_getaddrinfo(uint64_t node, uint64_t service, uint64_t hints,
                          uint64_t result, uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_freeaddrinfo(uint64_t info, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t);
uint64_t host_htons(uint64_t value, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                    uint64_t, uint64_t);
uint64_t host_ntohs(uint64_t value, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                    uint64_t, uint64_t);
uint64_t host_inet_addr(uint64_t name, uint64_t, uint64_t, uint64_t, uint64_t,
                        uint64_t, uint64_t, uint64_t);
uint64_t host_GetSystemInfo(uint64_t info, uint64_t, uint64_t, uint64_t, uint64_t,
                            uint64_t, uint64_t, uint64_t);
uint64_t host_GetVersionExA(uint64_t version, uint64_t, uint64_t, uint64_t,
                            uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_VerSetConditionMask(uint64_t conditionMask, uint64_t typeMask,
                                 uint64_t condition, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t);
uint64_t host_VerifyVersionInfoW(uint64_t versionInfo, uint64_t typeMask,
                                 uint64_t conditionMask, uint64_t);
uint64_t host_VerifyVersionInfoA(uint64_t versionInfo, uint64_t typeMask,
                                 uint64_t conditionMask, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t);
uint64_t host_GetLastError(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t);
uint64_t host_SetLastError(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t);
uint64_t host_GetComputerNameA(uint64_t buffer, uint64_t size, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_GetSystemTime(uint64_t time, uint64_t, uint64_t, uint64_t, uint64_t,
                            uint64_t, uint64_t, uint64_t);
uint64_t host_GetDiskFreeSpaceExA(uint64_t path, uint64_t freeBytes, uint64_t total,
                                  uint64_t totalFree, uint64_t, uint64_t, uint64_t,
                                  uint64_t);
uint64_t host_GetSystemDirectoryA(uint64_t buffer, uint64_t size, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_GlobalMemoryStatusEx(uint64_t status, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_GlobalMemoryStatus(uint64_t status, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_GetSystemPowerStatus(uint64_t status, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t);
}  // namespace rottr
}

namespace {

constexpr uint64_t kInvalidSocket = ~0ULL;
constexpr uint32_t kWsaEnotconn = 10057;
constexpr uint32_t kWsaEnotsock = 10038;
constexpr uint32_t kWsaEfault = 10014;
constexpr uint32_t kWsaEopnotsupp = 10045;
constexpr uint32_t kWsaEconnrefused = 10061;
constexpr uint32_t kWsaEtimeout = 10060;
constexpr uint32_t kWsaEhostNotFound = 11001;

// Windows ADDRINFOA layout on x64.
struct WinAddrInfo {
    int32_t ai_flags;
    int32_t ai_family;
    int32_t ai_socktype;
    int32_t ai_protocol;
    size_t ai_addrlen;
    char* ai_canonname;
    void* ai_addr;
    WinAddrInfo* ai_next;
};

bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

}  // namespace

int main() {
    uint8_t wsaData[400] = {};
    if (!expect(rottr::host_WSAStartup(0x0202, reinterpret_cast<uint64_t>(wsaData),
                                       0, 0, 0, 0, 0, 0) == 0,
                "WSAStartup must succeed"))
        return 1;
    if (!expect(wsaData[0] == 0x02 && wsaData[1] == 0x02,
                "WSAStartup must report version 2.2"))
        return 1;

    rottr::host_SetLastError(1234, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_WSASetLastError(kWsaEopnotsupp, 0, 0, 0, 0, 0, 0, 0);
    if (!expect(rottr::host_WSAGetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kWsaEopnotsupp &&
                    rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 1234,
                "WSASetLastError must not overwrite Win32 last error"))
        return 1;

    const uint64_t socketHandle = rottr::host_socket(2, 1, 6, 0, 0, 0, 0, 0);
    if (!expect(socketHandle != kInvalidSocket, "socket(AF_INET, SOCK_STREAM) must succeed"))
        return 1;

    if (!expect(rottr::host_WSAEventSelect(socketHandle, 1, 1, 0, 0, 0, 0, 0) ==
                        kInvalidSocket &&
                    rottr::host_WSAGetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kWsaEopnotsupp,
                "unsupported WSAEventSelect must fail through Winsock"))
        return 1;

    uint8_t networkEvents[32];
    std::memset(networkEvents, 0xa5, sizeof(networkEvents));
    if (!expect(rottr::host_WSAEnumNetworkEvents(
                        socketHandle, 0, reinterpret_cast<uint64_t>(networkEvents),
                        0, 0, 0, 0, 0) == kInvalidSocket &&
                    rottr::host_WSAGetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kWsaEopnotsupp &&
                    std::all_of(networkEvents, networkEvents + sizeof(networkEvents),
                                [](uint8_t value) { return value == 0xa5; }),
                "unsupported WSAEnumNetworkEvents must not report empty success"))
        return 1;

    const uint64_t eventArray[] = {1};
    if (!expect(rottr::host_WSAWaitForMultipleEvents(
                        1, reinterpret_cast<uint64_t>(eventArray), 0, 0, 0, 0, 0,
                        0) == 0xffffffffULL &&
                    rottr::host_WSAGetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kWsaEopnotsupp,
                "unsupported WSAWaitForMultipleEvents must not report timeout"))
        return 1;

    struct WinFdSet {
        uint32_t count;
        uint64_t sockets[2];
    } fdSet{2, {socketHandle, 0x1234}};
    const uint64_t setContains =
            rottr::host___WSAFDIsSet(0x1234, reinterpret_cast<uint64_t>(&fdSet),
                                     0, 0, 0, 0, 0, 0);
    const uint64_t setExcludes =
            rottr::host___WSAFDIsSet(0x5678, reinterpret_cast<uint64_t>(&fdSet),
                                     0, 0, 0, 0, 0, 0);
    if (!expect(setContains == 1 && setExcludes == 0,
                "__WSAFDIsSet must test actual set membership")) {
        std::fprintf(stderr, "  membership results: %llu, %llu; count=%u\n",
                     static_cast<unsigned long long>(setContains),
                     static_cast<unsigned long long>(setExcludes), fdSet.count);
        return 1;
    }

    if (!expect(rottr::host_WSASend(socketHandle, 0, 0, 0, 0, 0, 0, 0) ==
                        kInvalidSocket &&
                    rottr::host_WSAGetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kWsaEfault &&
                    rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 1234,
                "WSASend with no buffers must set Winsock, not Win32, error"))
        return 1;
    if (!expect(rottr::host_WSASend(kInvalidSocket, 0x1000, 1, 0, 0, 0, 0, 0) ==
                        kInvalidSocket &&
                    rottr::host_WSAGetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kWsaEnotsock &&
                    rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 1234,
                "WSASend on an invalid socket must report WSAENOTSOCK"))
        return 1;
    if (!expect(rottr::host_select(0, 0, 0, 0, 0, 0, 0, 0) == kInvalidSocket &&
                    rottr::host_WSAGetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kWsaEopnotsupp,
                "unsupported select must set Winsock last error"))
        return 1;

    // ---- recv on an unconnected socket returns WSAENOTCONN, not fake data ----
    char buffer[8] = {};
    if (!expect(rottr::host_recv(socketHandle, reinterpret_cast<uint64_t>(buffer), 4,
                                 0, 0, 0, 0, 0) == kInvalidSocket &&
                    rottr::host_WSAGetLastError(0, 0, 0, 0, 0, 0, 0, 0) ==
                        kWsaEnotconn,
                "recv on an unconnected socket must fail with WSAENOTCONN"))
        return 1;

    // ---- Offline connect fails quickly with a documented error ----
    uint8_t address[16] = {};
    const uint16_t family = 2;
    const uint16_t port = static_cast<uint16_t>(
        rottr::host_htons(1, 0, 0, 0, 0, 0, 0, 0));
    const uint32_t loopback = static_cast<uint32_t>(
        rottr::host_inet_addr(reinterpret_cast<uint64_t>("127.0.0.1"), 0, 0, 0, 0,
                              0, 0, 0));
    std::memcpy(address + 0, &family, 2);
    std::memcpy(address + 2, &port, 2);
    std::memcpy(address + 4, &loopback, 4);
    const auto start = std::chrono::steady_clock::now();
    const uint64_t connectResult = rottr::host_connect(
        socketHandle, reinterpret_cast<uint64_t>(address), sizeof(address), 0, 0, 0,
        0, 0);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - start)
                             .count();
    const uint64_t connectError =
        rottr::host_WSAGetLastError(0, 0, 0, 0, 0, 0, 0, 0);
    if (!expect(connectResult == kInvalidSocket &&
                    (connectError == kWsaEconnrefused ||
                     connectError == kWsaEtimeout),
                "offline connect must return WSAECONNREFUSED or WSAETIMEDOUT"))
        return 1;
    if (!expect(elapsed < 2000, "offline connect must not hang")) {
        std::fprintf(stderr, "  connect took %lld ms\n", (long long)elapsed);
        return 1;
    }
    rottr::host_closesocket(socketHandle, 0, 0, 0, 0, 0, 0, 0);

    // ---- Numeric getaddrinfo succeeds without DNS ----
    uint64_t result = 0;
    if (!expect(rottr::host_getaddrinfo(reinterpret_cast<uint64_t>("127.0.0.1"),
                                        reinterpret_cast<uint64_t>("80"), 0,
                                        reinterpret_cast<uint64_t>(&result), 0, 0,
                                        0, 0) == 0 &&
                    result != 0,
                "numeric getaddrinfo must succeed"))
        return 1;
    const auto* info = reinterpret_cast<const WinAddrInfo*>(result);
    if (!expect(info->ai_family == 2 && info->ai_addr != nullptr &&
                    info->ai_addrlen >= 16,
                "getaddrinfo must return an AF_INET address"))
        return 1;
    rottr::host_freeaddrinfo(result, 0, 0, 0, 0, 0, 0, 0);

    // ---- The reserved .invalid TLD fails immediately, offline ----
    result = 0xdeadbeefULL;
    const auto dnsStart = std::chrono::steady_clock::now();
    const uint64_t dnsStatus = rottr::host_getaddrinfo(
        reinterpret_cast<uint64_t>("no-such-host.invalid"),
        reinterpret_cast<uint64_t>("80"), 0, reinterpret_cast<uint64_t>(&result), 0,
        0, 0, 0);
    const auto dnsElapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - dnsStart)
                                .count();
    if (!expect(dnsStatus == kWsaEhostNotFound && result == 0,
                "invalid host must return WSAHOST_NOT_FOUND with no result"))
        return 1;
    if (!expect(dnsElapsed < 1000, "invalid host lookup must not hang")) return 1;

    if (!expect(rottr::host_ntohs(rottr::host_htons(0x1234, 0, 0, 0, 0, 0, 0, 0), 0,
                                  0, 0, 0, 0, 0, 0) == 0x1234,
                "htons/ntohs must round-trip"))
        return 1;

    // ---- System APIs return real host values ----
    uint8_t systemInfo[64] = {};
    rottr::host_GetSystemInfo(reinterpret_cast<uint64_t>(systemInfo), 0, 0, 0, 0, 0,
                              0, 0);
    uint32_t pageSize = 0;
    uint32_t granularity = 0;
    uint32_t processors = 0;
    std::memcpy(&pageSize, systemInfo + 4, 4);
    std::memcpy(&processors, systemInfo + 32, 4);
    std::memcpy(&granularity, systemInfo + 40, 4);
    if (!expect(pageSize == 4096 && granularity == 65536 && processors >= 1,
                "GetSystemInfo must report page size, granularity and CPUs"))
        return 1;

    uint8_t version[148] = {};
    if (!expect(rottr::host_GetVersionExA(reinterpret_cast<uint64_t>(version), 0, 0,
                                          0, 0, 0, 0, 0) == 1,
                "GetVersionExA must succeed"))
        return 1;
    uint32_t major = 0;
    std::memcpy(&major, version + 4, 4);
    if (!expect(major >= 6, "GetVersionExA must report a modern version")) return 1;

    constexpr uint64_t kVersionMajor = 0x2;
    constexpr uint64_t kVersionMinor = 0x1;
    constexpr uint64_t kVersionPlatform = 0x8;
    constexpr uint64_t kGreaterEqual = 3;
    uint64_t conditionMask = rottr::host_VerSetConditionMask(
            0, kVersionMajor, kGreaterEqual, 0, 0, 0, 0, 0);
    conditionMask = rottr::host_VerSetConditionMask(
            conditionMask, kVersionMinor, kGreaterEqual, 0, 0, 0, 0, 0);
    if (!expect(conditionMask == ((kGreaterEqual << 3) | kGreaterEqual),
                "VerSetConditionMask must encode major and minor comparisons"))
        return 1;

    std::array<uint8_t, 284> versionInfoW{};
    const uint32_t versionInfoWSize =
            static_cast<uint32_t>(versionInfoW.size());
    const uint32_t requestedMajor = 6;
    const uint32_t requestedMinor = 1;
    std::memcpy(versionInfoW.data(), &versionInfoWSize,
                sizeof(versionInfoWSize));
    std::memcpy(versionInfoW.data() + 4, &requestedMajor,
                sizeof(requestedMajor));
    std::memcpy(versionInfoW.data() + 8, &requestedMinor,
                sizeof(requestedMinor));
    if (!expect(rottr::host_VerifyVersionInfoW(
                        reinterpret_cast<uint64_t>(versionInfoW.data()),
                        kVersionMajor | kVersionMinor, conditionMask, 0) == 1,
                "VerifyVersionInfoW must compare a major/minor version tuple"))
        return 1;

    const uint32_t futureMajor = 11;
    std::memcpy(versionInfoW.data() + 4, &futureMajor, sizeof(futureMajor));
    if (!expect(rottr::host_VerifyVersionInfoW(
                        reinterpret_cast<uint64_t>(versionInfoW.data()),
                        kVersionMajor, conditionMask, 0) == 0 &&
                        rottr::host_GetLastError(
                                0, 0, 0, 0, 0, 0, 0, 0) == 1150,
                "VerifyVersionInfoW must report an unsatisfied version"))
        return 1;

    std::array<uint8_t, 156> versionInfoA{};
    const uint32_t versionInfoASize =
            static_cast<uint32_t>(versionInfoA.size());
    std::memcpy(versionInfoA.data(), &versionInfoASize,
                sizeof(versionInfoASize));
    std::memcpy(versionInfoA.data() + 4, &requestedMajor,
                sizeof(requestedMajor));
    std::memcpy(versionInfoA.data() + 8, &requestedMinor,
                sizeof(requestedMinor));
    const uint64_t platformConditionMask = rottr::host_VerSetConditionMask(
            0, kVersionPlatform, 1, 0, 0, 0, 0, 0);
    const uint32_t windowsPlatform = 2;
    std::memcpy(versionInfoA.data() + 16, &windowsPlatform,
                sizeof(windowsPlatform));
    if (!expect(rottr::host_VerifyVersionInfoA(
                        reinterpret_cast<uint64_t>(versionInfoA.data()),
                        kVersionMajor | kVersionMinor | kVersionPlatform,
                        conditionMask | platformConditionMask,
                        0, 0, 0, 0, 0) == 1,
                "VerifyVersionInfoA must adapt the ANSI structure layout") ||
        !expect(rottr::host_VerifyVersionInfoW(
                        reinterpret_cast<uint64_t>(versionInfoW.data()), 0,
                        conditionMask, 0) == 0 &&
                        rottr::host_GetLastError(
                                0, 0, 0, 0, 0, 0, 0, 0) == 160,
                "VerifyVersionInfoW must reject an empty type mask"))
        return 1;

    uint8_t systemTime[16] = {};
    rottr::host_GetSystemTime(reinterpret_cast<uint64_t>(systemTime), 0, 0, 0, 0, 0,
                              0, 0);
    uint16_t year = 0;
    std::memcpy(&year, systemTime + 0, 2);
    if (!expect(year >= 2020, "GetSystemTime must report the current year")) return 1;

    char computer[128] = {};
    uint32_t computerLength = sizeof(computer);
    if (!expect(rottr::host_GetComputerNameA(reinterpret_cast<uint64_t>(computer),
                                             reinterpret_cast<uint64_t>(&computerLength),
                                             0, 0, 0, 0, 0, 0) == 1 &&
                    computer[0] != '\0',
                "GetComputerNameA must return a name"))
        return 1;

    uint64_t freeBytes = 0;
    uint64_t totalBytes = 0;
    if (!expect(rottr::host_GetDiskFreeSpaceExA(reinterpret_cast<uint64_t>("/"),
                                                reinterpret_cast<uint64_t>(&freeBytes),
                                                reinterpret_cast<uint64_t>(&totalBytes),
                                                0, 0, 0, 0, 0) == 1 &&
                    totalBytes > 0,
                "GetDiskFreeSpaceExA must report the disk size"))
        return 1;

    char systemDirectory[64] = {};
    if (!expect(rottr::host_GetSystemDirectoryA(
                    reinterpret_cast<uint64_t>(systemDirectory),
                    sizeof(systemDirectory), 0, 0, 0, 0, 0, 0) > 0 &&
                    std::strcmp(systemDirectory, "C:\\Windows\\System32") == 0,
                "GetSystemDirectoryA must return the Windows system directory"))
        return 1;

    uint8_t memoryStatus[64] = {};
    if (!expect(rottr::host_GlobalMemoryStatusEx(
                    reinterpret_cast<uint64_t>(memoryStatus), 0, 0, 0, 0, 0, 0, 0) ==
                    1,
                "GlobalMemoryStatusEx must succeed"))
        return 1;
    uint64_t totalMemory = 0;
    std::memcpy(&totalMemory, memoryStatus + 8, 8);
    if (!expect(totalMemory > 0, "GlobalMemoryStatusEx must report total memory"))
        return 1;
    std::array<uint8_t, 64> legacyMemoryStatus{};
    legacyMemoryStatus.fill(0xa5);
    rottr::host_GlobalMemoryStatus(
            reinterpret_cast<uint64_t>(legacyMemoryStatus.data()),
            0, 0, 0, 0, 0, 0, 0);
    uint32_t legacySize = 0;
    std::memcpy(&legacySize, legacyMemoryStatus.data(), sizeof(legacySize));
    std::memcpy(&totalMemory, legacyMemoryStatus.data() + 8, 8);
    if (!expect(legacySize == 56 && totalMemory > 0 &&
                    std::all_of(legacyMemoryStatus.begin() + 56,
                                legacyMemoryStatus.end(),
                                [](uint8_t byte) { return byte == 0xa5; }),
                "GlobalMemoryStatus must fill only the legacy MEMORYSTATUS layout"))
        return 1;

    uint8_t powerStatus[12] = {};
    if (!expect(rottr::host_GetSystemPowerStatus(
                    reinterpret_cast<uint64_t>(powerStatus), 0, 0, 0, 0, 0, 0, 0) ==
                    1,
                "GetSystemPowerStatus must succeed"))
        return 1;

    rottr::host_WSACleanup(0, 0, 0, 0, 0, 0, 0, 0);
    std::puts("OK (offline socket errors, bounded connect, system APIs)");
    return 0;
}
