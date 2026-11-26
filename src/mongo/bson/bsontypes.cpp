#include "mongo/bson/bsontypes.h"

#include <ostream>
#include <string>

#include "mongo/util/assert_util.h"

namespace mongo {

const char* typeName(BSONType type) {
    switch (type) {
        case MinKey:
            return "minKey";
        case EOO:
            return "missing";
        case NumberDouble:
            return "double";
        case String:
            return "string";
        case Object:
            return "object";
        case Array:
            return "array";
        case BinData:
            return "binData";
        case Undefined:
            return "undefined";
        case jstOID:
            return "objectId";
        case Bool:
            return "bool";
        case Date:
            return "date";
        case jstNULL:
            return "null";
        case RegEx:
            return "regex";
        case DBRef:
            return "dbPointer";
        case Code:
            return "javascript";
        case Symbol:
            return "symbol";
        case CodeWScope:
            return "javascriptWithScope";
        case NumberInt:
            return "int";
        case bsonTimestamp:
            return "timestamp";
        case NumberLong:
            return "long";
        case NumberDecimal:
            return "decimal";
        case MaxKey:
            return "maxKey";
    }
    return "invalid";
}

std::ostream& operator<<(std::ostream& stream, BSONType type) {
    return stream << typeName(type);
}

int canonicalizeBSONType(BSONType type) {
    switch (type) {
        case MinKey:
            return -1;
        case EOO:
        case Undefined:
            return 0;
        case jstNULL:
            return 5;
        case NumberDecimal:
        case NumberDouble:
        case NumberInt:
        case NumberLong:
            return 10;
        case String:
        case Symbol:
            return 15;
        case Object:
            return 20;
        case Array:
            return 25;
        case BinData:
            return 30;
        case jstOID:
            return 35;
        case Bool:
            return 40;
        case Date:
            return 45;
        case bsonTimestamp:
            return 47;
        case RegEx:
            return 50;
        case DBRef:
            return 55;
        case Code:
            return 60;
        case CodeWScope:
            return 65;
        case MaxKey:
            return 127;
    }
    msgasserted(ErrorCodes::BadValue,
                "Invalid/undefined BSONType value was provided (" + std::to_string(static_cast<int>(type)) + ")");
}

} // namespace mongo
