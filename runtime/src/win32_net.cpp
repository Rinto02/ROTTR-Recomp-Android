// Roadmap step 44: network APIs the game calls.
//
// Winsock is implemented over POSIX sockets. Connect uses a bounded
// non-blocking wait so an offline/unroutable call returns a documented error
// instead of hanging. Name resolution short-circuits the reserved .invalid
// TLD (RFC 2606) and numeric hosts never touch DNS.

#include "rottr/x64_bridge.h"

extern "C" uint64_t host_SetLastError(uint64_t, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t);

#include <arpa/inet.h>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <sys/eventfd.h>

namespace rottr {
namespace {

constexpr uint64_t kInvalidSocket = ~0ULL;
constexpr uint64_t kSocketError = ~0ULL;

constexpr uint32_t kWsaEwouldblock = 10035;
constexpr uint32_t kWsaEnotsock = 10038;
constexpr uint32_t kWsaEaddrInUse = 10048;
constexpr uint32_t kWsaEconnreset = 10054;
constexpr uint32_t kWsaEnotconn = 10057;
constexpr uint32_t kWsaEtimeout = 10060;
constexpr uint32_t kWsaEconnrefused = 10061;
constexpr uint32_t kWsaEhostNotFound = 11001;
constexpr uint32_t kWsaEinval = 10022;

thread_local uint32_t g_wsaError = 0;

uint32_t wsaFromErrno(int value) {
    if (value == EINPROGRESS || value == EAGAIN) return kWsaEwouldblock;
    if (value == ECONNREFUSED) return kWsaEconnrefused;
    if (value == ETIMEDOUT) return kWsaEtimeout;
    if (value == ENOTCONN) return kWsaEnotconn;
    if (value == ENOTSOCK) return kWsaEnotsock;
    if (value == EADDRINUSE) return kWsaEaddrInUse;
    if (value == ECONNRESET) return kWsaEconnreset;
    return kWsaEinval;
}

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

bool numericHost(const char* name) {
    in_addr address{};
    return name != nullptr && inet_pton(AF_INET, name, &address) == 1;
}

bool reservedInvalid(const char* name) {
    if (name == nullptr) return false;
    const size_t length = std::strlen(name);
    return length >= 8 && std::strcmp(name + length - 8, ".invalid") == 0;
}

}  // namespace

extern "C" uint64_t host_WSAStartup(uint64_t version, uint64_t dataPtr, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t) {
    if (dataPtr != 0) {
        auto* data = reinterpret_cast<uint8_t*>(dataPtr);
        std::memset(data, 0, 400);
        const uint16_t requested = static_cast<uint16_t>(version);
        std::memcpy(data + 0, &requested, 2);
        std::memcpy(data + 2, &requested, 2);
    }
    g_wsaError = 0;
    return 0;
}

extern "C" uint64_t host_WSACleanup(uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}

extern "C" uint64_t host_WSAGetLastError(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t) {
    return g_wsaError;
}

extern "C" uint64_t host_socket(uint64_t family, uint64_t type, uint64_t protocol,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t) {
    const int fd = ::socket(static_cast<int>(family), static_cast<int>(type),
                            static_cast<int>(protocol));
    if (fd < 0) {
        g_wsaError = wsaFromErrno(errno);
        return kInvalidSocket;
    }
    g_wsaError = 0;
    return static_cast<uint64_t>(fd);
}

extern "C" uint64_t host_closesocket(uint64_t socketHandle, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t) {
    if (socketHandle == kInvalidSocket) {
        g_wsaError = kWsaEnotsock;
        return kSocketError;
    }
    const int result = ::close(static_cast<int>(socketHandle));
    if (result != 0) g_wsaError = wsaFromErrno(errno);
    return result == 0 ? 0 : kSocketError;
}

extern "C" uint64_t host_connect(uint64_t socketHandle, uint64_t addressPtr,
                                 uint64_t addressLength, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t) {
    if (socketHandle == kInvalidSocket || addressPtr == 0 ||
        addressLength < sizeof(sockaddr_in)) {
        g_wsaError = kWsaEinval;
        return kSocketError;
    }
    const auto* input = reinterpret_cast<const uint8_t*>(addressPtr);
    uint16_t family = 0;
    uint16_t port = 0;
    uint32_t address = 0;
    std::memcpy(&family, input + 0, 2);
    std::memcpy(&port, input + 2, 2);
    std::memcpy(&address, input + 4, 4);
    if (family != AF_INET) {
        g_wsaError = kWsaEinval;
        return kSocketError;
    }
    sockaddr_in target{};
    target.sin_family = AF_INET;
    target.sin_port = port;
    target.sin_addr.s_addr = address;
    const int fd = static_cast<int>(socketHandle);
    const int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        g_wsaError = wsaFromErrno(errno);
        return kSocketError;
    }
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int result = ::connect(fd, reinterpret_cast<const sockaddr*>(&target),
                           sizeof(target));
    uint32_t error = 0;
    if (result != 0) {
        if (errno == EINPROGRESS || errno == EALREADY) {
            pollfd descriptor{fd, POLLOUT, 0};
            const int ready = ::poll(&descriptor, 1, 300);
            if (ready == 0) {
                error = kWsaEtimeout;
            } else if (ready < 0) {
                error = wsaFromErrno(errno);
            } else {
                int socketError = 0;
                socklen_t length = sizeof(socketError);
                if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &socketError, &length) !=
                    0) {
                    error = wsaFromErrno(errno);
                } else if (socketError != 0) {
                    error = wsaFromErrno(socketError);
                }
            }
        } else {
            error = wsaFromErrno(errno);
        }
    }
    fcntl(fd, F_SETFL, flags);
    g_wsaError = error;
    return error == 0 ? 0 : kSocketError;
}

