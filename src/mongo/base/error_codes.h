#pragma once

#include <iosfwd>
#include <string>

namespace mongo {

// A subset of src/mongo/base/error_codes.yml, keeping the real numeric values.
// MongoDB generates ErrorCodes from YAML with a Python script; an X-macro plays that role here.
#define MINI_MONGO_ERROR_CODES(X) \
    X(OK, 0)                      \
    X(InternalError, 1)           \
    X(BadValue, 2)                \
    X(NoSuchKey, 4)               \
    X(HostUnreachable, 6)         \
    X(UnknownError, 8)            \
    X(FailedToParse, 9)           \
    X(Unauthorized, 13)           \
    X(TypeMismatch, 14)           \
    X(Overflow, 15)               \
    X(InvalidLength, 16)          \
    X(ProtocolError, 17)          \
    X(IllegalOperation, 20)       \
    X(InvalidBSON, 22)            \
    X(LockTimeout, 24)            \
    X(NamespaceNotFound, 26)      \
    X(IndexNotFound, 27)          \
    X(PathNotViable, 28)          \
    X(NonExistentPath, 29)        \
    X(ConflictingUpdateOperators, 40) \
    X(CursorNotFound, 43)         \
    X(NamespaceExists, 48)        \
    X(DollarPrefixedFieldName, 52) \
    X(InvalidIdField, 53)         \
    X(EmptyFieldName, 56)         \
    X(CommandNotFound, 59)        \
    X(ImmutableField, 66)         \
    X(CannotCreateIndex, 67)      \
    X(IndexAlreadyExists, 68)     \
    X(InvalidOptions, 72)         \
    X(NoReplicationEnabled, 76)   \
    X(CursorInUse, 143)           \
    X(InvalidNamespace, 73)       \
    X(IndexOptionsConflict, 85)   \
    X(IndexKeySpecsConflict, 86)  \
    X(CannotIndexParallelArrays, 171) \
    X(InvalidPipelineOperator, 168) \
    X(QueryPlanKilled, 175)       \
    X(InvalidIndexSpecificationOption, 197) \
    X(NotImplemented, 238)        \
    X(QueryExceededMemoryLimitNoDiskUseAllowed, 292) \
    X(BSONObjectTooLarge, 10334)  \
    X(DuplicateKey, 11000)        \
    X(NotWritablePrimary, 10107)  \
    X(SocketException, 9001)

class ErrorCodes {
public:
    // A plain enum with int storage: any int (e.g. a uassert "location code" like 13111)
    // can be cast to Error even if it has no name.
    enum Error : int {
#define MINI_MONGO_ERROR_ENUM(name, code) name = code,
        MINI_MONGO_ERROR_CODES(MINI_MONGO_ERROR_ENUM)
#undef MINI_MONGO_ERROR_ENUM
    };

    // Returns the symbolic name, or "Location<code>" for unnamed codes (same as MongoDB).
    static std::string errorString(Error code);
};

std::ostream& operator<<(std::ostream& stream, ErrorCodes::Error code);

} // namespace mongo
