#include <string>

#include "check.hpp"
#include "mongo/bson/json.h"
#include "mongo/db/matcher/expression_parser.h"

using namespace mongo;

namespace {

bool matches(const char* filter, const char* doc, MatchDetails* details = nullptr) {
    auto parsed = MatchExpressionParser::parse(fromjson(filter));
    if (!parsed.isOK()) {
        std::cerr << "failed to parse " << filter << ": " << parsed.getStatus() << '\n';
        return false;
    }
    return parsed.getValue()->matchesBSON(fromjson(doc), details);
}

#define CHECK_MATCH(filter, doc)                                                      \
    do {                                                                              \
        if (!matches(filter, doc)) {                                                  \
            std::cerr << "expected " << filter << " to match " << doc << '\n';        \
        }                                                                             \
        CHECK(matches(filter, doc));                                                  \
    } while (0)

#define CHECK_NO_MATCH(filter, doc)                                                   \
    do {                                                                              \
        if (matches(filter, doc)) {                                                   \
            std::cerr << "expected " << filter << " not to match " << doc << '\n';    \
        }                                                                             \
        CHECK(!matches(filter, doc));                                                 \
    } while (0)

void testEquality() {
    CHECK_MATCH("{a: 1}", "{a: 1}");
    CHECK_MATCH("{a: 1}", "{a: 1.0}");
    CHECK_MATCH("{a: 1}", "{a: NumberLong(1)}");
    CHECK_NO_MATCH("{a: 1}", "{a: '1'}");
    CHECK_NO_MATCH("{a: 1}", "{}");
    CHECK_MATCH("{a: 'x', b: 2}", "{b: 2, a: 'x'}");
    CHECK_NO_MATCH("{a: 'x', b: 2}", "{a: 'x'}");
    CHECK_MATCH("{}", "{anything: 1}");
}

void testEqualityOnArrays() {
    // A scalar matches any element; an array matches the whole array or an element.
    CHECK_MATCH("{a: 1}", "{a: [1, 2]}");
    CHECK_NO_MATCH("{a: 1}", "{a: [2, 3]}");
    CHECK_NO_MATCH("{a: 1}", "{a: [[1]]}");
    CHECK_MATCH("{a: [1, 2]}", "{a: [1, 2]}");
    CHECK_MATCH("{a: [1, 2]}", "{a: [[1, 2], 3]}");
    CHECK_NO_MATCH("{a: [1, 2]}", "{a: [2, 1]}");
}

void testEqualityOnEmbeddedDocuments() {
    CHECK_MATCH("{a: {b: 1}}", "{a: {b: 1}}");
    CHECK_MATCH("{a: {b: 1}}", "{a: {b: 1.0}}");
    CHECK_NO_MATCH("{a: {b: 1}}", "{a: {b: 1, c: 2}}");
    CHECK_NO_MATCH("{a: {b: 1, c: 2}}", "{a: {c: 2, b: 1}}");
}

void testDottedPaths() {
    CHECK_MATCH("{'a.b': 1}", "{a: {b: 1}}");
    CHECK_MATCH("{'a.b': 1}", "{a: [{b: 1}]}");
    CHECK_MATCH("{'a.b': 1}", "{a: [{b: [0, 1]}]}");
    CHECK_NO_MATCH("{'a.b': 1}", "{a: [[{b: 1}]]}");
    CHECK_NO_MATCH("{'a.b': 1}", "{a: {b: {c: 1}}}");
    CHECK_MATCH("{'a.1': 5}", "{a: [4, 5]}");
    CHECK_NO_MATCH("{'a.1': 5}", "{a: [5, 4]}");
    CHECK_MATCH("{'a.0.b': 1}", "{a: [{b: 1}, {b: 2}]}");
    CHECK_NO_MATCH("{'a.0.b': 1}", "{a: [{b: 2}, {b: 1}]}");
    CHECK_MATCH("{'a.0': 7}", "{a: [{'0': 7}]}");
}

void testNullAndMissing() {
    CHECK_MATCH("{a: null}", "{}");
    CHECK_MATCH("{a: null}", "{a: null}");
    CHECK_MATCH("{a: null}", "{a: undefined}");
    CHECK_NO_MATCH("{a: null}", "{a: 0}");
    CHECK_MATCH("{a: null}", "{a: [null, 1]}");
    CHECK_NO_MATCH("{a: null}", "{a: [1]}");
    CHECK_MATCH("{'a.b': null}", "{a: [{b: 1}, {c: 2}]}");
    CHECK_MATCH("{'a.b': null}", "{a: 5}");
    CHECK_NO_MATCH("{'a.b': null}", "{a: []}");
    CHECK_NO_MATCH("{a: {$ne: null}}", "{}");
    CHECK_MATCH("{a: {$ne: null}}", "{a: 1}");
}

void testComparisons() {
    CHECK_MATCH("{a: {$gt: 5}}", "{a: 6}");
    CHECK_MATCH("{a: {$gt: 5}}", "{a: 5.5}");
    CHECK_MATCH("{a: {$gt: 5}}", "{a: NumberLong(6)}");
    CHECK_NO_MATCH("{a: {$gt: 5}}", "{a: 5}");
    CHECK_MATCH("{a: {$gte: 5}}", "{a: 5}");
    CHECK_MATCH("{a: {$lt: 5}}", "{a: -1}");
    CHECK_MATCH("{a: {$lte: 5}}", "{a: 5.0}");
    // Type bracketing: numbers never compare with strings.
    CHECK_NO_MATCH("{a: {$gt: 5}}", "{a: 'z'}");
    CHECK_NO_MATCH("{a: {$lt: 5}}", "{a: 'a'}");
    CHECK_NO_MATCH("{a: {$gt: 5}}", "{}");
    CHECK_MATCH("{a: {$lt: 'b'}}", "{a: 'a'}");
    CHECK_NO_MATCH("{a: {$lt: 'b'}}", "{a: 1}");
    CHECK_MATCH("{a: {$gt: new Date(0)}}", "{a: new Date(5)}");
    CHECK_NO_MATCH("{a: {$gt: new Date(0)}}", "{a: 5}");
    CHECK_MATCH("{a: {$gte: null}}", "{}");
    CHECK_NO_MATCH("{a: {$gt: null}}", "{a: null}");
    CHECK_MATCH("{a: {$gt: {$minKey: 1}}}", "{a: 'x'}");
    CHECK_MATCH("{a: {$lt: {$maxKey: 1}}}", "{a: {b: 1}}");
}

void testComparisonsOnArrays() {
    CHECK_MATCH("{a: {$gt: 5}}", "{a: [1, 10]}");
    // Each condition may be satisfied by a different element...
    CHECK_MATCH("{a: {$gt: 2, $lt: 4}}", "{a: [1, 5]}");
    CHECK_MATCH("{a: {$gt: 2, $lt: 4}}", "{a: [3]}");
    CHECK_NO_MATCH("{a: {$gt: 2, $lt: 4}}", "{a: [5, 6]}");
    // ...unless $elemMatch requires one element to satisfy all of them.
    CHECK_NO_MATCH("{a: {$elemMatch: {$gt: 2, $lt: 4}}}", "{a: [1, 5]}");
    CHECK_MATCH("{a: {$elemMatch: {$gt: 2, $lt: 4}}}", "{a: [1, 3]}");
    CHECK_NO_MATCH("{a: {$elemMatch: {$gt: 2, $lt: 4}}}", "{a: 3}");
}

void testNaN() {
    CHECK_MATCH("{a: NaN}", "{a: NaN}");
    CHECK_MATCH("{a: {$gte: NaN}}", "{a: NaN}");
    CHECK_NO_MATCH("{a: {$gte: NaN}}", "{a: 1}");
    CHECK_NO_MATCH("{a: {$lt: 1}}", "{a: NaN}");
    CHECK_NO_MATCH("{a: {$gt: NaN}}", "{a: NaN}");
}

void testNegations() {
    CHECK_MATCH("{a: {$ne: 1}}", "{a: 2}");
    CHECK_MATCH("{a: {$ne: 1}}", "{}");
    CHECK_NO_MATCH("{a: {$ne: 1}}", "{a: [1, 2]}");
    CHECK_MATCH("{a: {$ne: 1}}", "{a: [2, 3]}");
    CHECK_MATCH("{a: {$nin: [1, 2]}}", "{a: 3}");
    CHECK_NO_MATCH("{a: {$nin: [1, 2]}}", "{a: [3, 1]}");
    CHECK_MATCH("{a: {$nin: [1, 2]}}", "{}");
    CHECK_MATCH("{a: {$not: {$gt: 5}}}", "{a: 3}");
    CHECK_NO_MATCH("{a: {$not: {$gt: 5}}}", "{a: 7}");
    CHECK_MATCH("{a: {$not: {$gt: 5}}}", "{}");
    CHECK_MATCH("{a: {$not: {$gt: 5}}}", "{a: 'x'}");
    CHECK_NO_MATCH("{a: {$not: /^x/}}", "{a: 'xyz'}");
    CHECK_MATCH("{a: {$not: /^x/}}", "{a: 'abc'}");
}

void testIn() {
    CHECK_MATCH("{a: {$in: [1, 'x', null]}}", "{a: 'x'}");
    CHECK_MATCH("{a: {$in: [1, 'x', null]}}", "{}");
    CHECK_MATCH("{a: {$in: [1, 'x', null]}}", "{a: [5, 1]}");
    CHECK_NO_MATCH("{a: {$in: [1, 'x', null]}}", "{a: 2}");
    CHECK_MATCH("{a: {$in: [/^ab/, 3]}}", "{a: 'abc'}");
    CHECK_MATCH("{a: {$in: [/^ab/, 3]}}", "{a: 3.0}");
    CHECK_NO_MATCH("{a: {$in: [/^ab/, 3]}}", "{a: 'b'}");
    CHECK_NO_MATCH("{a: {$in: []}}", "{a: 1}");
}

void testExists() {
    CHECK_MATCH("{a: {$exists: true}}", "{a: null}");
    CHECK_NO_MATCH("{a: {$exists: true}}", "{}");
    CHECK_MATCH("{'a.b': {$exists: true}}", "{a: [{c: 1}, {b: 2}]}");
    CHECK_NO_MATCH("{'a.b': {$exists: true}}", "{a: [{c: 1}]}");
    CHECK_NO_MATCH("{'a.b': {$exists: true}}", "{a: []}");
    CHECK_MATCH("{a: {$exists: false}}", "{}");
    CHECK_NO_MATCH("{a: {$exists: false}}", "{a: 1}");
    CHECK_MATCH("{a: {$exists: 0}}", "{}");
}

void testType() {
    CHECK_MATCH("{a: {$type: 'string'}}", "{a: 'x'}");
    CHECK_NO_MATCH("{a: {$type: 'string'}}", "{a: 1}");
    CHECK_MATCH("{a: {$type: 'string'}}", "{a: ['x']}");
    CHECK_NO_MATCH("{a: {$type: 'string'}}", "{}");
    CHECK_MATCH("{a: {$type: 'number'}}", "{a: NumberLong(5)}");
    CHECK_MATCH("{a: {$type: 'number'}}", "{a: 1.5}");
    CHECK_MATCH("{a: {$type: 'array'}}", "{a: []}");
    CHECK_MATCH("{a: {$type: 'array'}}", "{a: [1]}");
    CHECK_NO_MATCH("{a: {$type: 'array'}}", "{a: 1}");
    CHECK_MATCH("{a: {$type: 2}}", "{a: 'x'}");
    CHECK_MATCH("{a: {$type: ['int', 'null']}}", "{a: null}");
    CHECK_MATCH("{a: {$type: 'objectId'}}", "{a: ObjectId('507f1f77bcf86cd799439011')}");
}

void testSize() {
    CHECK_MATCH("{a: {$size: 2}}", "{a: [1, 2]}");
    CHECK_NO_MATCH("{a: {$size: 2}}", "{a: [1]}");
    CHECK_NO_MATCH("{a: {$size: 2}}", "{a: 2}");
    CHECK_NO_MATCH("{a: {$size: 2}}", "{a: [[1, 2]]}");
    CHECK_MATCH("{a: {$size: 0}}", "{a: []}");
    CHECK_MATCH("{'a.b': {$size: 1}}", "{a: [{b: [1]}]}");
}

void testAll() {
    CHECK_MATCH("{a: {$all: [1, 2]}}", "{a: [2, 3, 1]}");
    CHECK_NO_MATCH("{a: {$all: [1, 2]}}", "{a: [1]}");
    CHECK_MATCH("{a: {$all: [1]}}", "{a: 1}");
    CHECK_NO_MATCH("{a: {$all: []}}", "{a: [1]}");
    CHECK_MATCH("{a: {$all: [{$elemMatch: {x: 1}}, {$elemMatch: {y: 2}}]}}", "{a: [{x: 1}, {y: 2}]}");
    CHECK_NO_MATCH("{a: {$all: [{$elemMatch: {x: 1}}, {$elemMatch: {y: 2}}]}}", "{a: [{x: 1}]}");
}

void testElemMatchObject() {
    CHECK_MATCH("{a: {$elemMatch: {b: 1, c: 2}}}", "{a: [{b: 1, c: 2}]}");
    CHECK_NO_MATCH("{a: {$elemMatch: {b: 1, c: 2}}}", "{a: [{b: 1}, {c: 2}]}");
    // Without $elemMatch the conditions may hold for different elements.
    CHECK_MATCH("{'a.b': 1, 'a.c': 2}", "{a: [{b: 1}, {c: 2}]}");
    CHECK_MATCH("{a: {$elemMatch: {$or: [{b: 1}, {c: 2}]}}}", "{a: [{c: 2}]}");
    CHECK_NO_MATCH("{a: {$elemMatch: {b: 1}}}", "{a: {b: 1}}");
}

void testRegex() {
    CHECK_MATCH("{a: /^al/i}", "{a: 'Alice'}");
    CHECK_NO_MATCH("{a: /^al/i}", "{a: 'bob'}");
    CHECK_MATCH("{a: /^al/i}", "{a: ['x', 'alan']}");
    CHECK_NO_MATCH("{a: /^al/i}", "{a: 5}");
    CHECK_MATCH("{a: {$regex: '^al', $options: 'i'}}", "{a: 'ALAN'}");
    CHECK_MATCH("{a: {$regex: /b/}}", "{a: 'abc'}");
    CHECK_MATCH("{a: /x/}", "{a: /x/}");
    CHECK_NO_MATCH("{a: /x/}", "{a: /x/i}");
    CHECK_MATCH("{a: {$regex: '^b', $options: 'm'}}", "{a: 'a\\nb'}");
    CHECK_NO_MATCH("{a: {$regex: '^b'}}", "{a: 'a\\nb'}");
}

void testMod() {
    CHECK_MATCH("{a: {$mod: [4, 1]}}", "{a: 5}");
    CHECK_MATCH("{a: {$mod: [4, 1]}}", "{a: 5.9}");
    CHECK_NO_MATCH("{a: {$mod: [4, 1]}}", "{a: 6}");
    CHECK_NO_MATCH("{a: {$mod: [4, 1]}}", "{a: '5'}");
}

void testLogical() {
    CHECK_MATCH("{$or: [{a: 1}, {b: 2}]}", "{b: 2}");
    CHECK_NO_MATCH("{$or: [{a: 1}, {b: 2}]}", "{c: 3}");
    CHECK_MATCH("{$and: [{a: {$gt: 1}}, {a: {$lt: 3}}]}", "{a: 2}");
    CHECK_MATCH("{$nor: [{a: 1}, {b: 2}]}", "{c: 1}");
    CHECK_NO_MATCH("{$nor: [{a: 1}, {b: 2}]}", "{a: 1}");
    CHECK_MATCH("{$or: [{a: 1}, {$and: [{b: 2}, {c: 3}]}]}", "{b: 2, c: 3}");
    CHECK_NO_MATCH("{$alwaysFalse: 1}", "{}");
    CHECK_MATCH("{$alwaysTrue: 1}", "{}");
    CHECK_MATCH("{a: 1, $comment: 'ignored'}", "{a: 1}");
}

std::string elemMatchKey(const char* filter, const char* doc) {
    MatchDetails details;
    details.requestElemMatchKey();
    if (!matches(filter, doc, &details)) {
        return "<no match>";
    }
    return details.hasElemMatchKey() ? details.elemMatchKey() : "<none>";
}

void testElemMatchKey() {
    CHECK_EQ(elemMatchKey("{grades: {$gt: 90}}", "{grades: [80, 95]}"), std::string("1"));
    CHECK_EQ(elemMatchKey("{'items.qty': {$gt: 5}}", "{items: [{qty: 1}, {qty: 7}]}"), std::string("1"));
    CHECK_EQ(elemMatchKey("{a: {$elemMatch: {b: 1}}}", "{a: [{b: 0}, {b: 1}]}"), std::string("1"));
    CHECK_EQ(elemMatchKey("{a: 1}", "{a: 1}"), std::string("<none>"));
    CHECK_EQ(elemMatchKey("{a: 3}", "{a: [1, 2]}"), std::string("<no match>"));
}

} // namespace

int main() {
    testEquality();
    testEqualityOnArrays();
    testEqualityOnEmbeddedDocuments();
    testDottedPaths();
    testNullAndMissing();
    testComparisons();
    testComparisonsOnArrays();
    testNaN();
    testNegations();
    testIn();
    testExists();
    testType();
    testSize();
    testAll();
    testElemMatchObject();
    testRegex();
    testMod();
    testLogical();
    testElemMatchKey();
    return testing::report("matcher");
}
