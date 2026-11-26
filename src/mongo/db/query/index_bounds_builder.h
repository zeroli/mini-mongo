#pragma once

#include <vector>

#include "mongo/db/matcher/expression.h"
#include "mongo/db/query/index_bounds.h"

namespace mongo {
namespace index_bounds_builder {

// Whether the intervals describe exactly the values the predicate accepts (so the predicate
// need not be re-checked on the document), or a superset of them.
enum class Tightness {
    kExact,
    kInexact,
};

// True for leaves that can turn into index bounds: $eq, $lt, $lte, $gt, $gte and $in on
// values with a known type range. Arrays, regexes, NaN and MinKey/MaxKey are not supported.
bool canUseIndex(const MatchExpression* expr);

// The intervals for a leaf accepted by canUseIndex(), in ascending value order. Range predicates
// are bracketed by type, as values of different types never compare: {$gt: 5} gives
// (5, inf] and {$lt: "m"} gives ["", "m").
std::vector<Interval> translate(const MatchExpression* expr, Tightness* tightness);

// The intersection of two lists sorted in ascending value order.
std::vector<Interval> intersect(const std::vector<Interval>& left, const std::vector<Interval>& right);

// Puts ascending intervals into index order: a descending field walks them backwards.
std::vector<Interval> alignWithDirection(std::vector<Interval> ascending, int direction);

} // namespace index_bounds_builder
} // namespace mongo
