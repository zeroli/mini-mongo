#include <limits>
#include <sstream>
#include <string>
#include <vector>

#include "check.hpp"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/util/assert_util.h"

using namespace mongo;

namespace {

void testIteration() {
    const BSONObj doc = BSON("a" << 1 << "b" << "two" << "c" << 3.0);

    std::vector<std::string> names;
    for (BSONElement element : doc) {
        names.emplace_back(element.fieldName());
    }
    CHECK(names == std::vector<std::string>({"a", "b", "c"}));

    std::vector<BSONType> types;
    BSONObjIterator it(doc);
    while (it.more()) {
        types.push_back(it.next().type());
    }
    CHECK(types == std::vector<BSONType>({NumberInt, String, NumberDouble}));

    CHECK_EQ(doc.nFields(), 3);
    CHECK_EQ(doc.firstElement().Int(), 1);
}

void testEmptyIteration() {
    const BSONObj empty;
    CHECK(empty.begin() == empty.end());
    CHECK(!BSONObjIterator(empty).more());
    CHECK_EQ(empty.nFields(), 0);
    CHECK(empty.firstElement().eoo());
}

void testFieldLookup() {
    const BSONObj doc = BSON("a" << 1 << "b" << BSON("a" << 2));
    CHECK(doc.hasField("a"));
    CHECK(doc.hasField("b"));
    CHECK(!doc.hasField("c"));
    // Lookup is top-level only; dotted paths come in Step 4.
    CHECK(!doc.hasField("b.a"));
    CHECK_EQ(doc["b"]["a"].Int(), 2);
}

void testDuplicateFieldNames() {
    // BSON allows duplicates; getField returns the first.
    BSONObjBuilder builder;
    builder.append("a", 1).append("a", 2);
    const BSONObj doc = builder.obj();
    CHECK_EQ(doc.nFields(), 2);
    CHECK_EQ(doc["a"].Int(), 1);
}

void testToString() {
    const BSONObj doc =
        BSON("name" << "Alice" << "age" << 30 << "score" << 5.0 << "ratio" << 0.25 << "big" << 1LL
                    << "ok" << true << "nothing" << BSONNULL << "tags" << BSON_ARRAY("a" << 1)
                    << "address" << BSON("city" << "Paris") << "empty" << BSONObj()
                    << "emptyArray" << BSONArray());
    CHECK_EQ(doc.toString(),
             std::string("{ name: \"Alice\", age: 30, score: 5.0, ratio: 0.25, big: 1, ok: true, "
                         "nothing: null, tags: [ \"a\", 1 ], address: { city: \"Paris\" }, "
                         "empty: {}, emptyArray: [] }"));
    CHECK_EQ(BSONObj().toString(), std::string("{}"));

    std::ostringstream stream;
    stream << BSON("x" << 1);
    CHECK_EQ(stream.str(), std::string("{ x: 1 }"));
}

void testToStringSpecialTypes() {
    const char bytes[] = {'\x01', '\xab'};
    char uuid[16];
    for (int i = 0; i < 16; ++i) {
        uuid[i] = static_cast<char>(i);
    }
    BSONObjBuilder builder;
    builder.append("date", Date_t::fromMillisSinceEpoch(1000));
    builder.appendRegex("re", "^a", "i");
    builder.appendBinData("bin", 2, BinDataGeneral, bytes);
    builder.appendBinData("uuid", 16, newUUID, uuid);
    builder.append("min", MINKEY).append("max", MAXKEY).append("undef", BSONUndefined);
    builder.append("e", 1e20).append("inf", std::numeric_limits<double>::infinity());
    CHECK_EQ(builder.obj().toString(),
             std::string("{ date: new Date(1000), re: /^a/i, bin: BinData(0, 01AB), "
                         "uuid: UUID(\"00010203-0405-0607-0809-0a0b0c0d0e0f\"), min: MinKey, "
                         "max: MaxKey, undef: undefined, e: 1e+20, inf: inf }"));
}

void testElementToString() {
    const BSONObj doc = BSON("a" << BSON_ARRAY(1 << BSON("b" << "c")));
    CHECK_EQ(doc["a"].toString(), std::string("a: [ 1, { b: \"c\" } ]"));
    CHECK_EQ(doc["a"].toString(false), std::string("[ 1, { b: \"c\" } ]"));
}

void testSizeLimit() {
    // Just under the internal limit is fine; over it is rejected when the BSONObj is created.
    const std::string almost(kBSONObjMaxInternalSize - 100, 'x');
    CHECK_EQ(BSON("s" << almost).objsize() > kBSONObjMaxUserSize, true);

    const std::string tooBig(kBSONObjMaxInternalSize, 'x');
    CHECK_THROWS_CODE(BSON("s" << tooBig), ErrorCodes::BSONObjectTooLarge);
}

void testEmbeddedObjectSharesBuffer() {
    const BSONObj doc = BSON("o" << BSON("x" << 1));
    const BSONObj inner = doc["o"].embeddedObject();
    CHECK(!inner.isOwned());
    CHECK(inner.objdata() > doc.objdata());
    CHECK(inner.objdata() < doc.objdata() + doc.objsize());
}

} // namespace

int main() {
    testIteration();
    testEmptyIteration();
    testFieldLookup();
    testDuplicateFieldNames();
    testToString();
    testToStringSpecialTypes();
    testElementToString();
    testSizeLimit();
    testEmbeddedObjectSharesBuffer();
    return testing::report("bsonobj");
}
