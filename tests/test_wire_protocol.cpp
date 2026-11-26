#include <string>

#include "check.hpp"
#include "mongo/base/data_view.h"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/bson/json.h"
#include "mongo/rpc/op_msg.h"
#include "mongo/util/crc32c.h"
#include "mongo/util/hex.h"

using namespace mongo;

namespace {

std::string codeOf(const Message& message) {
    try {
        op_msg::parse(message);
        return "OK";
    } catch (const DBException& exception) {
        return std::to_string(exception.code());
    }
}

// A message from raw OP_MSG payload bytes (flags and sections).
Message rawMessage(const std::string& payload) {
    return Message::make(dbMsg, payload);
}

std::string flagBytes(std::uint32_t flags) {
    std::string bytes(4, '\0');
    DataView(bytes.data()).write<std::uint32_t>(flags);
    return bytes;
}

std::string documentBytes(const BSONObj& doc) {
    return std::string(doc.objdata(), static_cast<std::size_t>(doc.objsize()));
}

void testCrc32c() {
    // The standard check value of CRC-32C.
    CHECK_EQ(crc32c("123456789", 9), 0xE3069283u);
    CHECK_EQ(crc32c("", 0), 0u);
}

void testHeader() {
    Message message = Message::make(dbMsg, "abc");
    CHECK_EQ(message.messageLength(), 19);
    CHECK_EQ(message.opCode(), 2013);
    CHECK_EQ(message.requestId(), 0);
    message.setRequestId(7);
    message.setResponseTo(42);
    CHECK_EQ(message.requestId(), 7);
    CHECK_EQ(message.responseTo(), 42);
    CHECK_EQ(hexblob::encode(message.buffer().data(), 16), std::string("1300000007000000" "2A000000DD070000"));
}

void testRoundTrip() {
    const BSONObj body = fromjson("{insert: 'c', $db: 'test'}");
    const Message plain = op_msg::serialize(body);
    // header (16) + flags (4) + kind byte (1) + body.
    CHECK_EQ(static_cast<int>(plain.buffer().size()), 21 + body.objsize());
    CHECK_EQ(plain.buffer()[20], '\0');
    CHECK_EQ(op_msg::parse(plain).body.toString(), body.toString());

    std::vector<OpMsgRequest::DocumentSequence> sequences{{"documents", {fromjson("{_id: 1}"), fromjson("{_id: 2}")}}};
    const OpMsgRequest withSequence = op_msg::parse(op_msg::serialize(body, sequences));
    CHECK_EQ(withSequence.sequences.size(), 1u);
    CHECK_EQ(withSequence.sequences[0].name, std::string("documents"));
    CHECK_EQ(withSequence.sequences[0].objs[1].toString(), std::string("{ _id: 2 }"));
    CHECK_EQ(withSequence.getObjects("insert", "documents", true).size(), 2u);

    const Message checksummed = op_msg::serialize(body, sequences, op_msg::kChecksumPresent);
    CHECK_EQ(checksummed.buffer().size(), op_msg::serialize(body, sequences).buffer().size() + 4);
    CHECK_EQ(codeOf(checksummed), std::string("OK"));
    std::string corrupted = checksummed.buffer();
    corrupted[25] ^= 1;
    CHECK_EQ(codeOf(Message(corrupted)), std::string("51252"));

    // The checksum covers the header, so changing the request id invalidates it.
    Message renumbered = checksummed;
    renumbered.setRequestId(5);
    CHECK_EQ(codeOf(renumbered), std::string("51252"));
    op_msg::refreshChecksum(renumbered);
    CHECK_EQ(codeOf(renumbered), std::string("OK"));
}

void testFlags() {
    const std::string body = std::string("\0", 1) + documentBytes(fromjson("{ping: 1}"));
    CHECK_EQ(codeOf(rawMessage(flagBytes(op_msg::kMoreToCome) + body)), std::string("OK"));
    // Bits 16 and up are optional; unknown ones are ignored.
    CHECK_EQ(codeOf(rawMessage(flagBytes(op_msg::kExhaustAllowed | (1u << 20)) + body)), std::string("OK"));
    // Bits 0-15 are required: an unknown one is an error.
    CHECK_EQ(codeOf(rawMessage(flagBytes(1u << 2) + body)), std::string("50695"));
    CHECK_EQ(op_msg::flags(rawMessage(flagBytes(op_msg::kMoreToCome) + body)), op_msg::kMoreToCome);
}

void testMalformed() {
    const std::string ping = documentBytes(fromjson("{ping: 1}"));
    const std::string bodySection = std::string("\0", 1) + ping;
    CHECK_EQ(codeOf(rawMessage(flagBytes(0))), std::string("40587"));
    CHECK_EQ(codeOf(rawMessage(flagBytes(0) + bodySection + bodySection)), std::string("40430"));
    CHECK_EQ(codeOf(rawMessage(flagBytes(0) + bodySection + "\x02")), std::string("40432"));
    // A document whose size runs past the end of the message.
    CHECK_EQ(codeOf(rawMessage(flagBytes(0) + bodySection.substr(0, bodySection.size() - 2))),
             std::to_string(ErrorCodes::ProtocolError));
    // Size fits but the content is not valid BSON (bad type byte).
    std::string badBson = ping;
    badBson[4] = 0x7E;
    CHECK_EQ(codeOf(rawMessage(flagBytes(0) + std::string("\0", 1) + badBson)), std::to_string(ErrorCodes::InvalidBSON));

    // Two document sequences with the same identifier.
    std::string sequence = std::string("\x01", 1) + std::string(4, '\0') + "docs" + std::string("\0", 1) + ping;
    DataView(sequence.data() + 1).write<std::int32_t>(static_cast<std::int32_t>(sequence.size() - 1));
    CHECK_EQ(codeOf(rawMessage(flagBytes(0) + bodySection + sequence)), std::string("OK"));
    CHECK_EQ(codeOf(rawMessage(flagBytes(0) + bodySection + sequence + sequence)), std::string("40431"));
    CHECK_EQ(codeOf(Message::make(dbQuery, "")), std::to_string(ErrorCodes::ProtocolError));
}

} // namespace

int main() {
    testCrc32c();
    testHeader();
    testRoundTrip();
    testFlags();
    testMalformed();
    return testing::report("wire_protocol");
}
