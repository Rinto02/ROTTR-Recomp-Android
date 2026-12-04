// Roadmap step 44: network APIs the game calls.
//
// Winsock is implemented over POSIX sockets. Connect uses a bounded
// non-blocking wait so an offline/unroutable call returns a documented error
// instead of hanging. Name resolution short-circuits the reserved .invalid
// TLD (RFC 2606) and numeric hosts never touch DNS.

#include "rottr/x64_bridge.h"
#include "rottr/boot_report.h"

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
constexpr uint32_t kWsaEintr = 10004;
constexpr uint32_t kWsaEinprogress = 10036;
constexpr uint32_t kWsaEacces = 10013;
constexpr uint32_t kWsaEbadf = 10009;
constexpr uint32_t kWsaEfile = 10023;
constexpr uint32_t kWsaEmfile = 10024;
constexpr uint32_t kWsaEfault = 10014;
constexpr uint32_t kWsaEafnosupport = 10047;
constexpr uint32_t kWsaEopnotsupp = 10045;
constexpr uint32_t kWsaEnotsock = 10038;
constexpr uint32_t kWsaEaddrInUse = 10048;
constexpr uint32_t kWsaEaddrNotAvail = 10049;
constexpr uint32_t kWsaEalready = 10037;
constexpr uint32_t kWsaEisconn = 10056;
constexpr uint32_t kWsaEmsgsize = 10040;
constexpr uint32_t kWsaEnetdown = 10050;
constexpr uint32_t kWsaEnetreset = 10052;
constexpr uint32_t kWsaEnetunreach = 10051;
constexpr uint32_t kWsaEhostunreach = 10065;
constexpr uint32_t kWsaEnobufs = 10055;
constexpr uint32_t kWsaEprotonosupport = 10043;
constexpr uint32_t kWsaEprototype = 10041;
constexpr uint32_t kWsaEconnreset = 10054;
constexpr uint32_t kWsaEconnaborted = 10053;
constexpr uint32_t kWsaEnotconn = 10057;
constexpr uint32_t kWsaEshutdown = 10058;
constexpr uint32_t kWsaEtimeout = 10060;
constexpr uint32_t kWsaEconnrefused = 10061;
constexpr uint32_t kWsaEhostNotFound = 11001;
constexpr uint32_t kWsaEinval = 10022;

thread_local uint32_t g_wsaError = 0;

uint32_t wsaFromErrno(int value) {
    if (value == EINPROGRESS) return kWsaEinprogress;
    if (value == EAGAIN || value == EWOULDBLOCK) return kWsaEwouldblock;
    if (value == EINTR) return kWsaEintr;
    if (value == EACCES || value == EPERM) return kWsaEacces;
    if (value == EBADF) return kWsaEbadf;
    if (value == ENFILE) return kWsaEfile;
    if (value == EMFILE) return kWsaEmfile;
    if (value == EFAULT) return kWsaEfault;
    if (value == EAFNOSUPPORT) return kWsaEafnosupport;
    if (value == EOPNOTSUPP) return kWsaEopnotsupp;
    if (value == EADDRNOTAVAIL) return kWsaEaddrNotAvail;
    if (value == EALREADY) return kWsaEalready;
    if (value == EISCONN) return kWsaEisconn;
    if (value == EMSGSIZE) return kWsaEmsgsize;
    if (value == ENETDOWN) return kWsaEnetdown;
    if (value == ENETRESET) return kWsaEnetreset;
    if (value == ENETUNREACH) return kWsaEnetunreach;
    if (value == EHOSTUNREACH) return kWsaEhostunreach;
    if (value == ENOBUFS) return kWsaEnobufs;
    if (value == EPROTONOSUPPORT) return kWsaEprotonosupport;
    if (value == EPROTOTYPE) return kWsaEprototype;
    if (value == ECONNREFUSED) return kWsaEconnrefused;
    if (value == ETIMEDOUT) return kWsaEtimeout;
    if (value == ECONNABORTED) return kWsaEconnaborted;
    if (value == ENOTCONN) return kWsaEnotconn;
    if (value == ESHUTDOWN) return kWsaEshutdown;
    if (value == ENOTSOCK) return kWsaEnotsock;
    if (value == EADDRINUSE) return kWsaEaddrInUse;
    if (value == ECONNRESET || value == EPIPE) return kWsaEconnreset;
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

void logUnsupportedWsa(const char* function) {
    rottrUnimplemented("ws2_32.dll", function);
}

}  // namespace

void setWsaLastError(uint32_t code) {
    g_wsaError = code;
}

uint32_t wsaErrorFromErrno(int error) {
    return wsaFromErrno(error);
}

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
    g_wsaError = result == 0 ? 0 : wsaFromErrno(errno);
    return result == 0 ? 0 : kSocketError;
}

