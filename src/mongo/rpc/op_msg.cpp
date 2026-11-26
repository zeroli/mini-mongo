#include "mongo/rpc/op_msg.h"

#include "mongo/base/data_view.h"
#include "mongo/bson/bson_validate.h"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/util/assert_util.h"
#include "mongo/util/crc32c.h"

namespace mongo {

OpMsgRequest OpMsgRequest::fromDBAndBody(std::string_view db, const BSONObj& body) {
    BSONObjBuilder builder;
    for (const BSONElement& element : body) {
        if (element.fieldNameStringData() != "$db") {
            builder.append(element);
        }
    }
    builder.append("$db", db);
    OpMsgRequest request;
    request.body = builder.obj();
    return request;
}

std::string OpMsgRequest::getDatabase() const {
    const BSONElement db = body["$db"];
    uassert(40571, "OP_MSG requests require a $db argument", db.type() == String);
    return db.str();
}

std::string_view OpMsgRequest::getCommandName() const {
    uassert(ErrorCodes::FailedToParse, "Empty command object", !body.isEmpty());
    return body.firstElement().fieldNameStringData();
}

std::vector<BSONObj> OpMsgRequest::getObjects(std::string_view commandName, std::string_view name, bool required) const {
    const std::string field = std::string(commandName) + "." + std::string(name);
    const BSONElement inBody = body.getField(name);
    for (const DocumentSequence& sequence : sequences) {
        if (sequence.name == name) {
            uassert(40413, "Duplicate field '" + field + "'", inBody.eoo());
            return sequence.objs;
        }
    }
    std::vector<BSONObj> objs;
    if (inBody.eoo()) {
        uassert(40414, "BSON field '" + field + "' is missing but a required field", !required);
        return objs;
    }
    uassert(ErrorCodes::TypeMismatch,
            "BSON field '" + field + "' is the wrong type '" + typeName(inBody.type()) + "', expected type 'array'",
            inBody.type() == Array);
    for (const BSONElement& element : inBody.embeddedObject()) {
        uassert(ErrorCodes::TypeMismatch,
                "BSON field '" + field + "' must be an array of objects, found " + typeName(element.type()),
                element.type() == Object);
        objs.push_back(element.embeddedObject());
    }
    return objs;
}

namespace op_msg {

namespace {

using DocumentSequence = OpMsgRequest::DocumentSequence;

void appendUInt32(std::string& out, std::uint32_t value) {
    char bytes[4];
    DataView(bytes).write<std::uint32_t>(value);
    out.append(bytes, 4);
}

// Reads one BSON document at `position`, which must end by `end`.
BSONObj readDocument(std::string_view data, std::size_t& position, std::size_t end) {
    uassert(ErrorCodes::ProtocolError, "Invalid BSON in OP_MSG: truncated document", position + 4 <= end);
    const std::int32_t size = ConstDataView(data.data()).read<std::int32_t>(position);
    uassert(ErrorCodes::ProtocolError,
            "Invalid BSON in OP_MSG: document size " + std::to_string(size) + " does not fit the message",
            size >= 5 && position + static_cast<std::size_t>(size) <= end);
    uassertStatusOK(validateBSON(data.data() + position, static_cast<std::uint64_t>(size)));
    BSONObj doc = BSONObj(data.data() + position).getOwned();
    position += static_cast<std::size_t>(size);
    return doc;
}

} // namespace

std::uint32_t flags(const Message& message) {
    uassert(ErrorCodes::ProtocolError, "OP_MSG is too short", message.body().size() >= 4);
    return ConstDataView(message.body().data()).read<std::uint32_t>();
}

OpMsgRequest parse(const Message& message) {
    uassert(ErrorCodes::ProtocolError, "Expected an OP_MSG message, got opCode " + std::to_string(message.opCode()),
            message.opCode() == dbMsg);
    const std::uint32_t flagBits = flags(message);
    // The low 16 bits are "required": a receiver must fail on bits it does not know.
    const std::uint32_t unknownRequired = flagBits & 0xFFFFu & ~(kChecksumPresent | kMoreToCome);
    uassert(50695, "Message contains illegal flags value: Flag " + std::to_string(unknownRequired), unknownRequired == 0);

    const std::string_view data = message.body();
    std::size_t end = data.size();
    if (flagBits & kChecksumPresent) {
        uassert(51251, "Invalid message checksum: message too short", end >= 8);
        end -= 4;
        const std::uint32_t stored = ConstDataView(data.data()).read<std::uint32_t>(end);
        const std::string& whole = message.buffer();
        uassert(51252, "Invalid checksum in OP_MSG message", crc32c(whole.data(), whole.size() - 4) == stored);
    }

    OpMsgRequest request;
    bool haveBody = false;
    std::size_t position = 4;
    while (position < end) {
        const auto kind = static_cast<unsigned char>(data[position++]);
        if (kind == 0) {
            uassert(40430, "Multiple body sections in message", !haveBody);
            request.body = readDocument(data, position, end);
            haveBody = true;
        } else if (kind == 1) {
            uassert(ErrorCodes::ProtocolError, "Invalid document sequence: truncated size", position + 4 <= end);
            const std::int32_t size = ConstDataView(data.data()).read<std::int32_t>(position);
            uassert(ErrorCodes::ProtocolError, "Invalid document sequence size " + std::to_string(size),
                    size >= 5 && position + static_cast<std::size_t>(size) <= end);
            const std::size_t sectionEnd = position + static_cast<std::size_t>(size);
            position += 4;
            const std::size_t nameEnd = data.find('\0', position);
            uassert(ErrorCodes::ProtocolError, "Invalid document sequence identifier",
                    nameEnd != std::string_view::npos && nameEnd < sectionEnd);
            DocumentSequence sequence;
            sequence.name = std::string(data.substr(position, nameEnd - position));
            for (const DocumentSequence& existing : request.sequences) {
                uassert(40431, "Duplicate document sequence: " + sequence.name, existing.name != sequence.name);
            }
            position = nameEnd + 1;
            while (position < sectionEnd) {
                sequence.objs.push_back(readDocument(data, position, sectionEnd));
            }
            request.sequences.push_back(std::move(sequence));
        } else {
            uasserted(40432, "Unknown section kind " + std::to_string(kind));
        }
    }
    uassert(40587, "OP_MSG messages must have a body", haveBody);
    return request;
}

Message serialize(const BSONObj& body, const std::vector<OpMsgRequest::DocumentSequence>& sequences, std::uint32_t flagBits) {
    std::string data(Message::kHeaderSize, '\0');
    appendUInt32(data, flagBits);
    data.push_back('\0');
    data.append(body.objdata(), static_cast<std::size_t>(body.objsize()));
    for (const DocumentSequence& sequence : sequences) {
        data.push_back('\1');
        const std::size_t sizeOffset = data.size();
        appendUInt32(data, 0);
        data.append(sequence.name);
        data.push_back('\0');
        for (const BSONObj& doc : sequence.objs) {
            data.append(doc.objdata(), static_cast<std::size_t>(doc.objsize()));
        }
        DataView(data.data()).write<std::int32_t>(static_cast<std::int32_t>(data.size() - sizeOffset), sizeOffset);
    }
    const bool withChecksum = (flagBits & kChecksumPresent) != 0;
    DataView header(data.data());
    header.write<std::int32_t>(static_cast<std::int32_t>(data.size() + (withChecksum ? 4 : 0)), 0);
    header.write<std::int32_t>(dbMsg, 12);
    if (withChecksum) {
        appendUInt32(data, crc32c(data.data(), data.size()));
    }
    return Message(std::move(data));
}

void refreshChecksum(Message& message) {
    if (!(flags(message) & kChecksumPresent)) {
        return;
    }
    std::string data = message.buffer();
    const std::size_t checksumOffset = data.size() - 4;
    DataView(data.data()).write<std::uint32_t>(crc32c(data.data(), checksumOffset), checksumOffset);
    message = Message(std::move(data));
}

} // namespace op_msg
} // namespace mongo
