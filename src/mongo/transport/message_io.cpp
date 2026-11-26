#include "mongo/transport/message_io.h"

#include "mongo/base/data_view.h"
#include "mongo/util/assert_util.h"

namespace mongo {

std::optional<Message> recvMessage(Socket& socket) {
    char header[Message::kHeaderSize];
    if (!socket.recvAll(header, sizeof(header))) {
        return std::nullopt;
    }
    const std::int32_t length = ConstDataView(header).read<std::int32_t>();
    uassert(ErrorCodes::ProtocolError,
            "recv(): message length is invalid: " + std::to_string(length),
            length >= static_cast<std::int32_t>(Message::kHeaderSize) && length <= kMaxMessageSizeBytes);
    std::string data(static_cast<std::size_t>(length), '\0');
    std::copy(header, header + sizeof(header), data.begin());
    if (length > static_cast<std::int32_t>(Message::kHeaderSize)) {
        uassert(ErrorCodes::SocketException,
                "connection closed in the middle of a message",
                socket.recvAll(data.data() + Message::kHeaderSize, data.size() - Message::kHeaderSize));
    }
    return Message(std::move(data));
}

void sendMessage(Socket& socket, const Message& message) {
    socket.sendAll(message.buffer());
}

} // namespace mongo
