#include "mongo/db/query/index_bounds_builder.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

#include "mongo/bson/bsonmisc.h"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/bson/oid.h"
#include "mongo/db/matcher/expression_leaf.h"
#include "mongo/util/assert_util.h"
#include "mongo/util/time_support.h"

namespace mongo {
namespace index_bounds_builder {

namespace {

// The smallest and largest values of one canonical type: the range a comparison may cover.
struct TypeBracket {
    BSONObj holder;  // {"": min, "": max}
    bool maxInclusive;
};

std::optional<TypeBracket> typeBracket(BSONType type) {
    BSONObjBuilder builder;
    bool maxInclusive = true;
    switch (type) {
        case NumberInt:
        case NumberLong:
        case NumberDouble:
            builder.append("", -std::numeric_limits<double>::infinity());
            builder.append("", std::numeric_limits<double>::infinity());
            break;
        case String:
        case Symbol:
            // Up to, but excluding, the smallest object.
            builder.append("", "");
            builder.append("", BSONObj());
            maxInclusive = false;
            break;
        case Object:
            builder.append("", BSONObj());
            builder.appendArray("", BSONObj());
            maxInclusive = false;
            break;
        case BinData:
            builder.appendBinData("", 0, BinDataGeneral, "");
            builder.append("", OID::createFromString("000000000000000000000000"));
            maxInclusive = false;
            break;
        case jstOID:
            builder.append("", OID::createFromString("000000000000000000000000"));
            builder.append("", OID::createFromString("ffffffffffffffffffffffff"));
            break;
        case Bool:
            builder.append("", false);
            builder.append("", true);
            break;
        case Date:
            builder.append("", Date_t::fromMillisSinceEpoch(std::numeric_limits<long long>::min()));
            builder.append("", Date_t::fromMillisSinceEpoch(std::numeric_limits<long long>::max()));
            break;
        case bsonTimestamp:
            builder.append("", Timestamp(0, 0));
            builder.append("", Timestamp(0xFFFFFFFF, 0xFFFFFFFF));
            break;
        default:
            return std::nullopt;
    }
    return TypeBracket{builder.obj(), maxInclusive};
}

bool isIndexableValue(const BSONElement& value) {
    if (value.type() == jstNULL) {
        return true;
    }
    if (value.isNumber() && std::isnan(value.numberDouble())) {
        return false;
    }
    return typeBracket(value.type()).has_value();
}

Interval makeInterval(const BSONElement& start, bool startInclusive, const BSONElement& end, bool endInclusive) {
    BSONObjBuilder builder;
    builder.appendAs(start, "");
    builder.appendAs(end, "");
    return Interval(builder.obj(), startInclusive, endInclusive);
}

std::vector<Interval> translateComparison(const ComparisonMatchExpression* expr, Tightness* tightness) {
    const BSONElement& value = expr->getData();
    if (expr->matchType() == MatchExpression::EQ) {
        // {a: null} also matches documents without "a"; both have the null key, but so do
        // other shapes, so the document must be checked again.
        *tightness = value.type() == jstNULL ? Tightness::kInexact : Tightness::kExact;
        return {Interval::point(value)};
    }
    const TypeBracket bracket = *typeBracket(value.type());
    BSONObjIterator it(bracket.holder);
    const BSONElement min = it.next();
    const BSONElement max = it.next();
    *tightness = Tightness::kExact;
    switch (expr->matchType()) {
        case MatchExpression::LT:
            return {makeInterval(min, true, value, false)};
        case MatchExpression::LTE:
            return {makeInterval(min, true, value, true)};
        case MatchExpression::GT:
            return {makeInterval(value, false, max, bracket.maxInclusive)};
        default:
            return {makeInterval(value, true, max, bracket.maxInclusive)};
    }
}

} // namespace

bool canUseIndex(const MatchExpression* expr) {
    switch (expr->matchType()) {
        case MatchExpression::EQ:
        case MatchExpression::LT:
        case MatchExpression::LTE:
        case MatchExpression::GT:
        case MatchExpression::GTE: {
            const auto* comparison = static_cast<const ComparisonMatchExpression*>(expr);
            if (comparison->path().empty() || !isIndexableValue(comparison->getData())) {
                return false;
            }
            // {$gt: null} has no sensible type range.
            return expr->matchType() == MatchExpression::EQ || comparison->getData().type() != jstNULL;
        }
        case MatchExpression::MATCH_IN: {
            const auto* in = static_cast<const InMatchExpression*>(expr);
            if (in->path().empty() || in->hasRegex()) {
                return false;
            }
            return std::all_of(in->getEqualities().begin(), in->getEqualities().end(), isIndexableValue);
        }
        default:
            return false;
    }
}

std::vector<Interval> translate(const MatchExpression* expr, Tightness* tightness) {
    invariant(canUseIndex(expr));
    if (expr->matchType() != MatchExpression::MATCH_IN) {
        return translateComparison(static_cast<const ComparisonMatchExpression*>(expr), tightness);
    }
    std::vector<BSONElement> values = static_cast<const InMatchExpression*>(expr)->getEqualities();
    std::sort(values.begin(), values.end(),
              [](const BSONElement& left, const BSONElement& right) { return left.woCompare(right, false) < 0; });
    values.erase(std::unique(values.begin(), values.end(),
                             [](const BSONElement& left, const BSONElement& right) {
                                 return left.woCompare(right, false) == 0;
                             }),
                 values.end());
    *tightness = Tightness::kExact;
    std::vector<Interval> intervals;
    for (const BSONElement& value : values) {
        if (value.type() == jstNULL) {
            *tightness = Tightness::kInexact;
        }
        intervals.push_back(Interval::point(value));
    }
    return intervals;
}

std::vector<Interval> intersect(const std::vector<Interval>& left, const std::vector<Interval>& right) {
    std::vector<Interval> out;
    std::size_t i = 0;
    std::size_t j = 0;
    while (i < left.size() && j < right.size()) {
        const Interval& a = left[i];
        const Interval& b = right[j];
        // The later start and the earlier end; on a tie the exclusive side wins.
        const int startOrder = a.start.woCompare(b.start, false);
        const Interval& startFrom = startOrder > 0 ? a : b;
        const bool startInclusive = startOrder == 0 ? (a.startInclusive && b.startInclusive) : startFrom.startInclusive;
        const int endOrder = a.end.woCompare(b.end, false);
        const Interval& endFrom = endOrder < 0 ? a : b;
        const bool endInclusive = endOrder == 0 ? (a.endInclusive && b.endInclusive) : endFrom.endInclusive;

        const int width = startFrom.start.woCompare(endFrom.end, false);
        if (width < 0 || (width == 0 && startInclusive && endInclusive)) {
            out.push_back(makeInterval(startFrom.start, startInclusive, endFrom.end, endInclusive));
        }
        if (endOrder < 0 || (endOrder == 0 && !a.endInclusive)) {
            ++i;
        } else {
            ++j;
        }
    }
    return out;
}

std::vector<Interval> alignWithDirection(std::vector<Interval> ascending, int direction) {
    if (direction > 0) {
        return ascending;
    }
    std::vector<Interval> descending;
    for (auto it = ascending.rbegin(); it != ascending.rend(); ++it) {
        descending.push_back(it->reversed());
    }
    return descending;
}

} // namespace index_bounds_builder
} // namespace mongo
