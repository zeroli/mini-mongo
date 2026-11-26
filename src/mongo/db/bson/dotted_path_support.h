#pragma once

#include <cstddef>
#include <set>
#include <string_view>

#include "mongo/bson/bsonobj.h"

namespace mongo {

// Distinct values, where 1, 1.0 and NumberLong(1) count as one value.
using BSONElementSet = std::set<BSONElement, BSONElementCmpWithoutField>;
using BSONElementMultiSet = std::multiset<BSONElement, BSONElementCmpWithoutField>;

// Positions (0-based path part indexes) at which a path traversed an array. Index builds use it
// to mark an index as "multikey" on those path components.
using MultikeyComponents = std::set<std::size_t>;

namespace dotted_path_support {

// Follows `path` through embedded objects only. A numeric part may index into an array
// ("a.0.b"), but a non-numeric part never fans out over array elements. Returns EOO if missing.
// A literal top-level field named "a.b" takes precedence over the path a -> b.
BSONElement extractElementAtPath(const BSONObj& obj, std::string_view path);

// Follows `path` until it reaches the end or hits an array. Returns that element and advances
// `path` past the consumed parts, so the caller can continue inside the array.
BSONElement extractElementAtPathOrArrayAlongPath(const BSONObj& obj, std::string_view& path);

// Collects every value reachable by `path` using MongoDB's implicit array traversal:
// for {a: [{b: 1}, {b: [2, 3]}]} the path "a.b" yields 1, 2 and 3. This is how queries and
// index keys see documents. A numeric part following an array indexes into it instead of
// fanning out. When `expandArrayOnTrailingField` is false, an array at the end of the path is
// returned as a single value. Arrays of arrays are not traversed for non-numeric parts.
void extractAllElementsAlongPath(const BSONObj& obj,
                                 std::string_view path,
                                 BSONElementSet& elements,
                                 bool expandArrayOnTrailingField = true,
                                 MultikeyComponents* arrayComponents = nullptr);

void extractAllElementsAlongPath(const BSONObj& obj,
                                 std::string_view path,
                                 BSONElementMultiSet& elements,
                                 bool expandArrayOnTrailingField = true,
                                 MultikeyComponents* arrayComponents = nullptr);

} // namespace dotted_path_support
} // namespace mongo
