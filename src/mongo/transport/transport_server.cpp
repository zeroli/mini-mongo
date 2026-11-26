#include "mongo/transport/transport_server.h"

#include <iostream>

#include "mongo/rpc/op_msg.h"
#include "mongo/transport/message_io.h"
#include "mongo/util/assert_util.h"

namespace mongo {

TransportServer::TransportServer(ServiceContext* service, std::string host, int port, bool verbose)
    : entryPoint_(service), host_(std::move(host)), port_(port), verbose_(verbose) {}

TransportServer::~TransportServer() {
    shutdown();
}

void TransportServer::start() {
    initNetworking();
    listener_ = Socket::listen(host_, port_);
    port_ = listener_.localPort();
    acceptThread_ = std::thread([this] { acceptLoop(); });
}

void TransportServer::log(const std::string& line) {
    if (verbose_) {
        std::lock_guard<std::mutex> lock(mutex_);
        std::cerr << line << std::endl;
    }
}

void TransportServer::acceptLoop() {
    while (true) {
        std::optional<Socket> connection;
        try {
            connection = listener_.accept();
        } catch (const DBException& exception) {
            log(std::string("accept failed: ") + exception.what());
            continue;
        }
        if (!connection) {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (shutDown_) {
            return;
        }
        auto session = std::make_unique<Session>();
        session->socket = std::move(*connection);
        session->id = nextSessionId_++;
        Session* raw = session.get();
        const int open = ++openSessions_;
        if (verbose_) {
            std::cerr << "connection accepted from " << raw->socket.remoteAddress() << " #" << raw->id << " (" << open
                      << (open == 1 ? " connection" : " connections") << " now open)" << std::endl;
        }
        session->thread = std::thread([this, raw] { serveSession(raw); });
        sessions_.push_back(std::move(session));
    }
}

void TransportServer::serveSession(Session* session) {
    try {
        while (auto request = recvMessage(session->socket)) {
            if (request->opCode() != dbMsg) {
                // Legacy opcodes such as OP_QUERY were removed in MongoDB 6.0.
                log("conn" + std::to_string(session->id) + ": unsupported opCode " +
                    std::to_string(request->opCode()) + ", closing the connection");
                break;
            }
            const std::uint32_t flags = op_msg::flags(*request);
            const BSONObj reply = entryPoint_.handleRequest(op_msg::parse(*request));
            if (flags & op_msg::kMoreToCome) {
                continue;
            }
            Message response = op_msg::serialize(reply);
            response.setRequestId(nextResponseId_++);
            response.setResponseTo(request->requestId());
            sendMessage(session->socket, response);
        }
    } catch (const DBException& exception) {
        log("conn" + std::to_string(session->id) + ": " + exception.what());
    }
    // Release the connection now; the Session itself is reclaimed at shutdown.
    session->socket.shutdown();
    const int open = --openSessions_;
    log("end connection #" + std::to_string(session->id) + " (" + std::to_string(open) +
        (open == 1 ? " connection" : " connections") + " now open)");
}

void TransportServer::shutdown() {
    std::vector<std::unique_ptr<Session>> sessions;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shutDown_) {
            return;
        }
        shutDown_ = true;
        sessions.swap(sessions_);
    }
    listener_.shutdown();
    if (acceptThread_.joinable()) {
        acceptThread_.join();
    }
    for (auto& session : sessions) {
        session->socket.shutdown();
    }
    for (auto& session : sessions) {
        if (session->thread.joinable()) {
            session->thread.join();
        }
    }
}

} // namespace mongo
