#include "mongo/bson/bson_validate.h"

#include <cstring>
#include <string>

#include "mongo/base/data_view.h"
#include "mongo/bson/bsontypes.h"

namespace mongo {

namespace {

Status invalid(const std::string& reason) {
    return Status(ErrorCodes::InvalidBSON, reason);
}

Status validateObject(const char* data, std::uint64_t available, int depth);

// Validates a length-prefixed, NUL-terminated string and stores its total size in `consumed`.
Status validateString(const char* value,
                      std::uint64_t remaining,
                      const std::string& fieldName,
                      std::uint64_t& consumed) {
    if (remaining < 4) {
        return invalid("not enough bytes for string length in field '" + fieldName + "'");
    }
    const int length = ConstDataView(value).read<int>();
    if (length < 1 || static_cast<std::uint64_t>(length) > remaining - 4) {
        return invalid("invalid string length " + std::to_string(length) + " in field '" +
                       fieldName + "'");
    }
    if (value[4 + length - 1] != '\0') {
        return invalid("string not NUL-terminated in field '" + fieldName + "'");
    }
    consumed = 4 + static_cast<std::uint64_t>(length);
    return Status::OK();
}

Status validateCString(const char* value,
                       std::uint64_t remaining,
                       const std::string& fieldName,
                       std::uint64_t& consumed) {
    const void* terminator = std::memchr(value, '\0', remaining);
    if (!terminator) {
        return invalid("C string not terminated in field '" + fieldName + "'");
    }
    consumed = static_cast<const char*>(terminator) - value + 1;
    return Status::OK();
}

Status requireBytes(std::uint64_t needed,
                    std::uint64_t remaining,
                    const std::string& fieldName,
                    std::uint64_t& consumed) {
    if (remaining < needed) {
        return invalid("not enough bytes for value of field '" + fieldName + "'");
    }
    consumed = needed;
    return Status::OK();
}

// Validates the value of one element; `remaining` counts bytes before the parent's EOO.
Status validateValue(BSONType type,
                     const char* value,
                     std::uint64_t remaining,
                     int depth,
                     const std::string& fieldName,
                     std::uint64_t& consumed) {
    switch (type) {
        case Undefined:
        case jstNULL:
        case MinKey:
        case MaxKey:
            consumed = 0;
            return Status::OK();
        case Bool: {
            Status status = requireBytes(1, remaining, fieldName, consumed);
            if (status.isOK() && value[0] != 0 && value[0] != 1) {
                return invalid("invalid boolean value in field '" + fieldName + "'");
            }
            return status;
        }
        case NumberInt:
            return requireBytes(4, remaining, fieldName, consumed);
        case NumberDouble:
        case NumberLong:
        case Date:
        case bsonTimestamp:
            return requireBytes(8, remaining, fieldName, consumed);
        case jstOID:
            return requireBytes(12, remaining, fieldName, consumed);
        case NumberDecimal:
            return requireBytes(16, remaining, fieldName, consumed);
        case String:
        case Code:
        case Symbol:
            return validateString(value, remaining, fieldName, consumed);
        case DBRef: {
            Status status = validateString(value, remaining, fieldName, consumed);
            if (!status.isOK()) {
                return status;
            }
            std::uint64_t oidSize = 0;
            status = requireBytes(12, remaining - consumed, fieldName, oidSize);
            consumed += oidSize;
            return status;
        }
        case Object:
        case Array: {
            Status status = validateObject(value, remaining, depth + 1);
            if (!status.isOK()) {
                return status.withContext("in field '" + fieldName + "'");
            }
            consumed = ConstDataView(value).read<int>();
            return Status::OK();
        }
        case BinData: {
            if (remaining < 5) {
                return invalid("not enough bytes for BinData header in field '" + fieldName + "'");
            }
            const int length = ConstDataView(value).read<int>();
            if (length < 0 || static_cast<std::uint64_t>(length) > remaining - 5) {
                return invalid("invalid BinData length in field '" + fieldName + "'");
            }
            consumed = 5 + static_cast<std::uint64_t>(length);
            return Status::OK();
        }
        case RegEx: {
            std::uint64_t patternSize = 0;
            Status status = validateCString(value, remaining, fieldName, patternSize);
            if (!status.isOK()) {
                return status;
            }
            std::uint64_t flagsSize = 0;
            status = validateCString(value + patternSize, remaining - patternSize, fieldName, flagsSize);
            consumed = patternSize + flagsSize;
            return status;
        }
        case CodeWScope: {
            // int32 total, then a string (the code), then a document (the scope).
            if (remaining < 4) {
                return invalid("not enough bytes for CodeWScope in field '" + fieldName + "'");
            }
            const int total = ConstDataView(value).read<int>();
            if (total < 14 || static_cast<std::uint64_t>(total) > remaining) {
                return invalid("invalid CodeWScope size in field '" + fieldName + "'");
            }
            std::uint64_t codeSize = 0;
            Status status = validateString(value + 4, total - 4, fieldName, codeSize);
            if (!status.isOK()) {
                return status;
            }
            const char* scope = value + 4 + codeSize;
            status = validateObject(scope, total - 4 - codeSize, depth + 1);
            if (!status.isOK()) {
                return status;
            }
            if (4 + codeSize + ConstDataView(scope).read<int>() != static_cast<std::uint64_t>(total)) {
                return invalid("CodeWScope size mismatch in field '" + fieldName + "'");
            }
            consumed = total;
            return Status::OK();
        }
        case EOO:
            break;
    }
    return invalid("unrecognized BSON type " + std::to_string(static_cast<int>(type)) +
                   " in field '" + fieldName + "'");
}

Status validateObject(const char* data, std::uint64_t available, int depth) {
    if (depth > kMaxBSONDepth) {
        return Status(ErrorCodes::Overflow, "BSONObj exceeds maximum nested object depth");
    }
    if (available < 5) {
        return invalid("BSON object is shorter than the minimum of 5 bytes");
    }
    const int size = ConstDataView(data).read<int>();
    if (size < 5 || static_cast<std::uint64_t>(size) > available) {
        return invalid("BSON object size " + std::to_string(size) + " is invalid, " +
                       std::to_string(available) + " bytes available");
    }
    if (data[size - 1] != EOO) {
        return invalid("BSON object not terminated with EOO");
    }

    const char* cursor = data + 4;
    const char* const end = data + size - 1;
    while (cursor < end) {
        const auto type = static_cast<BSONType>(static_cast<signed char>(*cursor++));
        if (type == EOO) {
            return invalid("EOO before end of BSON object");
        }

        std::uint64_t fieldNameSize = 0;
        Status status = validateCString(cursor, end - cursor, "?", fieldNameSize);
        if (!status.isOK()) {
            return invalid("BSON field name not terminated");
        }
        const std::string fieldName(cursor, fieldNameSize - 1);
        cursor += fieldNameSize;

        std::uint64_t valueSize = 0;
        status = validateValue(type, cursor, end - cursor, depth, fieldName, valueSize);
        if (!status.isOK()) {
            return status;
        }
        cursor += valueSize;
    }
    return Status::OK();
}

} // namespace

Status validateBSON(const char* data, std::uint64_t maxLength) {
    return validateObject(data, maxLength, 0);
}

} // namespace mongo
