#include <string>

#include "check.hpp"
#include "mongo/bson/json.h"
#include "mongo/db/query/projection.h"

using namespace mongo;

namespace {

std::string project(const char* spec, const char* doc) {
    auto projection = Projection::parse(fromjson(spec));
    if (!projection.isOK()) {
        return "<error> " + projection.getStatus().toString();
    }
    return projection.getValue().apply(fromjson(doc)).toString();
}

Status parseError(const char* spec) {
    return Projection::parse(fromjson(spec)).getStatus();
}

void testInclusion() {
    const char* doc = "{_id: 1, name: 'Ann', age: 30, address: {city: 'Paris', zip: '75'}}";
    CHECK_EQ(project("{name: 1}", doc), std::string("{ _id: 1, name: \"Ann\" }"));
    // Output follows document order, not projection order.
    CHECK_EQ(project("{age: 1, name: true}", doc), std::string("{ _id: 1, name: \"Ann\", age: 30 }"));
    CHECK_EQ(project("{name: 1, _id: 0}", doc), std::string("{ name: \"Ann\" }"));
    CHECK_EQ(project("{'address.city': 1}", doc), std::string("{ _id: 1, address: { city: \"Paris\" } }"));
    CHECK_EQ(project("{missing: 1}", doc), std::string("{ _id: 1 }"));
    CHECK_EQ(project("{_id: 1}", doc), std::string("{ _id: 1 }"));
    CHECK_EQ(project("{'address.none': 1}", doc), std::string("{ _id: 1, address: {} }"));
}

void testExclusion() {
    const char* doc = "{_id: 1, name: 'Ann', password: 'x', address: {city: 'Paris', zip: '75'}}";
    CHECK_EQ(project("{password: 0}", doc),
             std::string("{ _id: 1, name: \"Ann\", address: { city: \"Paris\", zip: \"75\" } }"));
    CHECK_EQ(project("{_id: 0}", doc),
             std::string("{ name: \"Ann\", password: \"x\", address: { city: \"Paris\", zip: \"75\" } }"));
    CHECK_EQ(project("{'address.zip': 0, password: false}", doc),
             std::string("{ _id: 1, name: \"Ann\", address: { city: \"Paris\" } }"));
    CHECK_EQ(project("{_id: 0, password: 0}", doc),
             std::string("{ name: \"Ann\", address: { city: \"Paris\", zip: \"75\" } }"));
}

void testArrays() {
    const char* doc = "{_id: 1, items: [{sku: 'a', qty: 1}, {sku: 'b', qty: 2}, 7, [{sku: 'c', qty: 3}]]}";
    CHECK_EQ(project("{'items.sku': 1}", doc),
             std::string("{ _id: 1, items: [ { sku: \"a\" }, { sku: \"b\" }, [ { sku: \"c\" } ] ] }"));
    CHECK_EQ(project("{'items.sku': 0}", doc),
             std::string("{ _id: 1, items: [ { qty: 1 }, { qty: 2 }, 7, [ { qty: 3 } ] ] }"));
    // A whole array is included or excluded as a value.
    CHECK_EQ(project("{items: 1, _id: 0}", "{items: [1, 2]}"), std::string("{ items: [ 1, 2 ] }"));
}

void testErrors() {
    CHECK_EQ(parseError("{a: 1, b: 0}").code(), static_cast<ErrorCodes::Error>(31254));
    CHECK_EQ(parseError("{a: 1, b: 0}").reason(), std::string("Cannot do exclusion on field b in inclusion projection"));
    CHECK_EQ(parseError("{a: 0, b: 1}").code(), static_cast<ErrorCodes::Error>(31253));
    CHECK_EQ(parseError("{a: 1, 'a.b': 1}").code(), static_cast<ErrorCodes::Error>(31249));
    CHECK_EQ(parseError("{a: 1, 'a.b': 1}").reason(), std::string("Path collision at a.b remaining portion b"));
    CHECK_EQ(parseError("{'a.b': 1, a: 1}").code(), static_cast<ErrorCodes::Error>(31250));
    CHECK_EQ(parseError("{a: {$slice: 2}}").code(), ErrorCodes::NotImplemented);
    CHECK_EQ(parseError("{a: 'literal'}").code(), ErrorCodes::NotImplemented);
    CHECK_EQ(parseError("{'a.$': 1}").code(), ErrorCodes::NotImplemented);
    CHECK_EQ(parseError("{'a..b': 1}").code(), ErrorCodes::BadValue);
    // _id may be excluded from an inclusion projection and included in an exclusion one.
    CHECK(parseError("{a: 1, _id: 0}").isOK());
    CHECK(parseError("{a: 0, _id: 1}").isOK());
}

} // namespace

int main() {
    testInclusion();
    testExclusion();
    testArrays();
    testErrors();
    return testing::report("projection");
}
