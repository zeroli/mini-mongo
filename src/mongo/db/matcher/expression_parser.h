#pragma once

#include <memory>

#include "mongo/base/status_with.h"
#include "mongo/bson/bsonobj.h"
#include "mongo/db/matcher/expression.h"

namespace mongo {

using StatusWithMatchExpression = StatusWith<std::unique_ptr<MatchExpression>>;

// Turns a query filter such as {age: {$gte: 21}, $or: [{a: 1}, {b: /x/}]} into a
// MatchExpression tree. Fields at the same level are implicitly ANDed. Returns BadValue (or
// TypeMismatch) for malformed filters and unknown operators. The tree copies what it needs, so
// `filter` may be destroyed afterwards.
class MatchExpressionParser {
public:
    static StatusWithMatchExpression parse(const BSONObj& filter);
};

} // namespace mongo