extern "C" uint64_t host_send(uint64_t socketHandle, uint64_t buffer,
                              uint64_t length, uint64_t flags, uint64_t, uint64_t,
                              uint64_t, uint64_t) {
    if (socketHandle == kInvalidSocket) {
        g_wsaError = kWsaEnotsock;
        return kSocketError;
    }
    const ssize_t sent = ::send(static_cast<int>(socketHandle),
                                reinterpret_cast<const void*>(buffer),
                                static_cast<size_t>(length), MSG_NOSIGNAL |
                                    static_cast<int>(flags));
    if (sent < 0) {
        g_wsaError = wsaFromErrno(errno);
        return kSocketError;
    }
    g_wsaError = 0;
    return static_cast<uint64_t>(sent);
}

extern "C" uint64_t host_recv(uint64_t socketHandle, uint64_t buffer,
                              uint64_t length, uint64_t flags, uint64_t, uint64_t,
                              uint64_t, uint64_t) {
    if (socketHandle == kInvalidSocket) {
        g_wsaError = kWsaEnotsock;
        return kSocketError;
    }
    const ssize_t received = ::recv(static_cast<int>(socketHandle),
                                    reinterpret_cast<void*>(buffer),
                                    static_cast<size_t>(length),
                                    static_cast<int>(flags));
    if (received < 0) {
        g_wsaError = wsaFromErrno(errno);
        return kSocketError;
    }
    g_wsaError = 0;
    return static_cast<uint64_t>(received);
}

extern "C" uint64_t host_shutdown(uint64_t socketHandle, uint64_t how, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t) {
    if (socketHandle == kInvalidSocket) {
        g_wsaError = kWsaEnotsock;
        return kSocketError;
    }
    return ::shutdown(static_cast<int>(socketHandle), static_cast<int>(how)) == 0
               ? 0
               : kSocketError;
}

