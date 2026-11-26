#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace mongo {

// Must run once before any socket is used (WSAStartup on Windows; a no-op elsewhere).
void initNetworking();

// A blocking IPv4 TCP socket over Winsock or BSD sockets; the platform headers stay in the .cpp.
// Errors throw HostUnreachable (connecting) or SocketException.
class Socket {
public:
    Socket() = default;
    ~Socket();

    Socket(Socket&& other) noexcept;
    Socket& operator=(Socket&& other) noexcept;
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;

    static Socket connect(const std::string& host, int port);

    // Port 0 picks a free port; see localPort().
    static Socket listen(const std::string& host, int port);

    // The next connection, or nullopt once shutdown() was called.
    std::optional<Socket> accept();

    void sendAll(std::string_view data);

    // Fills `buffer` completely. Returns false if the peer closed the connection before the first
    // byte; throws if it closes in the middle.
    bool recvAll(char* buffer, std::size_t size);

    // Unblocks a thread waiting in accept() or recvAll() on this socket. Safe to call from
    // another thread.
    void shutdown();

    int localPort() const;

    // "127.0.0.1:52344".
    std::string remoteAddress() const;

    bool valid() const;

private:
    explicit Socket(std::intptr_t handle) : handle_(handle) {}

    void close();

    std::intptr_t handle_ = -1;
    std::atomic<bool> shutDown_{false};
};

} // namespace mongo
