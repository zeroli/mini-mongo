#include "mongo/client/dbclient_connection.h"

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/rpc/op_msg.h"
#include "mongo/transport/message_io.h"
#include "mongo/util/assert_util.h"
#include "mongo/util/version.h"

namespace mongo {

std::unique_ptr<DBClientConnection> DBClientConnection::connect(const std::string& host,
                                                                int port,
                                                                std::string_view appName) {
    initNetworking();
    std::unique_ptr<DBClientConnection> connection(
        new DBClientConnection(Socket::connect(host, port), host + ":" + std::to_string(port)));
    // Drivers describe themselves in the handshake; the server logs it.
    const BSONObj client = BSON("application" << BSON("name" << appName) << "driver"
                                              << BSON("name" << "mini-mongo" << "version" << kMiniMongoVersion));
    connection->helloReply_ = connection->runCommandChecked("admin", BSON("hello" << 1 << "client" << client));
    return connection;
}

BSONObj DBClientConnection::runCommand(const OpMsgRequest& request) {
    Message message = op_msg::serialize(request.body, request.sequences);
    const std::int32_t requestId = nextRequestId_++;
    message.setRequestId(requestId);
    sendMessage(socket_, message);

    const std::optional<Message> reply = recvMessage(socket_);
    uassert(ErrorCodes::SocketException, "connection to " + serverAddress_ + " closed", reply.has_value());
    uassert(ErrorCodes::ProtocolError,
            "reply to request " + std::to_string(requestId) + " has responseTo " +
                std::to_string(reply->responseTo()),
            reply->responseTo() == requestId);
    return op_msg::parse(*reply).body;
}

} // namespace mongo
