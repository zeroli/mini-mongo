#include <string>
#include <vector>

#include "check.hpp"
#include "mongo/bson/json.h"
#include "mongo/db/bson/dotted_path_support.h"

using namespace mongo;
namespace dps = mongo::dotted_path_support;

namespace {

template <typename Set>
std::string render(const Set& elements) {
    std::string out;
    for (const BSONElement& element : elements) {
        if (!out.empty()) {
            out += ' ';
        }
        out += element.toString(false);
    }
    return out;
}

std::string extractAll(const BSONObj& doc, std::string_view path, bool expandTrailing = true) {
    BSONElementSet elements;
    dps::extractAllElementsAlongPath(doc, path, elements, expandTrailing);
    return render(elements);
}

void testExtractElementAtPath() {
    const BSONObj doc = fromjson("{a: {b: {c: 1}}, arr: [{b: 5}, {b: 6}], 'x.y': 3, n: {'0': {b: 7}}}");
    CHECK_EQ(dps::extractElementAtPath(doc, "a.b.c").Int(), 1);
    CHECK_EQ(dps::extractElementAtPath(doc, "a.b").toString(), std::string("b: { c: 1 }"));
    CHECK(dps::extractElementAtPath(doc, "a.b.missing").eoo());
    CHECK(dps::extractElementAtPath(doc, "a.b.c.d").eoo());
    // Numeric parts index into arrays (and objects with numeric field names).
    CHECK_EQ(dps::extractElementAtPath(doc, "arr.1.b").Int(), 6);
    CHECK_EQ(dps::extractElementAtPath(doc, "n.0.b").Int(), 7);
    // No implicit fan-out over array elements.
    CHECK(dps::extractElementAtPath(doc, "arr.b").eoo());
    // A literal dotted field name wins.
    CHECK_EQ(dps::extractElementAtPath(doc, "x.y").Int(), 3);
}

void testExtractElementAtPathOrArray() {
    const BSONObj doc = fromjson("{a: {b: [{c: 1}, {c: 2}]}, s: {t: 4}}");
    std::string_view path = "a.b.c";
    const BSONElement array = dps::extractElementAtPathOrArrayAlongPath(doc, path);
    CHECK_EQ(array.type(), Array);
    CHECK_EQ(path, std::string_view("c"));

    path = "s.t";
    CHECK_EQ(dps::extractElementAtPathOrArrayAlongPath(doc, path).Int(), 4);
    CHECK(path.empty());

    path = "s.t.u";
    CHECK(dps::extractElementAtPathOrArrayAlongPath(doc, path).eoo());
}

void testImplicitArrayTraversal() {
    CHECK_EQ(extractAll(fromjson("{a: [{b: 1}, {b: 2}, {c: 3}]}"), "a.b"), std::string("1 2"));
    CHECK_EQ(extractAll(fromjson("{a: [{b: [1, 2]}, {b: 3}]}"), "a.b"), std::string("1 2 3"));
    CHECK_EQ(extractAll(fromjson("{a: {b: {c: 'x'}}}"), "a.b.c"), std::string("\"x\""));
    CHECK_EQ(extractAll(fromjson("{a: 5}"), "a.b"), std::string(""));
    CHECK_EQ(extractAll(fromjson("{a: [1, {b: 2}, 'str']}"), "a.b"), std::string("2"));
}

void testTrailingArray() {
    const BSONObj doc = fromjson("{a: {b: [1, 2, 2]}}");
    CHECK_EQ(extractAll(doc, "a.b"), std::string("1 2"));
    CHECK_EQ(extractAll(doc, "a.b", false), std::string("[ 1, 2, 2 ]"));

    BSONElementMultiSet all;
    dps::extractAllElementsAlongPath(doc, "a.b", all);
    CHECK_EQ(all.size(), 3u);
}

void testPositionalPaths() {
    const BSONObj doc = fromjson("{a: [{b: 1}, {b: 2}], c: [[1, 2], [3]]}");
    CHECK_EQ(extractAll(doc, "a.1.b"), std::string("2"));
    CHECK_EQ(extractAll(doc, "a.5.b"), std::string(""));
    CHECK_EQ(extractAll(doc, "c.0"), std::string("1 2"));
    CHECK_EQ(extractAll(doc, "c.1.0"), std::string("3"));
}

void testNestedArraysAreNotFlattened() {
    // {a: [[{b: 1}]]} does not match {"a.b": 1} in MongoDB.
    CHECK_EQ(extractAll(fromjson("{a: [[{b: 1}]]}"), "a.b"), std::string(""));
}

void testArrayComponents() {
    MultikeyComponents components;
    BSONElementSet elements;
    dps::extractAllElementsAlongPath(fromjson("{a: [{b: [1, 2]}, {b: 3}]}"), "a.b", elements, true, &components);
    CHECK(components == MultikeyComponents({0, 1}));

    components.clear();
    elements.clear();
    dps::extractAllElementsAlongPath(fromjson("{a: {b: [1, 2]}}"), "a.b", elements, true, &components);
    CHECK(components == MultikeyComponents({1}));

    components.clear();
    elements.clear();
    dps::extractAllElementsAlongPath(fromjson("{a: {b: 1}}"), "a.b", elements, true, &components);
    CHECK(components.empty());
}

} // namespace

int main() {
    testExtractElementAtPath();
    testExtractElementAtPathOrArray();
    testImplicitArrayTraversal();
    testTrailingArray();
    testPositionalPaths();
    testNestedArraysAreNotFlattened();
    testArrayComponents();
    return testing::report("dotted_path");
}