extern "C" uint64_t host_connect(uint64_t socketHandle, uint64_t addressPtr,
                                 uint64_t addressLength, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t) {
    if (socketHandle == kInvalidSocket) {
        g_wsaError = kWsaEnotsock;
        return kSocketError;
    }
    if (addressPtr == 0 || addressLength < sizeof(sockaddr_in)) {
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
        g_wsaError = kWsaEafnosupport;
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
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        g_wsaError = wsaFromErrno(errno);
        return kSocketError;
    }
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
    const int connectError = error;
    if (fcntl(fd, F_SETFL, flags) != 0 && connectError == 0)
        error = wsaFromErrno(errno);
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
    const int result =
            ::shutdown(static_cast<int>(socketHandle), static_cast<int>(how));
    g_wsaError = result == 0 ? 0 : wsaFromErrno(errno);
    return result == 0 ? 0 : kSocketError;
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
    logUnsupportedWsa("WSAEventSelect");
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}

extern "C" uint64_t host_WSAEnumNetworkEvents(uint64_t socketHandle, uint64_t hEvent,
                                              uint64_t lpNetworkEvents, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t) {
    (void)hEvent; (void)lpNetworkEvents;
    if (socketHandle == kInvalidSocket) {
        g_wsaError = kWsaEnotsock;
        return kSocketError;
    }
    logUnsupportedWsa("WSAEnumNetworkEvents");
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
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
    (void)fWaitAll; (void)dwTimeout; (void)fAlertable; (void)lphEvents;
    if (cEvents == 0 || cEvents > 64) {
        g_wsaError = kWsaEinval;
        return 0xFFFFFFFF;  // WSA_WAIT_FAILED
    }
    logUnsupportedWsa("WSAWaitForMultipleEvents");
    g_wsaError = kWsaEopnotsupp;
    return 0xFFFFFFFF;
}

extern "C" uint64_t host_WSAIoctl(uint64_t socketHandle, uint64_t dwIoControlCode,
                                  uint64_t lpvInBuffer, uint64_t cbInBuffer,
                                  uint64_t lpvOutBuffer, uint64_t cbOutBuffer,
                                  uint64_t lpcbBytesReturned, uint64_t lpOverlapped,
                                  uint64_t lpCompletionRoutine) {
    (void)socketHandle; (void)dwIoControlCode; (void)lpvInBuffer; (void)cbInBuffer;
    (void)lpvOutBuffer; (void)cbOutBuffer; (void)lpcbBytesReturned;
    (void)lpOverlapped; (void)lpCompletionRoutine;
    logUnsupportedWsa("WSAIoctl");
    g_wsaError = kWsaEopnotsupp;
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
    logUnsupportedWsa("WSAAddressToStringW");
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}

extern "C" uint64_t host_WSAStringToAddressW(uint64_t AddressString, uint64_t AddressFamily,
                                             uint64_t, uint64_t lpAddress,
                                             uint64_t lpAddressLength, uint64_t, uint64_t,
                                             uint64_t) {
    (void)AddressString; (void)AddressFamily; (void)lpAddress; (void)lpAddressLength;
    logUnsupportedWsa("WSAStringToAddressW");
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}