extern "C" uint64_t host_getaddrinfo(uint64_t nodePtr, uint64_t servicePtr,
                                     uint64_t hintsPtr, uint64_t resultPtr,
                                     uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)hintsPtr;
    const char* node = reinterpret_cast<const char*>(nodePtr);
    const char* service = reinterpret_cast<const char*>(servicePtr);
    if (resultPtr != 0) *reinterpret_cast<uint64_t*>(resultPtr) = 0;
    if (reservedInvalid(node)) {
        g_wsaError = kWsaEhostNotFound;
        return kWsaEhostNotFound;
    }
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (numericHost(node)) {
        hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;
    }
    addrinfo* results = nullptr;
    const int status = ::getaddrinfo(node, service, &hints, &results);
    if (status != 0 || results == nullptr) {
        g_wsaError = kWsaEhostNotFound;
        return kWsaEhostNotFound;
    }
    WinAddrInfo* head = nullptr;
    WinAddrInfo* tail = nullptr;
    for (addrinfo* entry = results; entry != nullptr; entry = entry->ai_next) {
        auto* nodeCopy = new WinAddrInfo();
        nodeCopy->ai_flags = entry->ai_flags;
        nodeCopy->ai_family = entry->ai_family;
        nodeCopy->ai_socktype = entry->ai_socktype;
        nodeCopy->ai_protocol = entry->ai_protocol;
        nodeCopy->ai_addrlen = entry->ai_addrlen;
        nodeCopy->ai_canonname = nullptr;
        nodeCopy->ai_addr = nullptr;
        nodeCopy->ai_next = nullptr;
        if (entry->ai_addr != nullptr && entry->ai_addrlen != 0) {
            nodeCopy->ai_addr = std::malloc(entry->ai_addrlen);
            if (nodeCopy->ai_addr != nullptr) {
                std::memcpy(nodeCopy->ai_addr, entry->ai_addr, entry->ai_addrlen);
            }
        }
        if (entry->ai_canonname != nullptr) {
            const size_t length = std::strlen(entry->ai_canonname) + 1;
            nodeCopy->ai_canonname = static_cast<char*>(std::malloc(length));
            if (nodeCopy->ai_canonname != nullptr) {
                std::memcpy(nodeCopy->ai_canonname, entry->ai_canonname, length);
            }
        }
        if (tail == nullptr) {
            head = nodeCopy;
        } else {
            tail->ai_next = nodeCopy;
        }
        tail = nodeCopy;
    }
    ::freeaddrinfo(results);
    if (resultPtr == 0) {
        WinAddrInfo* current = head;
        while (current != nullptr) {
            WinAddrInfo* next = current->ai_next;
            std::free(current->ai_addr);
            std::free(current->ai_canonname);
            delete current;
            current = next;
        }
        g_wsaError = kWsaEinval;
        return kWsaEinval;
    }
    *reinterpret_cast<uint64_t*>(resultPtr) = reinterpret_cast<uint64_t>(head);
    g_wsaError = 0;
    return 0;
}

extern "C" uint64_t host_freeaddrinfo(uint64_t infoPtr, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
    auto* current = reinterpret_cast<WinAddrInfo*>(infoPtr);
    while (current != nullptr) {
        WinAddrInfo* next = current->ai_next;
        std::free(current->ai_addr);
        std::free(current->ai_canonname);
        delete current;
        current = next;
    }
    return 0;
}

extern "C" uint64_t host_htons(uint64_t value, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t) {
    return htons(static_cast<uint16_t>(value));
}

extern "C" uint64_t host_ntohs(uint64_t value, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t) {
    return ntohs(static_cast<uint16_t>(value));
}

extern "C" uint64_t host_htonl(uint64_t value, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t) {
    return htonl(static_cast<uint32_t>(value));
}

extern "C" uint64_t host_ntohl(uint64_t value, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t) {
    return ntohl(static_cast<uint32_t>(value));
}

extern "C" uint64_t host_inet_addr(uint64_t namePtr, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t) {
    const char* name = reinterpret_cast<const char*>(namePtr);
    in_addr address{};
    if (name == nullptr || inet_pton(AF_INET, name, &address) != 1) {
        return 0xffffffffULL;  // INADDR_NONE
    }
    return address.s_addr;
}

