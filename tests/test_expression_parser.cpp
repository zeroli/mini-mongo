#include <string>

#include "check.hpp"
#include "mongo/bson/json.h"
#include "mongo/db/matcher/expression_parser.h"

using namespace mongo;

namespace {

std::string canonical(const char* filter) {
    auto parsed = MatchExpressionParser::parse(fromjson(filter));
    if (!parsed.isOK()) {
        return "<error> " + parsed.getStatus().toString();
    }
    return parsed.getValue()->toString();
}

Status parseError(const char* filter) {
    return MatchExpressionParser::parse(fromjson(filter)).getStatus();
}

void testSerialization() {
    CHECK_EQ(canonical("{}"), std::string("{}"));
    CHECK_EQ(canonical("{a: 1}"), std::string("{ a: { $eq: 1 } }"));
    CHECK_EQ(canonical("{a: 1, b: {$gt: 2, $lt: 5}}"),
             std::string("{ $and: [ { a: { $eq: 1 } }, { b: { $gt: 2 } }, { b: { $lt: 5 } } ] }"));
    CHECK_EQ(canonical("{a: {$ne: 1}}"), std::string("{ a: { $not: { $eq: 1 } } }"));
    CHECK_EQ(canonical("{a: {$nin: [1, 2]}}"), std::string("{ a: { $not: { $in: [ 1, 2 ] } } }"));
    CHECK_EQ(canonical("{a: {$exists: false}}"), std::string("{ a: { $not: { $exists: true } } }"));
    CHECK_EQ(canonical("{a: {$not: {$gt: 1, $lt: 5}}}"), std::string("{ a: { $not: { $gt: 1, $lt: 5 } } }"));
    CHECK_EQ(canonical("{a: {$elemMatch: {$gt: 1, $lt: 3}}}"),
             std::string("{ a: { $elemMatch: { $gt: 1, $lt: 3 } } }"));
    CHECK_EQ(canonical("{a: {$elemMatch: {b: 1}}}"), std::string("{ a: { $elemMatch: { b: { $eq: 1 } } } }"));
    CHECK_EQ(canonical("{$or: [{a: 1}, {b: /x/i}]}"),
             std::string("{ $or: [ { a: { $eq: 1 } }, { b: { $regex: \"x\", $options: \"i\" } } ] }"));
    CHECK_EQ(canonical("{a: {$type: ['string', 16]}}"), std::string("{ a: { $type: [ \"string\", \"int\" ] } }"));
    CHECK_EQ(canonical("{a: {$size: 2}}"), std::string("{ a: { $size: 2 } }"));
    CHECK_EQ(canonical("{a: {$mod: [4, 1]}}"), std::string("{ a: { $mod: [ 4, 1 ] } }"));
    CHECK_EQ(canonical("{a: {$all: [1, 2]}}"), std::string("{ $and: [ { a: { $eq: 1 } }, { a: { $eq: 2 } } ] }"));
    CHECK_EQ(canonical("{'a.b': {$in: [1, /y/]}}"), std::string("{ a.b: { $in: [ 1, /y/ ] } }"));
    CHECK_EQ(canonical("{a: {b: 1}}"), std::string("{ a: { $eq: { b: 1 } } }"));
}

void testErrors() {
    struct Case {
        const char* filter;
        ErrorCodes::Error code;
        const char* reason;
    };
    const Case cases[] = {
        {"{$foo: 1}", ErrorCodes::BadValue, "unknown top level operator: $foo"},
        {"{$where: 'this.a > 1'}", ErrorCodes::BadValue, "unknown top level operator: $where"},
        {"{a: {$foo: 1}}", ErrorCodes::BadValue, "unknown operator: $foo"},
        {"{a: {$gt: 1, b: 2}}", ErrorCodes::BadValue, "unknown operator: b"},
        {"{$or: []}", ErrorCodes::BadValue, "$or argument must be a non-empty array"},
        {"{$or: 1}", ErrorCodes::BadValue, "$or must be an array"},
        {"{$and: [1]}", ErrorCodes::BadValue, "$and/$or/$nor entries need to be full objects"},
        {"{a: {$in: 1}}", ErrorCodes::BadValue, "$in needs an array"},
        {"{a: {$in: [{$gt: 1}]}}", ErrorCodes::BadValue, "cannot nest $ under $in"},
        {"{a: {$size: -1}}", ErrorCodes::BadValue, "$size may not be negative"},
        {"{a: {$size: 1.5}}", ErrorCodes::BadValue, "$size must be a whole number"},
        {"{a: {$size: 'x'}}", ErrorCodes::BadValue, "$size needs a number"},
        {"{a: {$mod: [1]}}", ErrorCodes::BadValue, "malformed mod, not enough elements"},
        {"{a: {$mod: [0, 1]}}", ErrorCodes::BadValue, "divisor cannot be 0"},
        {"{a: {$regex: 1}}", ErrorCodes::BadValue, "$regex has to be a string"},
        {"{a: {$options: 'i'}}", ErrorCodes::BadValue, "$options needs a $regex"},
        {"{a: {$regex: 'x', $options: 'q'}}", ErrorCodes::BadValue, "invalid flag in regex options: q"},
        {"{a: {$type: 'foo'}}", ErrorCodes::BadValue, "Unknown type name alias: foo"},
        {"{a: {$type: []}}", ErrorCodes::FailedToParse, "$type must match at least one type"},
        {"{a: {$not: 1}}", ErrorCodes::BadValue, "$not needs a regex or a document"},
        {"{a: {$not: {}}}", ErrorCodes::BadValue, "$not cannot be empty"},
        {"{a: {$elemMatch: 1}}", ErrorCodes::BadValue, "$elemMatch needs an Object"},
        {"{a: {$ne: /x/}}", ErrorCodes::BadValue, "Can't have regex as arg to $ne."},
        {"{a: {$all: 1}}", ErrorCodes::BadValue, "$all needs an array"},
        {"{a: undefined}", ErrorCodes::BadValue, "cannot compare to undefined"},
    };
    for (const Case& testCase : cases) {
        const Status status = parseError(testCase.filter);
        if (status.code() != testCase.code || status.reason() != testCase.reason) {
            std::cerr << "filter " << testCase.filter << " gave " << status << '\n';
        }
        CHECK_EQ(status.code(), testCase.code);
        CHECK_EQ(status.reason(), std::string(testCase.reason));
    }
    CHECK_EQ(parseError("{a: {$regex: '('}}").code(), ErrorCodes::BadValue);
}

void testDepthLimit() {
    // Each $not adds one level of filter nesting and one level of BSON nesting.
    std::string deep = "{$gt: 1}";
    for (int i = 0; i < 150; ++i) {
        deep = "{$not: " + deep + "}";
    }
    deep = "{a: " + deep + "}";
    const Status status = parseError(deep.c_str());
    CHECK_EQ(status.code(), ErrorCodes::BadValue);
    CHECK_EQ(status.reason(), std::string("exceeded depth limit of 100 when parsing filter"));
}

void testFilterOutlivesInput() {
    std::unique_ptr<MatchExpression> expression;
    {
        const BSONObj filter = fromjson("{a: {$in: ['x', 'y']}, b: {$gte: 'k'}}");
        expression = std::move(MatchExpressionParser::parse(filter)).getValue();
    }
    CHECK(expression->matchesBSON(fromjson("{a: 'y', b: 'z'}")));
}

} // namespace

int main() {
    testSerialization();
    testErrors();
    testDepthLimit();
    testFilterOutlivesInput();
    return testing::report("expression_parser");
}
