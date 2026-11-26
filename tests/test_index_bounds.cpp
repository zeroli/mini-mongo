#include <string>
#include <vector>

#include "check.hpp"
#include "mongo/bson/json.h"
#include "mongo/db/matcher/expression_parser.h"
#include "mongo/db/query/index_bounds_builder.h"

using namespace mongo;
using index_bounds_builder::Tightness;

namespace {

std::string format(const std::vector<Interval>& intervals) {
    std::string out;
    for (const Interval& interval : intervals) {
        out += (out.empty() ? "" : " ") + interval.toString();
    }
    return out;
}

// The bounds of a single-predicate filter such as {a: {$gt: 5}}.
std::string bounds(const char* filter, Tightness* tightness = nullptr) {
    auto parsed = MatchExpressionParser::parse(fromjson(filter)).getValue();
    const MatchExpression* leaf = parsed->matchType() == MatchExpression::AND ? parsed->getChild(0) : parsed.get();
    if (!index_bounds_builder::canUseIndex(leaf)) {
        return "<not indexable>";
    }
    Tightness ignored;
    return format(index_bounds_builder::translate(leaf, tightness ? tightness : &ignored));
}

std::vector<Interval> parseBounds(const char* filter) {
    auto parsed = MatchExpressionParser::parse(fromjson(filter)).getValue();
    const MatchExpression* leaf = parsed->matchType() == MatchExpression::AND ? parsed->getChild(0) : parsed.get();
    Tightness tightness;
    return index_bounds_builder::translate(leaf, &tightness);
}

void testComparisons() {
    CHECK_EQ(bounds("{a: 5}"), std::string("[5, 5]"));
    CHECK_EQ(bounds("{a: {$gt: 5}}"), std::string("(5, inf]"));
    CHECK_EQ(bounds("{a: {$gte: 5}}"), std::string("[5, inf]"));
    CHECK_EQ(bounds("{a: {$lt: 5}}"), std::string("[-inf, 5)"));
    CHECK_EQ(bounds("{a: {$lte: 5}}"), std::string("[-inf, 5]"));
    // Type bracketing: strings stop before the first object.
    CHECK_EQ(bounds("{a: {$gt: 'm'}}"), std::string("(\"m\", {})"));
    CHECK_EQ(bounds("{a: {$lt: 'm'}}"), std::string("[\"\", \"m\")"));
    CHECK_EQ(bounds("{a: {$gte: true}}"), std::string("[true, true]"));
    CHECK_EQ(bounds("{a: {b: 1}}"), std::string("[{ b: 1 }, { b: 1 }]"));
}

void testIn() {
    CHECK_EQ(bounds("{a: {$in: [3, 1, 'x', 1]}}"), std::string("[1, 1] [3, 3] [\"x\", \"x\"]"));
    CHECK_EQ(bounds("{a: {$in: []}}"), std::string(""));
    CHECK_EQ(bounds("{a: {$in: [1, /x/]}}"), std::string("<not indexable>"));
}

void testTightness() {
    Tightness tightness;
    bounds("{a: 5}", &tightness);
    CHECK(tightness == Tightness::kExact);
    // Null also matches missing fields, which other values can share the null key with.
    bounds("{a: null}", &tightness);
    CHECK(tightness == Tightness::kInexact);
    bounds("{a: {$in: [1, null]}}", &tightness);
    CHECK(tightness == Tightness::kInexact);
}

void testNotIndexable() {
    CHECK_EQ(bounds("{a: [1, 2]}"), std::string("<not indexable>"));
    CHECK_EQ(bounds("{a: /x/}"), std::string("<not indexable>"));
    CHECK_EQ(bounds("{a: {$gt: null}}"), std::string("<not indexable>"));
    CHECK_EQ(bounds("{a: {$exists: true}}"), std::string("<not indexable>"));
    CHECK_EQ(bounds("{a: {$ne: 1}}"), std::string("<not indexable>"));
}

void testIntersect() {
    using index_bounds_builder::intersect;
    CHECK_EQ(format(intersect(parseBounds("{a: {$gt: 3}}"), parseBounds("{a: {$lte: 7}}"))), std::string("(3, 7]"));
    CHECK_EQ(format(intersect(parseBounds("{a: {$gte: 3}}"), parseBounds("{a: {$lte: 3}}"))), std::string("[3, 3]"));
    CHECK_EQ(format(intersect(parseBounds("{a: {$gt: 3}}"), parseBounds("{a: {$lt: 3}}"))), std::string(""));
    CHECK_EQ(format(intersect(parseBounds("{a: {$in: [1, 4, 6, 9]}}"), parseBounds("{a: {$gt: 3}}"))),
             std::string("[4, 4] [6, 6] [9, 9]"));
    // Different types never overlap.
    CHECK_EQ(format(intersect(parseBounds("{a: {$gt: 3}}"), parseBounds("{a: {$lt: 'x'}}"))), std::string(""));
}

void testDirection() {
    const auto descending = index_bounds_builder::alignWithDirection(parseBounds("{a: {$in: [1, 2]}}"), -1);
    CHECK_EQ(format(descending), std::string("[2, 2] [1, 1]"));
    CHECK_EQ(format(index_bounds_builder::alignWithDirection(parseBounds("{a: {$gt: 3}}"), -1)), std::string("[inf, 3)"));
    CHECK(intervalContains(descending.front(), fromjson("{x: 2}").firstElement(), -1));

    IndexBounds bounds;
    bounds.fields.push_back(OrderedIntervalList{"a", descending});
    bounds.fields.push_back(OrderedIntervalList{"b", {Interval::allValues()}});
    CHECK_EQ(bounds.toBSON().toString(), std::string("{ a: [ \"[2, 2]\", \"[1, 1]\" ], b: [ \"[MinKey, MaxKey]\" ] }"));
}

} // namespace

int main() {
    testComparisons();
    testIn();
    testTightness();
    testNotIndexable();
    testIntersect();
    testDirection();
    return testing::report("index_bounds");
}