extern "C" uint64_t host_inet_ntoa(uint64_t address, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t) {
    static thread_local char buffer[32];
    in_addr value{};
    value.s_addr = static_cast<in_addr_t>(address);
    if (inet_ntop(AF_INET, &value, buffer, sizeof(buffer)) == nullptr) return 0;
    return reinterpret_cast<uint64_t>(buffer);
}

// Additional WS2_32 functions required by the game
extern "C" uint64_t host_WSACreateEvent(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    // Create a manual-reset event using eventfd
    int fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (fd < 0) {
        g_wsaError = kWsaEinval;
        return kInvalidSocket;
    }
    g_wsaError = 0;
    return static_cast<uint64_t>(fd);
}

extern "C" uint64_t host_WSACloseEvent(uint64_t hEvent, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t) {
    if (hEvent == kInvalidSocket) {
        g_wsaError = kWsaEinval;
        return kSocketError;
    }
    int result = ::close(static_cast<int>(hEvent));
    if (result != 0) g_wsaError = wsaFromErrno(errno);
    return result == 0 ? 0 : kSocketError;
}

extern "C" uint64_t host_WSAEventSelect(uint64_t socketHandle, uint64_t hEvent,
                                        uint64_t lNetworkEvents, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t) {
    (void)hEvent; (void)lNetworkEvents;
    if (socketHandle == kInvalidSocket) {
        g_wsaError = kWsaEnotsock;
        return kSocketError;
    }
    // For now, just return success - full implementation would need epoll/kqueue integration
    g_wsaError = 0;
    return 0;
}

extern "C" uint64_t host_WSAEnumNetworkEvents(uint64_t socketHandle, uint64_t hEvent,
                                              uint64_t lpNetworkEvents, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t) {
    (void)hEvent;
    if (socketHandle == kInvalidSocket) {
        g_wsaError = kWsaEnotsock;
        return kSocketError;
    }
    // Return no events for now
    if (lpNetworkEvents) {
        std::memset(reinterpret_cast<void*>(lpNetworkEvents), 0, 32);  // WSANETWORKEVENTS size
    }
    g_wsaError = 0;
    return 0;
}

extern "C" uint64_t host_WSAResetEvent(uint64_t hEvent, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t) {
    if (hEvent == kInvalidSocket) {
        g_wsaError = kWsaEinval;
        return kSocketError;
    }
    // Read the eventfd to reset it
    uint64_t value;
    ssize_t result = ::read(static_cast<int>(hEvent), &value, sizeof(value));
    if (result < 0 && errno != EAGAIN) {
        g_wsaError = wsaFromErrno(errno);
        return kSocketError;
    }
    g_wsaError = 0;
    return 0;
}

extern "C" uint64_t host_WSASetEvent(uint64_t hEvent, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t) {
    if (hEvent == kInvalidSocket) {
        g_wsaError = kWsaEinval;
        return kSocketError;
    }
    // Write to eventfd to signal it
    uint64_t value = 1;
    ssize_t result = ::write(static_cast<int>(hEvent), &value, sizeof(value));
    if (result < 0) {
        g_wsaError = wsaFromErrno(errno);
        return kSocketError;
    }
    g_wsaError = 0;
    return 0;
}

extern "C" uint64_t host_WSAWaitForMultipleEvents(uint64_t cEvents, uint64_t lphEvents,
                                                  uint64_t fWaitAll, uint64_t dwTimeout,
                                                  uint64_t fAlertable, uint64_t, uint64_t,
                                                  uint64_t) {
    (void)fWaitAll; (void)fAlertable; (void)lphEvents;
    if (cEvents == 0 || cEvents > 64) {
        g_wsaError = kWsaEinval;
        return 0xFFFFFFFF;  // WSA_WAIT_FAILED
    }
    // For now, just return timeout
    if (dwTimeout == 0xFFFFFFFF) {
        // Infinite wait - not implemented
        g_wsaError = kWsaEinval;
        return 0xFFFFFFFF;
    }
    g_wsaError = kWsaEtimeout;
    return 0xFFFFFFFF;  // WSA_WAIT_TIMEOUT
}

