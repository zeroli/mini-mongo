#include <string>

#include "check.hpp"
#include "mongo/bson/json.h"
#include "mongo/db/matcher/path.h"

using namespace mongo;

namespace {

// Renders visited values as "value@offset", with "missing" for EOO.
std::string walk(const char* doc, const char* path, bool traverseLeafArray = true) {
    const BSONObj obj = fromjson(doc);
    std::string out;
    traversePath(obj, FieldRef(path), traverseLeafArray, [&](const BSONElement& value, std::string_view offset) {
        if (!out.empty()) {
            out += ' ';
        }
        out += value.eoo() ? "missing" : value.toString(false);
        out += '@';
        out += offset;
        return false;
    });
    return out;
}

void testScalarsAndMissing() {
    CHECK_EQ(walk("{a: 1}", "a"), std::string("1@"));
    CHECK_EQ(walk("{}", "a"), std::string("missing@"));
    CHECK_EQ(walk("{a: {b: 2}}", "a.b"), std::string("2@"));
    CHECK_EQ(walk("{a: 5}", "a.b"), std::string("missing@"));
    CHECK_EQ(walk("{a: {c: 1}}", "a.b"), std::string("missing@"));
}

void testLeafArrays() {
    CHECK_EQ(walk("{a: [1, 2]}", "a"), std::string("1@0 2@1 [ 1, 2 ]@"));
    CHECK_EQ(walk("{a: [1, 2]}", "a", false), std::string("[ 1, 2 ]@"));
    CHECK_EQ(walk("{a: []}", "a"), std::string("[]@"));
    // Nested arrays are values, not flattened.
    CHECK_EQ(walk("{a: [[1]]}", "a"), std::string("[ 1 ]@0 [ [ 1 ] ]@"));
}

void testArraysInTheMiddle() {
    CHECK_EQ(walk("{a: [{b: 1}, {b: 2}, {c: 3}]}", "a.b"), std::string("1@0 2@1 missing@2"));
    CHECK_EQ(walk("{a: [{b: [1, 2]}]}", "a.b"), std::string("1@0 2@0 [ 1, 2 ]@0"));
    CHECK_EQ(walk("{a: [1, {b: 2}]}", "a.b"), std::string("2@1"));
    CHECK_EQ(walk("{a: []}", "a.b"), std::string(""));
    CHECK_EQ(walk("{a: [[{b: 1}]]}", "a.b"), std::string(""));
    // The outermost implicitly traversed array determines the offset.
    CHECK_EQ(walk("{a: [{b: [{c: 1}, {c: 2}]}, {b: [{c: 3}]}]}", "a.b.c"), std::string("1@0 2@0 3@1"));
}

void testPositionalParts() {
    CHECK_EQ(walk("{a: [4, 5]}", "a.1"), std::string("5@"));
    CHECK_EQ(walk("{a: [{b: 1}, {b: 2}]}", "a.1.b"), std::string("missing@0 missing@1 2@"));
    CHECK_EQ(walk("{a: [{'0': 7}]}", "a.0"), std::string("7@0 { 0: 7 }@"));
    CHECK_EQ(walk("{a: [[1, 2], [3]]}", "a.0"), std::string("[ 1, 2 ]@"));
    CHECK_EQ(walk("{a: [[1, 2], [3]]}", "a.0.1"), std::string("2@"));
    CHECK_EQ(walk("{a: {'1': 'x'}}", "a.1"), std::string("\"x\"@"));
}

} // namespace

int main() {
    testScalarsAndMissing();
    testLeafArrays();
    testArraysInTheMiddle();
    testPositionalParts();
    return testing::report("matcher_path");
}
