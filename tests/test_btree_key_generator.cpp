#include <string>
#include <vector>

#include "check.hpp"
#include "mongo/bson/json.h"
#include "mongo/db/index/btree_key_generator.h"

using namespace mongo;

namespace {

std::vector<std::string> fieldsOf(const char* keyPattern) {
    std::vector<std::string> fields;
    for (const BSONElement& element : fromjson(keyPattern)) {
        fields.emplace_back(element.fieldNameStringData());
    }
    return fields;
}

// The keys in generation order, as "(v1, v2)" groups.
std::string keys(const char* keyPattern, const char* doc, bool sparse = false, MultikeyPaths* paths = nullptr) {
    BtreeKeyGenerator generator(fieldsOf(keyPattern), sparse);
    std::vector<BSONObj> generated;
    generator.getKeys(fromjson(doc), &generated, paths);
    std::string out;
    for (const BSONObj& key : generated) {
        std::string values;
        for (const BSONElement& element : key) {
            values += (values.empty() ? "" : ", ") + element.toString(false);
        }
        out += (out.empty() ? "" : " ") + ("(" + values + ")");
    }
    return out;
}

std::string multikey(const char* keyPattern, const char* doc) {
    MultikeyPaths paths;
    keys(keyPattern, doc, false, &paths);
    std::string out;
    for (const MultikeyComponents& components : paths) {
        out += "[";
        for (const std::size_t component : components) {
            out += std::to_string(component);
        }
        out += "]";
    }
    return out;
}

void testScalars() {
    CHECK_EQ(keys("{a: 1}", "{a: 5, b: 1}"), std::string("(5)"));
    CHECK_EQ(keys("{a: 1, b: -1}", "{b: 'x', a: 5}"), std::string("(5, \"x\")"));
    CHECK_EQ(keys("{'a.b': 1}", "{a: {b: {c: 1}}}"), std::string("({ c: 1 })"));
    // Missing fields and paths through scalars index as null.
    CHECK_EQ(keys("{a: 1}", "{}"), std::string("(null)"));
    CHECK_EQ(keys("{'a.b': 1}", "{a: 5}"), std::string("(null)"));
    CHECK_EQ(keys("{a: 1, b: 1}", "{b: 2}"), std::string("(null, 2)"));
}

void testSparse() {
    CHECK_EQ(keys("{a: 1}", "{b: 1}", true), std::string(""));
    CHECK_EQ(keys("{a: 1}", "{a: null}", true), std::string("(null)"));
    // A compound sparse index skips a document only when every field is missing.
    CHECK_EQ(keys("{a: 1, b: 1}", "{b: 1}", true), std::string("(null, 1)"));
}

void testArrays() {
    CHECK_EQ(keys("{a: 1}", "{a: [1, 2, 1]}"), std::string("(1) (2) (1)"));
    CHECK_EQ(keys("{a: 1}", "{a: []}"), std::string("(undefined)"));
    // Nested arrays are not expanded further.
    CHECK_EQ(keys("{a: 1}", "{a: [[1, 2], 3]}"), std::string("([ 1, 2 ]) (3)"));
    CHECK_EQ(keys("{'a.b': 1}", "{a: [{b: 1}, {b: [2, 3]}, {c: 1}, 4]}"),
             std::string("(1) (2) (3) (null) (null)"));
    CHECK_EQ(keys("{'a.b': 1}", "{a: {b: [1, 2]}}"), std::string("(1) (2)"));
    CHECK_EQ(keys("{a: 1, b: 1}", "{a: [1, 2], b: 'x'}"), std::string("(1, \"x\") (2, \"x\")"));
}

void testSharedArrayPrefix() {
    // Both fields go through the same array: elements are expanded together, not crossed.
    CHECK_EQ(keys("{'a.b': 1, 'a.c': 1}", "{a: [{b: 1, c: 2}, {b: 3, c: 4}]}"), std::string("(1, 2) (3, 4)"));
}

void testParallelArrays() {
    CHECK_THROWS_CODE(keys("{a: 1, b: 1}", "{a: [1], b: [2]}"), ErrorCodes::CannotIndexParallelArrays);
    CHECK_THROWS_CODE(keys("{'a.b': 1, 'a.c': 1}", "{a: [{b: [1], c: [2]}]}"), ErrorCodes::CannotIndexParallelArrays);
    // One array is fine whichever field it is in.
    CHECK_EQ(keys("{a: 1, b: 1}", "{a: 1, b: [2, 3]}"), std::string("(1, 2) (1, 3)"));
}

void testMultikeyPaths() {
    CHECK_EQ(multikey("{a: 1}", "{a: 1}"), std::string("[]"));
    CHECK_EQ(multikey("{a: 1}", "{a: [1]}"), std::string("[0]"));
    CHECK_EQ(multikey("{a: 1}", "{a: []}"), std::string("[0]"));
    CHECK_EQ(multikey("{'a.b.c': 1}", "{a: {b: [{c: 1}]}}"), std::string("[1]"));
    CHECK_EQ(multikey("{'a.b': 1}", "{a: [{b: [1, 2]}]}"), std::string("[01]"));
    CHECK_EQ(multikey("{'a.b': 1, c: 1}", "{a: [{b: 1}], c: 1}"), std::string("[0][]"));
}

} // namespace

int main() {
    testScalars();
    testSparse();
    testArrays();
    testSharedArrayPrefix();
    testParallelArrays();
    testMultikeyPaths();
    return testing::report("btree_key_generator");
}
