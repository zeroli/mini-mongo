#include "mongo/util/net/socket.h"

#include <algorithm>
#include <cstring>
#include <mutex>

#include "mongo/util/assert_util.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace mongo {

namespace {

#ifdef _WIN32
using NativeSocket = SOCKET;
using SockLen = int;
constexpr int kShutdownBoth = SD_BOTH;
constexpr int kSendFlags = 0;

std::string lastErrorString() {
    const int error = WSAGetLastError();
    switch (error) {
        case WSAECONNREFUSED:
            return "Connection refused";
        case WSAETIMEDOUT:
            return "Connection timed out";
        case WSAEADDRINUSE:
            return "Address already in use";
        case WSAECONNRESET:
            return "Connection reset by peer";
        default:
            return "WSA error " + std::to_string(error);
    }
}

void closeNative(NativeSocket socket) {
    ::closesocket(socket);
}
#else
using NativeSocket = int;
using SockLen = socklen_t;
constexpr int kShutdownBoth = SHUT_RDWR;
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;  // A closed peer must not kill the process with SIGPIPE.
#else
constexpr int kSendFlags = 0;
#endif

std::string lastErrorString() {
    return std::strerror(errno);
}

void closeNative(NativeSocket socket) {
    ::close(socket);
}
#endif

constexpr std::intptr_t kInvalidHandle = -1;

NativeSocket native(std::intptr_t handle) {
    return static_cast<NativeSocket>(handle);
}

std::intptr_t handleOf(NativeSocket socket) {
    return static_cast<std::intptr_t>(socket);
}

bool isInvalid(NativeSocket socket) {
    return handleOf(socket) == kInvalidHandle;
}

void setNoDelay(NativeSocket socket) {
    // Small request/response messages must not wait for Nagle's algorithm.
    int one = 1;
    ::setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));
}

sockaddr_in resolve(const std::string& host, int port) {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* result = nullptr;
    const int status = ::getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &result);
    uassert(ErrorCodes::HostUnreachable, "couldn't resolve host " + host, status == 0 && result);
    sockaddr_in address;
    std::memcpy(&address, result->ai_addr, sizeof(address));
    ::freeaddrinfo(result);
    return address;
}

} // namespace

void initNetworking() {
#ifdef _WIN32
    static std::once_flag once;
    std::call_once(once, [] {
        WSADATA data;
        const int status = ::WSAStartup(MAKEWORD(2, 2), &data);
        uassert(ErrorCodes::SocketException, "WSAStartup failed: " + std::to_string(status), status == 0);
    });
#endif
}

Socket::~Socket() {
    close();
}

Socket::Socket(Socket&& other) noexcept : handle_(other.handle_), shutDown_(other.shutDown_.load()) {
    other.handle_ = kInvalidHandle;
}

Socket& Socket::operator=(Socket&& other) noexcept {
    if (this != &other) {
        close();
        handle_ = other.handle_;
        shutDown_.store(other.shutDown_.load());
        other.handle_ = kInvalidHandle;
    }
    return *this;
}

bool Socket::valid() const {
    return handle_ != kInvalidHandle;
}

void Socket::close() {
#ifdef _WIN32
    // On Windows shutdown() already closed the handle.
    if (valid() && !shutDown_.load()) {
        closeNative(native(handle_));
    }
#else
    if (valid()) {
        closeNative(native(handle_));
    }
#endif
    handle_ = kInvalidHandle;
}

Socket Socket::connect(const std::string& host, int port) {
    const sockaddr_in address = resolve(host, port);
    const NativeSocket socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    uassert(ErrorCodes::SocketException, "socket() failed: " + lastErrorString(), !isInvalid(socket));
    Socket result(handleOf(socket));
    if (::connect(socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
        uasserted(ErrorCodes::HostUnreachable,
                  "Error connecting to " + host + ":" + std::to_string(port) + " :: caused by :: " + lastErrorString());
    }
    setNoDelay(socket);
    return result;
}

Socket Socket::listen(const std::string& host, int port) {
    const sockaddr_in address = resolve(host, port);
    const NativeSocket socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    uassert(ErrorCodes::SocketException, "socket() failed: " + lastErrorString(), !isInvalid(socket));
    Socket result(handleOf(socket));
#ifndef _WIN32
    // Lets a restarted server bind while old connections sit in TIME_WAIT. (On Windows the same
    // option would let two servers share a port.)
    int one = 1;
    ::setsockopt(socket, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#endif
    if (::bind(socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
        uasserted(ErrorCodes::SocketException,
                  "Failed to bind to " + host + ":" + std::to_string(port) + " :: caused by :: " + lastErrorString());
    }
    uassert(ErrorCodes::SocketException, "listen() failed: " + lastErrorString(), ::listen(socket, 128) == 0);
    return result;
}

std::optional<Socket> Socket::accept() {
    while (true) {
        const NativeSocket connection = ::accept(native(handle_), nullptr, nullptr);
        if (!isInvalid(connection)) {
            setNoDelay(connection);
            return Socket(handleOf(connection));
        }
        if (shutDown_.load()) {
            return std::nullopt;
        }
#ifndef _WIN32
        if (errno == EINTR || errno == ECONNABORTED) {
            continue;
        }
#endif
        uasserted(ErrorCodes::SocketException, "accept() failed: " + lastErrorString());
    }
}

void Socket::sendAll(std::string_view data) {
    std::size_t sent = 0;
    while (sent < data.size()) {
        const int chunk = static_cast<int>(std::min<std::size_t>(data.size() - sent, 1 << 30));
        const auto result = ::send(native(handle_), data.data() + sent, chunk, kSendFlags);
        uassert(ErrorCodes::SocketException, "send() failed: " + lastErrorString(), result > 0);
        sent += static_cast<std::size_t>(result);
    }
}

bool Socket::recvAll(char* buffer, std::size_t size) {
    std::size_t received = 0;
    while (received < size) {
        const int chunk = static_cast<int>(std::min<std::size_t>(size - received, 1 << 30));
        const auto result = ::recv(native(handle_), buffer + received, chunk, 0);
        if (result > 0) {
            received += static_cast<std::size_t>(result);
            continue;
        }
        if ((result == 0 || shutDown_.load()) && received == 0) {
            return false;
        }
        uassert(ErrorCodes::SocketException, "connection closed in the middle of a message", result != 0);
        uasserted(ErrorCodes::SocketException, "recv() failed: " + lastErrorString());
    }
    return true;
}

void Socket::shutdown() {
    if (!valid() || shutDown_.exchange(true)) {
        return;
    }
    ::shutdown(native(handle_), kShutdownBoth);
#ifdef _WIN32
    // Winsock only wakes a thread blocked in accept() when the socket is closed.
    closeNative(native(handle_));
#endif
}

int Socket::localPort() const {
    sockaddr_in address{};
    SockLen length = sizeof(address);
    ::getsockname(native(handle_), reinterpret_cast<sockaddr*>(&address), &length);
    return ntohs(address.sin_port);
}

std::string Socket::remoteAddress() const {
    sockaddr_in address{};
    SockLen length = sizeof(address);
    if (::getpeername(native(handle_), reinterpret_cast<sockaddr*>(&address), &length) != 0) {
        return "unknown";
    }
    char text[INET_ADDRSTRLEN] = {};
    ::inet_ntop(AF_INET, &address.sin_addr, text, sizeof(text));
    return std::string(text) + ":" + std::to_string(ntohs(address.sin_port));
}

} // namespace mongo
