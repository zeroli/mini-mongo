#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "mongo/db/service_entry_point.h"
#include "mongo/util/net/socket.h"

namespace mongo {

// Accepts TCP connections and serves each one on its own thread ("thread per connection", like
// MongoDB's synchronous transport mode):
//     loop: read a message -> decode OP_MSG -> ServiceEntryPoint -> encode the reply -> send
// Requests flagged moreToCome get no reply. A malformed message closes the connection.
class TransportServer {
public:
    // `verbose` logs connections to stderr, as mongod does.
    TransportServer(ServiceContext* service, std::string host, int port, bool verbose = false);
    ~TransportServer();

    TransportServer(const TransportServer&) = delete;
    TransportServer& operator=(const TransportServer&) = delete;

    // Binds, listens and starts accepting. Throws if the address is in use.
    void start();

    // Stops accepting, closes every connection and waits for their threads.
    void shutdown();

    // The bound port; useful after start() with port 0.
    int port() const {
        return port_;
    }

    // Connections currently open.
    int numOpenSessions() const {
        return openSessions_.load();
    }

private:
    struct Session {
        Socket socket;
        long long id = 0;
        std::thread thread;
    };

    void acceptLoop();
    void serveSession(Session* session);
    void log(const std::string& line);

    ServiceEntryPoint entryPoint_;
    std::string host_;
    int port_;
    bool verbose_;

    Socket listener_;
    std::thread acceptThread_;
    std::mutex mutex_;
    std::vector<std::unique_ptr<Session>> sessions_;
    std::atomic<int> openSessions_{0};
    std::atomic<std::int32_t> nextResponseId_{1};
    long long nextSessionId_ = 1;
    bool shutDown_ = false;
};

} // namespace mongo
