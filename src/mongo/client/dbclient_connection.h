#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <string_view>

#include "mongo/client/dbclient_base.h"
#include "mongo/util/net/socket.h"

namespace mongo {

// A client connection to a mongod over TCP, speaking OP_MSG. Like a driver, it starts with the
// "hello" handshake, which tells the client the server's limits and wire versions.
class DBClientConnection : public DBClientBase {
public:
    // Connects and runs hello; throws HostUnreachable if the server is not there.
    static std::unique_ptr<DBClientConnection> connect(const std::string& host, int port, std::string_view appName);

    BSONObj runCommand(const OpMsgRequest& request) override;

    // The server's reply to the handshake.
    const BSONObj& helloReply() const {
        return helloReply_;
    }

    // "127.0.0.1:27017".
    const std::string& serverAddress() const {
        return serverAddress_;
    }

private:
    DBClientConnection(Socket socket, std::string serverAddress)
        : socket_(std::move(socket)), serverAddress_(std::move(serverAddress)) {}

    Socket socket_;
    std::string serverAddress_;
    BSONObj helloReply_;
    std::int32_t nextRequestId_ = 1;
};

} // namespace mongo
