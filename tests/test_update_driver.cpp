#include <string>

#include "check.hpp"
#include "mongo/bson/json.h"
#include "mongo/db/matcher/expression_parser.h"
#include "mongo/db/update/update_driver.h"

using namespace mongo;

namespace {

// Applies `update` to `doc`; renders the result, or "<code>: <reason>" on failure.
std::string update(const char* doc, const char* updateSpec, const char* matchedField = "", bool isInsert = false) {
    auto driver = UpdateDriver::parse(fromjson(updateSpec));
    if (!driver.isOK()) {
        return driver.getStatus().toString();
    }
    auto result = driver.getValue()->apply(fromjson(doc), matchedField, isInsert);
    return result.isOK() ? result.getValue().toString() : result.getStatus().toString();
}

std::string upsertDoc(const char* query, const char* updateSpec) {
    auto driver = UpdateDriver::parse(fromjson(updateSpec)).getValue();
    auto expression = MatchExpressionParser::parse(fromjson(query)).getValue();
    auto result = driver->makeUpsertDocument(*expression);
    return result.isOK() ? result.getValue().toString() : result.getStatus().toString();
}

void testSet() {
    CHECK_EQ(update("{_id: 1, a: 1}", "{$set: {a: 2}}"), std::string("{ _id: 1, a: 2 }"));
    // New fields are appended in sorted order.
    CHECK_EQ(update("{_id: 1}", "{$set: {b: 1, a: 2}}"), std::string("{ _id: 1, a: 2, b: 1 }"));
    CHECK_EQ(update("{_id: 1, z: 0}", "{$set: {'x.y.z': 1}}"), std::string("{ _id: 1, z: 0, x: { y: { z: 1 } } }"));
    CHECK_EQ(update("{a: {b: 1, c: 2}}", "{$set: {'a.c': 3, 'a.d': 4}}"), std::string("{ a: { b: 1, c: 3, d: 4 } }"));
    CHECK_EQ(update("{a: 5}", "{$set: {'a.b': 1}}"),
             std::string("PathNotViable: Cannot create field 'b' in element {a: 5}"));
    CHECK_EQ(update("{a: [1, 2]}", "{$set: {'a.1': 9}}"), std::string("{ a: [ 1, 9 ] }"));
    CHECK_EQ(update("{a: [1]}", "{$set: {'a.3': 9}}"), std::string("{ a: [ 1, null, null, 9 ] }"));
    CHECK_EQ(update("{a: [{b: 1}]}", "{$set: {'a.b': 2}}"),
             std::string("PathNotViable: Cannot create field 'b' in element {a: [ { b: 1 } ]}"));
    CHECK_EQ(update("{}", "{$set: {'a.0': 1}}"), std::string("{ a: { 0: 1 } }"));
    CHECK_EQ(update("{a: 1}", "{$set: {}}"), std::string("{ a: 1 }"));
}

void testPositional() {
    CHECK_EQ(update("{a: [1, 2, 3]}", "{$set: {'a.$': 9}}", "1"), std::string("{ a: [ 1, 9, 3 ] }"));
    CHECK_EQ(update("{a: [{b: 1}, {b: 2}]}", "{$inc: {'a.$.b': 10}}", "1"), std::string("{ a: [ { b: 1 }, { b: 12 } ] }"));
    CHECK_EQ(update("{a: [1, 2, 3]}", "{$set: {'a.$': 9}}"),
             std::string("BadValue: The positional operator did not find the match needed from the query."));
    CHECK_EQ(update("{a: [{b: 1}, {b: 2}]}", "{$set: {'a.$[].b': 0}}"), std::string("{ a: [ { b: 0 }, { b: 0 } ] }"));
    CHECK_EQ(update("{a: [1, 2]}", "{$inc: {'a.$[]': 10}}"), std::string("{ a: [ 11, 12 ] }"));
    CHECK_EQ(update("{}", "{$set: {'a.$[].b': 0}}"),
             std::string("BadValue: The path 'a' must exist in the document in order to apply array updates."));
}

void testUnset() {
    CHECK_EQ(update("{_id: 1, a: 1, b: 2}", "{$unset: {a: ''}}"), std::string("{ _id: 1, b: 2 }"));
    CHECK_EQ(update("{a: 1}", "{$unset: {'x.y': 1}}"), std::string("{ a: 1 }"));
    // Array elements become null so that later elements keep their positions.
    CHECK_EQ(update("{a: [1, 2]}", "{$unset: {'a.0': 1}}"), std::string("{ a: [ null, 2 ] }"));
    CHECK_EQ(update("{a: 5}", "{$unset: {'a.b': 1}}"), std::string("{ a: 5 }"));
    CHECK_EQ(update("{a: {b: 1, c: 2}}", "{$unset: {'a.b': 1}}"), std::string("{ a: { c: 2 } }"));
}

void testArithmetic() {
    CHECK_EQ(update("{a: 1}", "{$inc: {a: 2}}"), std::string("{ a: 3 }"));
    CHECK_EQ(update("{a: 1}", "{$inc: {a: 1.5}}"), std::string("{ a: 2.5 }"));
    CHECK_EQ(update("{}", "{$inc: {a: 5}}"), std::string("{ a: 5 }"));
    CHECK_EQ(update("{a: 1}", "{$inc: {a: -1}}"), std::string("{ a: 0 }"));
    // int + int overflows into a long; long overflow is an error.
    const std::string promoted = update("{a: 2147483647}", "{$inc: {a: 1}}");
    CHECK_EQ(promoted, std::string("{ a: 2147483648 }"));
    CHECK_EQ(fromjson("{a: 2147483647}")["a"].type(), NumberInt);
    CHECK_EQ(update("{_id: 1, a: NumberLong('9223372036854775807')}", "{$inc: {a: 1}}"),
             std::string("BadValue: Failed to apply $inc operations to current value (9223372036854775807) for document {_id: 1}"));
    CHECK_EQ(update("{_id: 1, a: 'x'}", "{$inc: {a: 1}}"),
             std::string("TypeMismatch: Cannot apply $inc to a value of non-numeric type. {_id: 1} has the field 'a' of "
                         "non-numeric type string"));
    CHECK_EQ(update("{}", "{$inc: {a: 'x'}}"), std::string("TypeMismatch: Cannot increment with non-numeric argument: {a: \"x\"}"));
    CHECK_EQ(update("{a: 2}", "{$mul: {a: 3}}"), std::string("{ a: 6 }"));
    CHECK_EQ(update("{a: 2}", "{$mul: {a: 0.5}}"), std::string("{ a: 1.0 }"));
    CHECK_EQ(update("{}", "{$mul: {a: 3}}"), std::string("{ a: 0 }"));
    CHECK_EQ(update("{}", "{$mul: {a: 3.0}}"), std::string("{ a: 0.0 }"));
}

void testMinMax() {
    CHECK_EQ(update("{a: 5}", "{$min: {a: 3}}"), std::string("{ a: 3 }"));
    CHECK_EQ(update("{a: 5}", "{$min: {a: 7}}"), std::string("{ a: 5 }"));
    CHECK_EQ(update("{a: 5}", "{$max: {a: 7}}"), std::string("{ a: 7 }"));
    CHECK_EQ(update("{}", "{$max: {a: 1}}"), std::string("{ a: 1 }"));
    // Cross-type: numbers sort before strings.
    CHECK_EQ(update("{a: 'x'}", "{$min: {a: 1}}"), std::string("{ a: 1 }"));
}

void testRename() {
    CHECK_EQ(update("{_id: 1, a: 1, b: 2}", "{$rename: {a: 'c'}}"), std::string("{ _id: 1, b: 2, c: 1 }"));
    CHECK_EQ(update("{a: {b: 1}}", "{$rename: {'a.b': 'x.y'}}"), std::string("{ a: {}, x: { y: 1 } }"));
    CHECK_EQ(update("{b: 2}", "{$rename: {a: 'c'}}"), std::string("{ b: 2 }"));
    CHECK_EQ(update("{a: [{b: 1}]}", "{$rename: {'a.b': 'c'}}"),
             std::string("BadValue: The source field cannot be an array element, 'a.b' in doc with a: [ { b: 1 } ]"));
    CHECK_EQ(update("{a: 1, c: [{}]}", "{$rename: {a: 'c.d'}}"),
             std::string("BadValue: The destination field cannot be an array element, 'c.d' in doc with c: [ {} ]"));
    CHECK_EQ(update("{a: 1}", "{$rename: {a: 'a'}}"),
             std::string("BadValue: The source and target field for $rename must differ: a"));
    CHECK_EQ(update("{a: 1}", "{$rename: {a: 'a.b'}}"),
             std::string("BadValue: The source and target field for $rename must not be on the same path: a: \"a.b\""));
    CHECK_EQ(update("{a: 1}", "{$rename: {a: 1}}"), std::string("BadValue: The 'to' field for $rename must be a string: a: 1"));
}

void testPush() {
    CHECK_EQ(update("{a: [1]}", "{$push: {a: 2}}"), std::string("{ a: [ 1, 2 ] }"));
    CHECK_EQ(update("{}", "{$push: {a: 1}}"), std::string("{ a: [ 1 ] }"));
    CHECK_EQ(update("{a: []}", "{$push: {a: {b: 1}}}"), std::string("{ a: [ { b: 1 } ] }"));
    CHECK_EQ(update("{_id: 1, a: 1}", "{$push: {a: 2}}"),
             std::string("BadValue: The field 'a' must be an array but is of type int in document {_id: 1}"));
    CHECK_EQ(update("{a: [5, 1]}", "{$push: {a: {$each: [3, 4], $sort: 1, $slice: 3}}}"), std::string("{ a: [ 1, 3, 4 ] }"));
    CHECK_EQ(update("{a: [1, 2]}", "{$push: {a: {$each: [9], $position: 0}}}"), std::string("{ a: [ 9, 1, 2 ] }"));
    CHECK_EQ(update("{a: [1, 2]}", "{$push: {a: {$each: [9], $position: -1}}}"), std::string("{ a: [ 1, 9, 2 ] }"));
    CHECK_EQ(update("{a: [{s: 2}, {s: 1}]}", "{$push: {a: {$each: [{s: 3}], $sort: {s: -1}}}}"),
             std::string("{ a: [ { s: 3 }, { s: 2 }, { s: 1 } ] }"));
    CHECK_EQ(update("{a: [1, 2, 3]}", "{$push: {a: {$each: [], $slice: -2}}}"), std::string("{ a: [ 2, 3 ] }"));
    CHECK_EQ(update("{}", "{$push: {a: {$each: 1}}}"),
             std::string("BadValue: The argument to $each in $push must be an array but it was of type: int"));
    CHECK_EQ(update("{}", "{$push: {a: {$each: [1], $foo: 1}}}"), std::string("BadValue: Unrecognized clause in $push: $foo"));
}

void testAddToSet() {
    CHECK_EQ(update("{a: [1, 2]}", "{$addToSet: {a: 2}}"), std::string("{ a: [ 1, 2 ] }"));
    CHECK_EQ(update("{a: [1, 2]}", "{$addToSet: {a: 2.0}}"), std::string("{ a: [ 1, 2 ] }"));
    CHECK_EQ(update("{a: [1, 2]}", "{$addToSet: {a: 3}}"), std::string("{ a: [ 1, 2, 3 ] }"));
    CHECK_EQ(update("{}", "{$addToSet: {a: {$each: [1, 1, 2]}}}"), std::string("{ a: [ 1, 2 ] }"));
    CHECK_EQ(update("{a: 5}", "{$addToSet: {a: 1}}"),
             std::string("BadValue: Cannot apply $addToSet to a non-array field. Field named 'a' has a non-array type int"));
}

void testPullAndPop() {
    CHECK_EQ(update("{a: [1, 2, 3, 2]}", "{$pull: {a: 2}}"), std::string("{ a: [ 1, 3 ] }"));
    CHECK_EQ(update("{a: [1, 5, 9]}", "{$pull: {a: {$gte: 5}}}"), std::string("{ a: [ 1 ] }"));
    CHECK_EQ(update("{a: [{x: 1, y: 1}, {x: 2}]}", "{$pull: {a: {x: 1}}}"), std::string("{ a: [ { x: 2 } ] }"));
    CHECK_EQ(update("{a: ['apple', 'beet']}", "{$pull: {a: /^a/}}"), std::string("{ a: [ \"beet\" ] }"));
    CHECK_EQ(update("{a: [[1], 1]}", "{$pull: {a: 1}}"), std::string("{ a: [ [ 1 ] ] }"));
    CHECK_EQ(update("{}", "{$pull: {a: 1}}"), std::string("{}"));
    CHECK_EQ(update("{a: [1, 2, 3, 1]}", "{$pullAll: {a: [1, 2]}}"), std::string("{ a: [ 3 ] }"));
    CHECK_EQ(update("{a: [1, 2, 3]}", "{$pop: {a: 1}}"), std::string("{ a: [ 1, 2 ] }"));
    CHECK_EQ(update("{a: [1, 2, 3]}", "{$pop: {a: -1}}"), std::string("{ a: [ 2, 3 ] }"));
    CHECK_EQ(update("{a: []}", "{$pop: {a: 1}}"), std::string("{ a: [] }"));
    CHECK_EQ(update("{a: [1]}", "{$pop: {a: 2}}"), std::string("FailedToParse: $pop expects 1 or -1, found: 2"));
}

void testSetOnInsertAndCurrentDate() {
    CHECK_EQ(update("{}", "{$setOnInsert: {a: 1}}"), std::string("{}"));
    CHECK_EQ(update("{}", "{$setOnInsert: {'x.y': 1}}"), std::string("{}"));
    CHECK_EQ(update("{}", "{$setOnInsert: {a: 1}}", "", true), std::string("{ a: 1 }"));

    auto driver = UpdateDriver::parse(fromjson("{$currentDate: {d: true, t: {$type: 'timestamp'}}}")).getValue();
    const BSONObj result = driver->apply(BSONObj(), "", false).getValue();
    CHECK_EQ(result["d"].type(), Date);
    CHECK_EQ(result["t"].type(), bsonTimestamp);
    CHECK(result["d"].Date().toMillisSinceEpoch() > 1'700'000'000'000LL);
}

void testParseErrors() {
    CHECK_EQ(update("{}", "{$foo: {a: 1}}"),
             std::string("FailedToParse: Unknown modifier: $foo. Expected a valid update modifier or pipeline-style "
                         "update specified as an array"));
    CHECK_EQ(update("{}", "{$set: {a: 1}, b: 2}"),
             std::string("FailedToParse: Unknown modifier: b. Expected a valid update modifier or pipeline-style "
                         "update specified as an array"));
    CHECK_EQ(update("{}", "{$set: 1}"),
             std::string("FailedToParse: Modifiers operate on fields but we found type int instead. For example: "
                         "{$mod: {<field>: ...}} not {$set: 1}"));
    CHECK_EQ(update("{}", "{$set: {a: 1, 'a.b': 2}}"),
             std::string("ConflictingUpdateOperators: Updating the path 'a.b' would create a conflict at 'a'"));
    CHECK_EQ(update("{}", "{$set: {'a.b': 1}, $inc: {a: 1}}"),
             std::string("ConflictingUpdateOperators: Updating the path 'a' would create a conflict at 'a'"));
    CHECK_EQ(update("{}", "{$set: {a: 1}, $unset: {a: 1}}"),
             std::string("ConflictingUpdateOperators: Updating the path 'a' would create a conflict at 'a'"));
    CHECK_EQ(update("{}", "{$set: {'': 1}}"), std::string("EmptyFieldName: An empty update path is not valid."));
    CHECK_EQ(update("{}", "{$set: {'a..b': 1}}").substr(0, 15), std::string("EmptyFieldName:"));
    CHECK_EQ(update("{}", "{$set: {'$.a': 1}}"),
             std::string("BadValue: Cannot have positional (i.e. '$') element in the first component in path '$.a'"));
    CHECK_EQ(update("{}", "{$set: {'a.$.b.$': 1}}"),
             std::string("BadValue: Too many positional (i.e. '$') elements found in path 'a.$.b.$'"));
    CHECK_EQ(update("{}", "{$set: {'a.$x': 1}}"),
             std::string("DollarPrefixedFieldName: The dollar ($) prefixed field '$x' in 'a.$x' is not valid for storage."));
    CHECK_EQ(update("{}", "{$set: {'a.$[i]': 1}}").substr(0, 15), std::string("NotImplemented:"));
}

void testReplacement() {
    CHECK_EQ(update("{_id: 1, a: 1}", "{b: 2}"), std::string("{ _id: 1, b: 2 }"));
    CHECK_EQ(update("{_id: 1, a: 1}", "{b: 2, _id: 1}"), std::string("{ _id: 1, b: 2 }"));
    CHECK_EQ(update("{_id: 1, a: 1}", "{}"), std::string("{ _id: 1 }"));
    CHECK_EQ(update("{_id: 1}", "{a: 1, $set: {b: 1}}").substr(0, 24), std::string("DollarPrefixedFieldName:"));
}

void testUpsertDocument() {
    CHECK_EQ(upsertDoc("{a: 1, 'b.c': 2, d: {$gt: 1}}", "{$set: {e: 3}}"), std::string("{ a: 1, b: { c: 2 }, e: 3 }"));
    CHECK_EQ(upsertDoc("{a: 1}", "{$setOnInsert: {f: 1}, $inc: {n: 1}}"), std::string("{ a: 1, f: 1, n: 1 }"));
    CHECK_EQ(upsertDoc("{$and: [{a: 1}, {b: 2}]}", "{$set: {c: 3}}"), std::string("{ a: 1, b: 2, c: 3 }"));
    CHECK_EQ(upsertDoc("{_id: 7, a: 1}", "{b: 2}"), std::string("{ _id: 7, b: 2 }"));
    CHECK_EQ(upsertDoc("{a: /x/, b: {$in: [1, 2]}}", "{$set: {c: 1}}"), std::string("{ c: 1 }"));
}

} // namespace

int main() {
    testSet();
    testPositional();
    testUnset();
    testArithmetic();
    testMinMax();
    testRename();
    testPush();
    testAddToSet();
    testPullAndPop();
    testSetOnInsertAndCurrentDate();
    testParseErrors();
    testReplacement();
    testUpsertDocument();
    return testing::report("update_driver");
}
