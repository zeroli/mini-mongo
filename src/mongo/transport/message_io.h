#pragma once

#include <optional>

#include "mongo/rpc/message.h"
#include "mongo/util/net/socket.h"

namespace mongo {

// Reads one whole message: the header first, then as many bytes as it announces. Returns
// nullopt if the peer closed the connection between messages; throws ProtocolError for a length
// outside [16, 48MB].
std::optional<Message> recvMessage(Socket& socket);

void sendMessage(Socket& socket, const Message& message);

} // namespace mongo
