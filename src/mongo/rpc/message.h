#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace mongo {

// Wire protocol opcodes. Modern servers only accept OP_MSG; the legacy opcodes are listed so
// that they can be recognized and rejected.
enum NetworkOp : std::int32_t {
    opReply = 1,
    dbQuery = 2004,
    dbCompressed = 2012,
    dbMsg = 2013,
};

// The largest message a server accepts (MongoDB's MaxMessageSizeBytes).
inline constexpr std::int32_t kMaxMessageSizeBytes = 48'000'000;

// One wire protocol message: a 16-byte header followed by the opcode-specific body. All
// integers are little-endian.
//     int32 messageLength   total size, header included
//     int32 requestID       chosen by the sender
//     int32 responseTo      the requestID this message answers (0 for requests)
//     int32 opCode          e.g. 2013 for OP_MSG
class Message {
public:
    static constexpr std::size_t kHeaderSize = 16;

    Message() = default;
    // `data` is the whole message, header included.
    explicit Message(std::string data) : data_(std::move(data)) {}

    const std::string& buffer() const {
        return data_;
    }

    // The bytes after the header.
    std::string_view body() const {
        return std::string_view(data_).substr(kHeaderSize);
    }

    std::int32_t messageLength() const;
    std::int32_t requestId() const;
    std::int32_t responseTo() const;
    std::int32_t opCode() const;

    void setRequestId(std::int32_t id);
    void setResponseTo(std::int32_t id);

    // A message of `opCode` with the given body; requestID and responseTo are 0.
    static Message make(std::int32_t opCode, std::string_view body);

private:
    std::string data_;
};

} // namespace mongo
