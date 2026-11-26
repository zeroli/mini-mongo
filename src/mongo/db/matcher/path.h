#pragma once

#include <functional>
#include <string_view>

#include "mongo/bson/bsonobj.h"
#include "mongo/db/field_ref.h"

namespace mongo {

// Receives one value reachable by a path, and the index of the outermost array that was
// implicitly traversed to reach it ("" if none). Returns true to stop the traversal.
using PathVisitor = std::function<bool(const BSONElement& value, std::string_view arrayOffset)>;

// Visits every value that a query on `path` considers for `doc` (MongoDB's ElementPath
// semantics). For path "a.b":
//  - a missing field, or a scalar in the middle of the path, is visited as an EOO element so
//    that {a: null} and {$exists: false} can match it;
//  - an array in the middle of the path is traversed: each object element is searched for the
//    rest of the path ({a: [{b: 1}, {b: 2}]} yields 1 and 2);
//  - a numeric part also indexes into an array ("a.0.b"), in addition to looking for a field
//    named "0" inside object elements;
//  - an array at the end of the path yields each element and then the array itself when
//    `traverseLeafArray` is true ({a: [1, 2]} yields 1, 2 and [1, 2]); otherwise only the array.
// Returns true if a visit returned true.
bool traversePath(const BSONObj& doc, const FieldRef& path, bool traverseLeafArray, const PathVisitor& visit);

} // namespace mongo
