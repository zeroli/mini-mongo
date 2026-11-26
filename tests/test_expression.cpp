#include <string>

#include "check.hpp"
#include "mongo/bson/json.h"
#include "mongo/db/pipeline/expression.h"
#include "mongo/db/pipeline/projection_executor.h"

using namespace mongo;

namespace {

const BSONObj kDoc = fromjson(
    "{_id: 1, a: 5, b: 2.5, n: NumberLong(10), s: 'Hello', t: null, arr: [1, 2, 3],"
    " items: [{price: 1, qty: 2}, {price: 3}, 7], sub: {x: 1, y: {z: 'deep'}}, d: {$date: 1000}}");

// The expression's result on kDoc, e.g. "7.5", or "Code: message" on error.
std::string eval(const char* spec, const BSONObj& doc = kDoc) {
    try {
        const BSONObj wrapper = fromjson(std::string("{e: ") + spec + "}");
        return Expression::parseOperand(wrapper.firstElement())->evaluate(doc).toString();
    } catch (const DBException& exception) {
        return std::to_string(exception.code()) + ": " + exception.reason();
    }
}

void testFieldPathsAndVariables() {
    CHECK_EQ(eval("'$a'"), std::string("5"));
    CHECK_EQ(eval("'$sub.y.z'"), std::string("\"deep\""));
    CHECK_EQ(eval("'$missing'"), std::string("MISSING"));
    // A path through an array collects the values it reaches; non-objects contribute nothing.
    CHECK_EQ(eval("'$items.price'"), std::string("[ 1, 3 ]"));
    CHECK_EQ(eval("'$items.qty'"), std::string("[ 2 ]"));
    CHECK_EQ(eval("'$$ROOT.sub.x'"), std::string("1"));
    CHECK_EQ(eval("'$$CURRENT.a'"), std::string("5"));
    CHECK_EQ(eval("'$$REMOVE'"), std::string("MISSING"));
    CHECK_EQ(eval("'$$nope'"), std::string("17276: Use of undefined variable: nope"));
    CHECK_EQ(eval("'$'"), std::string("16872: '$' by itself is not a valid FieldPath"));
    CHECK_EQ(eval("'$a..b'"), std::string("15998: FieldPath field names may not be empty strings."));
}

void testLiteralsObjectsArrays() {
    CHECK_EQ(eval("'text'"), std::string("\"text\""));
    CHECK_EQ(eval("{$literal: '$a'}"), std::string("\"$a\""));
    CHECK_EQ(eval("{total: '$a', none: '$missing', k: 1}"), std::string("{ total: 5, k: 1 }"));
    // Missing values become null inside arrays.
    CHECK_EQ(eval("['$a', '$missing']"), std::string("[ 5, null ]"));
    CHECK_EQ(eval("{$add: [1], $sub: 2}"),
             std::string("15983: an expression specification must contain exactly one field, the name of the "
                         "expression. Found 2 fields in { $add: [ 1 ], $sub: 2 }"));
    CHECK_EQ(eval("{$median: 1}"), std::string("168: Unrecognized expression '$median'"));
}

void testArithmetic() {
    CHECK_EQ(eval("{$add: ['$a', 1]}"), std::string("6"));
    CHECK_EQ(eval("{$add: ['$a', '$b']}"), std::string("7.5"));
    CHECK_EQ(eval("{$add: ['$a', '$n']}"), std::string("15"));
    CHECK_EQ(eval("{$add: [2147483647, 1]}"), std::string("2147483648"));
    CHECK_EQ(eval("{$add: ['$a', '$missing']}"), std::string("null"));
    CHECK_EQ(eval("{$add: ['$d', 500]}"), std::string(eval("{$literal: {$date: 1500}}")));
    CHECK_EQ(eval("{$add: ['$a', '$s']}"), std::string("16554: $add only supports numeric or date types, not string"));
    CHECK_EQ(eval("{$subtract: ['$a', 7]}"), std::string("-2"));
    CHECK_EQ(eval("{$subtract: ['$a']}"),
             std::string("16020: Expression $subtract takes exactly 2 arguments. 1 were passed in."));
    CHECK_EQ(eval("{$multiply: ['$a', '$b', 2]}"), std::string("25.0"));
    CHECK_EQ(eval("{$divide: ['$a', 2]}"), std::string("2.5"));
    CHECK_EQ(eval("{$divide: ['$a', 0]}"), std::string("2: can't $divide by zero"));
    CHECK_EQ(eval("{$mod: ['$a', 3]}"), std::string("2"));
    CHECK_EQ(eval("{$abs: -4}"), std::string("4"));
}

void testStringsComparisonsLogic() {
    CHECK_EQ(eval("{$concat: ['$s', ', ', 'world']}"), std::string("\"Hello, world\""));
    CHECK_EQ(eval("{$concat: ['$s', '$t']}"), std::string("null"));
    CHECK_EQ(eval("{$concat: ['$s', 1]}"), std::string("16702: $concat only supports strings, not int"));
    CHECK_EQ(eval("{$toUpper: '$s'}"), std::string("\"HELLO\""));
    CHECK_EQ(eval("{$toLower: '$missing'}"), std::string("\"\""));
    CHECK_EQ(eval("{$eq: ['$a', 5.0]}"), std::string("true"));
    CHECK_EQ(eval("{$gt: ['$s', 5]}"), std::string("true"));  // strings sort after numbers
    CHECK_EQ(eval("{$cmp: ['$a', 7]}"), std::string("-1"));
    CHECK_EQ(eval("{$and: ['$a', {$gt: ['$b', 2]}]}"), std::string("true"));
    CHECK_EQ(eval("{$or: [0, '$t', '$missing']}"), std::string("false"));
    CHECK_EQ(eval("{$not: '$t'}"), std::string("true"));
    CHECK_EQ(eval("{$cond: [{$gte: ['$a', 5]}, 'big', 'small']}"), std::string("\"big\""));
    CHECK_EQ(eval("{$cond: {if: false, then: 1, else: 2}}"), std::string("2"));
    CHECK_EQ(eval("{$cond: {if: false, then: 1}}"), std::string("17082: Missing 'else' parameter to $cond"));
    CHECK_EQ(eval("{$ifNull: ['$t', '$missing', 'default']}"), std::string("\"default\""));
}

void testArrays() {
    CHECK_EQ(eval("{$size: '$arr'}"), std::string("3"));
    CHECK_EQ(eval("{$size: '$a'}"), std::string("17124: The argument to $size must be an array. Type of argument is: int"));
    CHECK_EQ(eval("{$arrayElemAt: ['$arr', -1]}"), std::string("3"));
    CHECK_EQ(eval("{$arrayElemAt: ['$arr', 9]}"), std::string("MISSING"));
    CHECK_EQ(eval("{$in: [2, '$arr']}"), std::string("true"));
    CHECK_EQ(eval("{$in: [2, '$missing']}"), std::string("40081: $in requires an array as a second argument, found: missing"));
}

std::string project(const char* kind, const char* spec, const char* doc) {
    try {
        const BSONObj specObj = fromjson(spec);
        std::unique_ptr<ProjectionExecutor> executor;
        if (std::string(kind) == "project") {
            executor = ProjectionExecutor::parseProject(specObj);
        } else if (std::string(kind) == "addFields") {
            executor = ProjectionExecutor::parseAddFields(specObj);
        } else {
            executor = ProjectionExecutor::parseUnset(specObj.firstElement());
        }
        return executor->apply(fromjson(doc)).toString();
    } catch (const DBException& exception) {
        return std::to_string(exception.code()) + ": " + exception.reason();
    }
}

void testProject() {
    const char* doc = "{_id: 1, a: 1, b: {c: 2, d: 3}, e: [{c: 4, d: 5}, 6], f: 7}";
    CHECK_EQ(project("project", "{a: 1, 'b.c': 1}", doc), std::string("{ _id: 1, a: 1, b: { c: 2 } }"));
    CHECK_EQ(project("project", "{e: {c: 1}, _id: 0}", doc), std::string("{ e: [ { c: 4 } ] }"));
    CHECK_EQ(project("project", "{a: 1, sum: {$add: ['$a', '$f']}, lit: 'x'}", doc),
             std::string("{ _id: 1, a: 1, sum: 8, lit: \"x\" }"));
    CHECK_EQ(project("project", "{'b.d': 0, e: 0, _id: 0}", doc), std::string("{ a: 1, b: { c: 2 }, f: 7 }"));
    CHECK_EQ(project("project", "{'e.d': 0}", doc), std::string("{ _id: 1, a: 1, b: { c: 2, d: 3 }, e: [ { c: 4 }, 6 ], f: 7 }"));
    CHECK_EQ(project("project", "{_id: 0}", doc), std::string("{ a: 1, b: { c: 2, d: 3 }, e: [ { c: 4, d: 5 }, 6 ], f: 7 }"));
    CHECK_EQ(project("project", "{a: 1, f: 0}", doc),
             std::string("31254: Invalid $project :: caused by :: Cannot do exclusion on field f in inclusion projection"));
    CHECK_EQ(project("project", "{a: 1, 'a.b': 1}", doc), std::string("31250: Invalid $project :: caused by :: Path collision at a.b"));
    CHECK_EQ(project("project", "{}", doc),
             std::string("51272: Invalid $project :: caused by :: projection specification must have at least one field"));
}

void testAddFieldsAndUnset() {
    const char* doc = "{_id: 1, a: 1, b: {c: 2}}";
    CHECK_EQ(project("addFields", "{a: 5, z: {$add: ['$a', 1]}}", doc), std::string("{ _id: 1, a: 5, b: { c: 2 }, z: 2 }"));
    CHECK_EQ(project("addFields", "{'b.d': 3, 'x.y': '$a'}", doc),
             std::string("{ _id: 1, a: 1, b: { c: 2, d: 3 }, x: { y: 1 } }"));
    CHECK_EQ(project("addFields", "{a: '$$REMOVE'}", doc), std::string("{ _id: 1, b: { c: 2 } }"));
    CHECK_EQ(project("unset", "{x: ['a', 'b.c']}", doc), std::string("{ _id: 1, b: {} }"));
    CHECK_EQ(project("unset", "{x: 5}", doc), std::string("31002: $unset specification must be a string or an array"));
}

} // namespace

int main() {
    testFieldPathsAndVariables();
    testLiteralsObjectsArrays();
    testArithmetic();
    testStringsComparisonsLogic();
    testArrays();
    testProject();
    testAddFieldsAndUnset();
    return testing::report("expression");
}