extern "C" uint64_t host_WSAIoctl(uint64_t socketHandle, uint64_t dwIoControlCode,
                                  uint64_t lpvInBuffer, uint64_t cbInBuffer,
                                  uint64_t lpvOutBuffer, uint64_t cbOutBuffer,
                                  uint64_t lpcbBytesReturned, uint64_t lpOverlapped,
                                  uint64_t lpCompletionRoutine) {
    (void)socketHandle; (void)dwIoControlCode; (void)lpvInBuffer; (void)cbInBuffer;
    (void)lpvOutBuffer; (void)cbOutBuffer; (void)lpcbBytesReturned;
    (void)lpOverlapped; (void)lpCompletionRoutine;
    g_wsaError = kWsaEinval;
    return kSocketError;
}

extern "C" uint64_t host_inet_ntop(uint64_t af, uint64_t src, uint64_t dst,
                                   uint64_t size, uint64_t, uint64_t, uint64_t,
                                   uint64_t) {
    if (src == 0 || dst == 0 || size == 0) {
        g_wsaError = kWsaEinval;
        return 0;
    }
    const void* srcAddr = reinterpret_cast<const void*>(src);
    char* dstStr = reinterpret_cast<char*>(dst);
    const char* result = inet_ntop(static_cast<int>(af), srcAddr, dstStr, static_cast<socklen_t>(size));
    if (result == nullptr) {
        g_wsaError = wsaFromErrno(errno);
        return 0;
    }
    g_wsaError = 0;
    return reinterpret_cast<uint64_t>(dstStr);
}

extern "C" uint64_t host_inet_pton(uint64_t af, uint64_t src, uint64_t dst,
                                   uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t) {
    if (src == 0 || dst == 0) {
        g_wsaError = kWsaEinval;
        return 0;
    }
    const char* srcStr = reinterpret_cast<const char*>(src);
    void* dstAddr = reinterpret_cast<void*>(dst);
    int result = inet_pton(static_cast<int>(af), srcStr, dstAddr);
    if (result <= 0) {
        g_wsaError = (result == 0) ? kWsaEhostNotFound : wsaFromErrno(errno);
        return 0;
    }
    g_wsaError = 0;
    return 1;
}

extern "C" uint64_t host_getnameinfo(uint64_t sa, uint64_t salen, uint64_t host,
                                     uint64_t hostlen, uint64_t serv, uint64_t servlen,
                                     uint64_t flags, uint64_t) {
    if (sa == 0 || salen == 0) {
        g_wsaError = kWsaEinval;
        return kWsaEinval;
    }
    sockaddr* addr = reinterpret_cast<sockaddr*>(sa);
    char hostBuf[256] = {0};
    char servBuf[32] = {0};
    int result = ::getnameinfo(addr, static_cast<socklen_t>(salen),
                               hostBuf, sizeof(hostBuf),
                               servBuf, sizeof(servBuf),
                               static_cast<int>(flags));
    if (result != 0) {
        g_wsaError = kWsaEhostNotFound;
        return kWsaEhostNotFound;
    }
    if (host && hostlen > 0) {
        std::strncpy(reinterpret_cast<char*>(host), hostBuf, static_cast<size_t>(hostlen) - 1);
    }
    if (serv && servlen > 0) {
        std::strncpy(reinterpret_cast<char*>(serv), servBuf, static_cast<size_t>(servlen) - 1);
    }
    g_wsaError = 0;
    return 0;
}

