#include <sstream>
#include <string>

#include "check.hpp"
#include "mongo/db/field_ref.h"

using namespace mongo;

namespace {

void testParse() {
    const FieldRef path("a.b.c");
    CHECK_EQ(path.numParts(), 3u);
    CHECK_EQ(path.getPart(0), std::string_view("a"));
    CHECK_EQ(path.getPart(2), std::string_view("c"));

    CHECK_EQ(FieldRef("a").numParts(), 1u);
    CHECK_EQ(FieldRef("").numParts(), 0u);

    const FieldRef withEmpty("a..b");
    CHECK_EQ(withEmpty.numParts(), 3u);
    CHECK_EQ(withEmpty.getPart(1), std::string_view(""));
}

void testDottedField() {
    const FieldRef path("a.b.c");
    CHECK_EQ(path.dottedField(), std::string("a.b.c"));
    CHECK_EQ(path.dottedField(1), std::string("b.c"));
    CHECK_EQ(path.dottedField(3), std::string(""));
    CHECK_EQ(path.dottedSubstring(0, 2), std::string("a.b"));
    CHECK(path.equalsDottedField("a.b.c"));
    CHECK(!path.equalsDottedField("a.b"));

    std::ostringstream stream;
    stream << path;
    CHECK_EQ(stream.str(), std::string("a.b.c"));
}

void testNumericComponents() {
    const FieldRef path("a.0.10.01.x1.");
    CHECK(!path.isNumericPathComponentStrict(0));
    CHECK(path.isNumericPathComponentStrict(1));
    CHECK(path.isNumericPathComponentStrict(2));
    CHECK(!path.isNumericPathComponentStrict(3));
    CHECK(path.isNumericPathComponentLenient(3));
    CHECK(!path.isNumericPathComponentLenient(4));
    CHECK(!path.isNumericPathComponentLenient(5));
}

void testPrefixes() {
    const FieldRef a("a");
    const FieldRef ab("a.b");
    const FieldRef abc("a.b.c");
    const FieldRef abd("a.b.d");
    const FieldRef aWord("ab");

    CHECK(a.isPrefixOf(ab));
    CHECK(a.isPrefixOf(abc));
    CHECK(!a.isPrefixOf(a));
    CHECK(!a.isPrefixOf(aWord));
    CHECK(!ab.isPrefixOf(a));
    CHECK(a.isPrefixOfOrEqualTo(a));
    CHECK_EQ(abc.commonPrefixSize(abd), 2u);
    CHECK_EQ(abc.commonPrefixSize(aWord), 0u);
}

void testMutation() {
    FieldRef path("a.b");
    path.appendPart("c");
    CHECK_EQ(path.dottedField(), std::string("a.b.c"));
    path.setPart(1, "$");
    CHECK_EQ(path.dottedField(), std::string("a.$.c"));
    path.removeLastPart();
    CHECK_EQ(path.dottedField(), std::string("a.$"));
}

void testOrdering() {
    CHECK(FieldRef("a") < FieldRef("a.b"));
    CHECK(FieldRef("a.b") < FieldRef("a0"));
    CHECK(FieldRef("a0") < FieldRef("b"));
    CHECK(FieldRef("a.b") == FieldRef("a.b"));
    CHECK(FieldRef("a.b") != FieldRef("a.c"));
}

} // namespace

int main() {
    testParse();
    testDottedField();
    testNumericComponents();
    testPrefixes();
    testMutation();
    testOrdering();
    return testing::report("field_ref");
}
