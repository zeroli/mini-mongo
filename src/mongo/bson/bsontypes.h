#pragma once

#include <iosfwd>

namespace mongo {

// The type byte that precedes every BSON element. Values come from the BSON spec (bsonspec.org)
// and src/mongo/bson/bsontypes.h. Names keep MongoDB's quirky spelling to ease cross-reading.
enum BSONType : int {
    MinKey = -1,
    EOO = 0,  // End Of Object: terminates every document.
    NumberDouble = 1,
    String = 2,
    Object = 3,
    Array = 4,
    BinData = 5,
    Undefined = 6,  // Deprecated.
    jstOID = 7,
    Bool = 8,
    Date = 9,
    jstNULL = 10,
    RegEx = 11,
    DBRef = 12,  // Deprecated.
    Code = 13,
    Symbol = 14,  // Deprecated.
    CodeWScope = 15,
    NumberInt = 16,
    bsonTimestamp = 17,
    NumberLong = 18,
    NumberDecimal = 19,
    MaxKey = 127,
};

// The name used by the $type query operator, e.g. "double", "objectId", "minKey".
const char* typeName(BSONType type);

// Position of a type in the cross-type sort order: MinKey < undefined < null < numbers < strings
// < objects < arrays < binData < objectId < bool < date < timestamp < regex < ... < MaxKey.
// Types with equal results (e.g. int and double) are compared by value. Changing this order would
// invalidate every index on disk.
int canonicalizeBSONType(BSONType type);

std::ostream& operator<<(std::ostream& stream, BSONType type);

// The subtype byte of a BinData element.
enum BinDataType : int {
    BinDataGeneral = 0,
    Function = 1,
    ByteArrayDeprecated = 2,
    bdtUUID = 3,  // Legacy UUID with driver-dependent byte order.
    newUUID = 4,
    MD5Type = 5,
    bdtCustom = 128,
};

// Extended JSON v2 flavors (https://www.mongodb.com/docs/manual/reference/mongodb-extended-json/).
enum class JsonStringFormat {
    // Type-preserving: {"$numberInt": "1"}, {"$date": {"$numberLong": "0"}}.
    ExtendedCanonicalV2_0_0,
    // Human-friendly: plain numbers, ISO dates.
    ExtendedRelaxedV2_0_0,
};

} // namespace mongo