extern "C" uint64_t host_ws2_ordinal_1(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_2(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_3(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_4(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_5(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_6(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_7(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_8(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_9(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_10(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_11(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_12(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_13(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_14(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_15(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_16(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_17(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_18(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_19(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_20(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_21(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_22(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_23(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_52(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_53(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_57(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_103(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_108(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_111(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_112(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_115(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_116(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ws2_ordinal_151(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // This ordinal is not a documented Winsock entry point; report
    // WSAEOPNOTSUPP instead of an empty success.
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}

// Operations without a POSIX-compatible implementation fail through the
// Winsock error channel rather than setting the unrelated Win32 last error.
extern "C" uint64_t host_select(uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t) {
    logUnsupportedWsa("select");
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_ioctlsocket(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t) {
    logUnsupportedWsa("ioctlsocket");
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_setsockopt(uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t) {
    logUnsupportedWsa("setsockopt");
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_getsockopt(uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t) {
    logUnsupportedWsa("getsockopt");
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_bind(uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, uint64_t) {
    logUnsupportedWsa("bind");
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_listen(uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t) {
    logUnsupportedWsa("listen");
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_accept(uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t) {
    logUnsupportedWsa("accept");
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_sendto(uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t) {
    logUnsupportedWsa("sendto");
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_recvfrom(uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t) {
    logUnsupportedWsa("recvfrom");
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_getsockname(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t) {
    logUnsupportedWsa("getsockname");
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_getpeername(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t) {
    logUnsupportedWsa("getpeername");
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host_gethostname(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t) {
    logUnsupportedWsa("gethostname");
    g_wsaError = kWsaEopnotsupp;
    return kSocketError;
}
extern "C" uint64_t host___WSAFDIsSet(uint64_t socketHandle, uint64_t fdSetAddress,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t) {
    if (fdSetAddress == 0) return 0;
    const auto* fdSet = reinterpret_cast<const uint8_t*>(fdSetAddress);
    uint32_t count = 0;
    std::memcpy(&count, fdSet, sizeof(count));
    if (count > 64) return 0;
    constexpr size_t socketArrayOffset =
            (sizeof(uint32_t) + alignof(uint64_t) - 1) & ~(alignof(uint64_t) - 1);
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t entry = 0;
        std::memcpy(&entry,
                    fdSet + socketArrayOffset + static_cast<size_t>(i) * sizeof(entry),
                    sizeof(entry));
        if (entry == socketHandle) return 1;
    }
    return 0;
}
// WSASend/WSARecv operate on the real socket and the guest WSABUF array.
extern "C" uint64_t host_WSASend(uint64_t socketHandle, uint64_t buffers,
                                 uint64_t bufferCount, uint64_t sentOut,
                                 uint64_t flags, uint64_t, uint64_t, uint64_t) {
    if (socketHandle == kInvalidSocket) {
        g_wsaError = kWsaEnotsock;
        return kSocketError;
    }
    if (buffers == 0 || bufferCount == 0) {
        g_wsaError = kWsaEfault;
        return kSocketError;
    }
    const int socketFd = static_cast<int>(socketHandle);
    uint64_t total = 0;
    for (uint64_t i = 0; i < bufferCount; ++i) {
        uint32_t length = 0;
        uint64_t address = 0;
        std::memcpy(&length, reinterpret_cast<const void*>(buffers + i * 16U), 4);
        std::memcpy(&address, reinterpret_cast<const void*>(buffers + i * 16U + 8U), 8);
        if (length == 0) continue;
        const ssize_t written = ::send(socketFd,
                                      reinterpret_cast<const void*>(address),
                                      length, static_cast<int>(flags));
        if (written < 0) {
            g_wsaError = wsaErrorFromErrno(errno);
            return kSocketError;
        }
        total += static_cast<uint64_t>(written);
        if (static_cast<uint32_t>(written) != length) break;
    }
    if (sentOut != 0) std::memcpy(reinterpret_cast<void*>(sentOut), &total, 4);
    return 0;
}
extern "C" uint64_t host_WSARecv(uint64_t socketHandle, uint64_t buffers,
                                 uint64_t bufferCount, uint64_t receivedOut,
                                 uint64_t flagsIn, uint64_t flagsOut,
                                 uint64_t, uint64_t) {
    if (socketHandle == kInvalidSocket || buffers == 0 || bufferCount == 0) {
        g_wsaError = kWsaEfault;
        return kSocketError;
    }
    const int socketFd = static_cast<int>(socketHandle);
    uint64_t total = 0;
    for (uint64_t i = 0; i < bufferCount; ++i) {
        uint32_t length = 0;
        uint64_t address = 0;
        std::memcpy(&length, reinterpret_cast<const void*>(buffers + i * 16U), 4);
        std::memcpy(&address, reinterpret_cast<const void*>(buffers + i * 16U + 8U), 8);
        if (length == 0) continue;
        const ssize_t received = ::recv(socketFd,
                                       reinterpret_cast<void*>(address),
                                       length, static_cast<int>(flagsIn));
        if (received < 0) {
            g_wsaError = wsaErrorFromErrno(errno);
            return kSocketError;
        }
        total += static_cast<uint64_t>(received);
        if (static_cast<uint32_t>(received) != length) break;
    }
    if (receivedOut != 0) std::memcpy(reinterpret_cast<void*>(receivedOut), &total, 4);
    uint32_t resultFlags = 0;
    if (flagsOut != 0) std::memcpy(reinterpret_cast<void*>(flagsOut), &resultFlags, 4);
    return 0;
}
extern "C" uint64_t host_WSASetLastError(uint64_t code, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t) {
    g_wsaError = static_cast<uint32_t>(code);
    return 0;
}
// WSAPoll maps directly onto poll(2); WSAPOLLFD matches pollfd on Android.
extern "C" uint64_t host_WSAPoll(uint64_t fds, uint64_t count, uint64_t timeout,
                                 uint64_t, uint64_t, uint64_t, uint64_t,
                                 uint64_t) {
    if (fds == 0 || count > 100000) {
        g_wsaError = kWsaEfault;
        return kSocketError;
    }
    const int result = ::poll(reinterpret_cast<pollfd*>(fds),
                              static_cast<nfds_t>(count),
                              static_cast<int>(timeout));
    if (result < 0) {
        g_wsaError = wsaErrorFromErrno(errno);
        return kSocketError;
    }
    return static_cast<uint64_t>(result);
}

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