extern "C" uint64_t host_WSAAddressToStringW(uint64_t lpsaAddress, uint64_t dwAddressLength,
                                             uint64_t, uint64_t lpszAddressString,
                                             uint64_t lpdwAddressStringLength,
                                             uint64_t, uint64_t, uint64_t) {
    (void)lpsaAddress; (void)dwAddressLength; (void)lpszAddressString; (void)lpdwAddressStringLength;
    g_wsaError = kWsaEinval;
    return kSocketError;
}

extern "C" uint64_t host_WSAStringToAddressW(uint64_t AddressString, uint64_t AddressFamily,
                                             uint64_t, uint64_t lpAddress,
                                             uint64_t lpAddressLength, uint64_t, uint64_t,
                                             uint64_t) {
    (void)AddressString; (void)AddressFamily; (void)lpAddress; (void)lpAddressLength;
    g_wsaError = kWsaEinval;
    return kSocketError;
}

extern "C" uint64_t host_ws2_ordinal_1(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#1\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_2(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#2\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_3(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#3\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_4(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#4\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_5(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#5\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_6(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#6\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_7(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#7\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_8(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#8\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_9(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#9\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_10(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#10\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_11(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#11\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_12(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#12\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_13(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#13\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_14(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#14\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_15(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#15\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_16(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#16\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_17(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#17\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_18(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#18\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_19(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#19\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_20(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#20\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_21(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#21\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_22(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#22\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_23(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#23\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_52(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#52\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_53(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#53\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_57(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#57\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_103(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#103\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_108(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#108\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_111(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#111\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_112(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#112\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_115(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#115\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_116(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#116\n"); return 0;
}
extern "C" uint64_t host_ws2_ordinal_151(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL ws2_32.dll!#151\n"); return 0;
}

// S26: remaining WS2_32 calls. Networking beyond basic TCP/UDP is not
// available on this Android host path; return documented failures.
extern "C" uint64_t host_select(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) { return (uint64_t)-1; }
extern "C" uint64_t host_ioctlsocket(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) { host_SetLastError(10045,0,0,0,0,0,0,0); return (uint64_t)-1; }
extern "C" uint64_t host_setsockopt(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) { host_SetLastError(10045,0,0,0,0,0,0,0); return (uint64_t)-1; }
extern "C" uint64_t host_getsockopt(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) { host_SetLastError(10045,0,0,0,0,0,0,0); return (uint64_t)-1; }
extern "C" uint64_t host_bind(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) { host_SetLastError(10045,0,0,0,0,0,0,0); return (uint64_t)-1; }
extern "C" uint64_t host_listen(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) { host_SetLastError(10045,0,0,0,0,0,0,0); return (uint64_t)-1; }
extern "C" uint64_t host_accept(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) { host_SetLastError(10045,0,0,0,0,0,0,0); return (uint64_t)-1; }
extern "C" uint64_t host_sendto(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) { host_SetLastError(10045,0,0,0,0,0,0,0); return (uint64_t)-1; }
extern "C" uint64_t host_recvfrom(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) { host_SetLastError(10045,0,0,0,0,0,0,0); return (uint64_t)-1; }
extern "C" uint64_t host_getsockname(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) { host_SetLastError(10045,0,0,0,0,0,0,0); return (uint64_t)-1; }
extern "C" uint64_t host_getpeername(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) { host_SetLastError(10045,0,0,0,0,0,0,0); return (uint64_t)-1; }
extern "C" uint64_t host_gethostname(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) { host_SetLastError(10045,0,0,0,0,0,0,0); return (uint64_t)-1; }
extern "C" uint64_t host___WSAFDIsSet(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) { return 0; }
extern "C" uint64_t host_WSASend(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) { host_SetLastError(10045,0,0,0,0,0,0,0); return (uint64_t)-1; }
extern "C" uint64_t host_WSARecv(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) { host_SetLastError(10045,0,0,0,0,0,0,0); return (uint64_t)-1; }
extern "C" uint64_t host_WSASetLastError(uint64_t code, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) { host_SetLastError((uint32_t)code,0,0,0,0,0,0,0); return 0; }
extern "C" uint64_t host_WSAPoll(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) { host_SetLastError(10045,0,0,0,0,0,0,0); return (uint64_t)-1; }

