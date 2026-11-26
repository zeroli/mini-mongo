#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "mongo/bson/bsonobj.h"
#include "mongo/rpc/message.h"

namespace mongo {

// A command request as carried by an OP_MSG message: a body document such as
// {insert: "users", ordered: true, $db: "test"} plus optional document sequences. Drivers send
// bulk payloads such as insert's "documents" as a sequence instead of a huge array in the body.
// Step 14 reads and writes these from the wire; until then they are built in memory.
struct OpMsgRequest {
    struct DocumentSequence {
        std::string name;
        std::vector<BSONObj> objs;
    };

    BSONObj body;
    std::vector<DocumentSequence> sequences;

    // A request for `body` with "$db": db appended.
    static OpMsgRequest fromDBAndBody(std::string_view db, const BSONObj& body);

    // The "$db" field; throws if it is missing.
    std::string getDatabase() const;

    // The first field of the body, e.g. "insert".
    std::string_view getCommandName() const;

    // The objects of the body array `name`, or of the document sequence `name`. Throws if both
    // exist or if `required` and neither does.
    std::vector<BSONObj> getObjects(std::string_view commandName, std::string_view name, bool required) const;
};

// The OP_MSG wire format (opCode 2013), after the standard message header:
//     uint32 flagBits
//     sections:  kind 0: one BSON document, the body (exactly one per message)
//                kind 1: int32 size, cstring identifier, BSON documents (a document sequence)
//     [uint32 CRC-32C of everything before it, if flagBits has checksumPresent]
namespace op_msg {

inline constexpr std::uint32_t kChecksumPresent = 1u << 0;
// The sender expects no reply.
inline constexpr std::uint32_t kMoreToCome = 1u << 1;
inline constexpr std::uint32_t kExhaustAllowed = 1u << 16;

std::uint32_t flags(const Message& message);

// Validates the sections, the flags and the checksum; throws on malformed messages. The
// returned BSON is owned.
OpMsgRequest parse(const Message& message);

// Builds a message; with kChecksumPresent in `flags` the checksum is appended.
Message serialize(const BSONObj& body,
                  const std::vector<OpMsgRequest::DocumentSequence>& sequences = {},
                  std::uint32_t flags = 0);

// The checksum covers the header too, so it must be recomputed after setRequestId() or
// setResponseTo(). No-op without kChecksumPresent.
void refreshChecksum(Message& message);

} // namespace op_msg

} // namespace mongo
