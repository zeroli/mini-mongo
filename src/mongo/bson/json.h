#pragma once

#include <string_view>

#include "mongo/bson/bsonobj.h"

namespace mongo {

// Parses MongoDB-flavored JSON into BSON. Accepts:
//  - strict JSON and shell conveniences: unquoted keys, single quotes, /regex/flags,
//    NaN, Infinity, undefined;
//  - shell constructors: ObjectId("..."), new Date(ms | "iso"), ISODate("iso"), NumberLong(n),
//    NumberInt(n), Timestamp(t, i), UUID("...");
//  - Extended JSON v2 wrappers: {$oid}, {$date}, {$numberInt}, {$numberLong}, {$numberDouble},
//    {$binary}, {$regularExpression}, {$timestamp}, {$minKey}, {$maxKey}, {$undefined}.
// Integers become int when they fit in 32 bits, else long; anything with '.' or an exponent
// becomes double. A top-level array becomes {"0": ..., "1": ...}. An empty string yields {}.
// Throws AssertionException 16619 (wrapping FailedToParse) on malformed input.
BSONObj fromjson(std::string_view json);

} // namespace mongo