void registerNetHostModule() {
    HostModule module;
    module.name = "ws2_32.dll";
    module.exportsByName = {
        {"WSAStartup", reinterpret_cast<uint64_t>(&host_WSAStartup)},
        {"WSACleanup", reinterpret_cast<uint64_t>(&host_WSACleanup)},
        {"WSAGetLastError", reinterpret_cast<uint64_t>(&host_WSAGetLastError)},
        {"socket", reinterpret_cast<uint64_t>(&host_socket)},
        {"closesocket", reinterpret_cast<uint64_t>(&host_closesocket)},
        {"connect", reinterpret_cast<uint64_t>(&host_connect)},
        {"send", reinterpret_cast<uint64_t>(&host_send)},
        {"recv", reinterpret_cast<uint64_t>(&host_recv)},
        {"shutdown", reinterpret_cast<uint64_t>(&host_shutdown)},
        {"getaddrinfo", reinterpret_cast<uint64_t>(&host_getaddrinfo)},
        {"freeaddrinfo", reinterpret_cast<uint64_t>(&host_freeaddrinfo)},
        {"htons", reinterpret_cast<uint64_t>(&host_htons)},
        {"ntohs", reinterpret_cast<uint64_t>(&host_ntohs)},
        {"htonl", reinterpret_cast<uint64_t>(&host_htonl)},
        {"ntohl", reinterpret_cast<uint64_t>(&host_ntohl)},
        {"inet_addr", reinterpret_cast<uint64_t>(&host_inet_addr)},
        {"inet_ntoa", reinterpret_cast<uint64_t>(&host_inet_ntoa)},
        {"WSACreateEvent", reinterpret_cast<uint64_t>(&host_WSACreateEvent)},
        {"WSACloseEvent", reinterpret_cast<uint64_t>(&host_WSACloseEvent)},
        {"WSAEventSelect", reinterpret_cast<uint64_t>(&host_WSAEventSelect)},
        {"WSAEnumNetworkEvents", reinterpret_cast<uint64_t>(&host_WSAEnumNetworkEvents)},
        {"WSAResetEvent", reinterpret_cast<uint64_t>(&host_WSAResetEvent)},
        {"WSASetEvent", reinterpret_cast<uint64_t>(&host_WSASetEvent)},
        {"WSAWaitForMultipleEvents", reinterpret_cast<uint64_t>(&host_WSAWaitForMultipleEvents)},
        {"WSAIoctl", reinterpret_cast<uint64_t>(&host_WSAIoctl)},
        {"inet_ntop", reinterpret_cast<uint64_t>(&host_inet_ntop)},
        {"inet_pton", reinterpret_cast<uint64_t>(&host_inet_pton)},
        {"getnameinfo", reinterpret_cast<uint64_t>(&host_getnameinfo)},
        {"WSAAddressToStringW", reinterpret_cast<uint64_t>(&host_WSAAddressToStringW)},
        {"WSAStringToAddressW", reinterpret_cast<uint64_t>(&host_WSAStringToAddressW)},
        {"select", reinterpret_cast<uint64_t>(&host_select)},
        {"ioctlsocket", reinterpret_cast<uint64_t>(&host_ioctlsocket)},
        {"setsockopt", reinterpret_cast<uint64_t>(&host_setsockopt)},
        {"getsockopt", reinterpret_cast<uint64_t>(&host_getsockopt)},
        {"bind", reinterpret_cast<uint64_t>(&host_bind)},
        {"listen", reinterpret_cast<uint64_t>(&host_listen)},
        {"accept", reinterpret_cast<uint64_t>(&host_accept)},
        {"sendto", reinterpret_cast<uint64_t>(&host_sendto)},
        {"recvfrom", reinterpret_cast<uint64_t>(&host_recvfrom)},
        {"getsockname", reinterpret_cast<uint64_t>(&host_getsockname)},
        {"getpeername", reinterpret_cast<uint64_t>(&host_getpeername)},
        {"gethostname", reinterpret_cast<uint64_t>(&host_gethostname)},
        {"__WSAFDIsSet", reinterpret_cast<uint64_t>(&host___WSAFDIsSet)},
        {"WSASend", reinterpret_cast<uint64_t>(&host_WSASend)},
        {"WSARecv", reinterpret_cast<uint64_t>(&host_WSARecv)},
        {"WSASetLastError", reinterpret_cast<uint64_t>(&host_WSASetLastError)},
        {"WSAPoll", reinterpret_cast<uint64_t>(&host_WSAPoll)},
    };
    // Ordinal exports for WS2_32
    module.exportsByOrdinal = {
        {1, reinterpret_cast<uint64_t>(&host_ws2_ordinal_1)},
        {2, reinterpret_cast<uint64_t>(&host_ws2_ordinal_2)},
        {3, reinterpret_cast<uint64_t>(&host_ws2_ordinal_3)},
        {4, reinterpret_cast<uint64_t>(&host_ws2_ordinal_4)},
        {5, reinterpret_cast<uint64_t>(&host_ws2_ordinal_5)},
        {6, reinterpret_cast<uint64_t>(&host_ws2_ordinal_6)},
        {7, reinterpret_cast<uint64_t>(&host_ws2_ordinal_7)},
        {8, reinterpret_cast<uint64_t>(&host_ws2_ordinal_8)},
        {9, reinterpret_cast<uint64_t>(&host_ws2_ordinal_9)},
        {10, reinterpret_cast<uint64_t>(&host_ws2_ordinal_10)},
        {11, reinterpret_cast<uint64_t>(&host_ws2_ordinal_11)},
        {12, reinterpret_cast<uint64_t>(&host_ws2_ordinal_12)},
        {13, reinterpret_cast<uint64_t>(&host_ws2_ordinal_13)},
        {14, reinterpret_cast<uint64_t>(&host_ws2_ordinal_14)},
        {15, reinterpret_cast<uint64_t>(&host_ws2_ordinal_15)},
        {16, reinterpret_cast<uint64_t>(&host_ws2_ordinal_16)},
        {17, reinterpret_cast<uint64_t>(&host_ws2_ordinal_17)},
        {18, reinterpret_cast<uint64_t>(&host_ws2_ordinal_18)},
        {19, reinterpret_cast<uint64_t>(&host_ws2_ordinal_19)},
        {20, reinterpret_cast<uint64_t>(&host_ws2_ordinal_20)},
        {21, reinterpret_cast<uint64_t>(&host_ws2_ordinal_21)},
        {22, reinterpret_cast<uint64_t>(&host_ws2_ordinal_22)},
        {23, reinterpret_cast<uint64_t>(&host_ws2_ordinal_23)},
        {52, reinterpret_cast<uint64_t>(&host_ws2_ordinal_52)},
        {53, reinterpret_cast<uint64_t>(&host_ws2_ordinal_53)},
        {57, reinterpret_cast<uint64_t>(&host_ws2_ordinal_57)},
        {103, reinterpret_cast<uint64_t>(&host_ws2_ordinal_103)},
        {108, reinterpret_cast<uint64_t>(&host_ws2_ordinal_108)},
        {111, reinterpret_cast<uint64_t>(&host_ws2_ordinal_111)},
        {112, reinterpret_cast<uint64_t>(&host_ws2_ordinal_112)},
        {115, reinterpret_cast<uint64_t>(&host_ws2_ordinal_115)},
        {116, reinterpret_cast<uint64_t>(&host_ws2_ordinal_116)},
        {151, reinterpret_cast<uint64_t>(&host_ws2_ordinal_151)},
    };
    std::lock_guard<std::mutex> lock(hostModulesMutex());
    hostModules().push_back(std::move(module));
}

}  // namespace rottr
