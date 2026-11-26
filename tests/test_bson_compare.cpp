#include <limits>
#include <string>
#include <vector>

#include "check.hpp"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/bson/json.h"
#include "mongo/db/bson/dotted_path_support.h"
#include "mongo/util/assert_util.h"

using namespace mongo;

namespace {

int compareValues(const BSONElement& left, const BSONElement& right) {
    return left.woCompare(right, false);
}

// Every element must sort strictly after the previous one; elements are compared pairwise.
void testCanonicalOrder() {
    const char small[] = {'\xff'};
    const char large[] = {'\x00', '\x00'};
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();

    BSONArrayBuilder ascending;
    ascending << MINKEY << BSONUndefined << BSONNULL << nan << -inf << -1 << 0 << 1.5 << 2LL
              << inf << "" << "B" << "a" << "ab" << BSONObj() << BSON("a" << 1)
              << BSON("a" << 1 << "b" << 1) << BSON("a" << 2) << BSON("b" << 0) << BSONArray()
              << BSON_ARRAY(1) << BSON_ARRAY(1 << 2) << BSON_ARRAY(2);
    {
        BSONObjBuilder binary(ascending.subobjStart());
        binary.appendBinData("x", 1, BinDataGeneral, small);
    }
    {
        BSONObjBuilder binary(ascending.subobjStart());
        binary.appendBinData("x", 2, BinDataGeneral, large);
    }
    ascending << OID() << OID::createFromString("ffffffffffffffffffffffff") << false << true
              << Date_t::fromMillisSinceEpoch(-1) << Date_t::fromMillisSinceEpoch(0)
              << Timestamp(0, 1) << Timestamp(1, 0) << Timestamp(0xFFFFFFFF, 0);
    {
        BSONObjBuilder regexes(ascending.subobjStart());
        regexes.appendRegex("x", "a");
    }
    {
        BSONObjBuilder regexes(ascending.subobjStart());
        regexes.appendRegex("x", "a", "i");
    }
    {
        BSONObjBuilder regexes(ascending.subobjStart());
        regexes.appendRegex("x", "b");
    }
    ascending << MAXKEY;
    const BSONObj values = ascending.arr();

    // Binary and regex values were wrapped in sub-objects above; unwrap them.
    std::vector<BSONElement> elements;
    for (BSONElement element : values) {
        if (element.type() == Object && element.embeddedObject().nFields() == 1) {
            const BSONElement inner = element.embeddedObject().firstElement();
            if (inner.type() == BinData || inner.type() == RegEx) {
                elements.push_back(inner);
                continue;
            }
        }
        elements.push_back(element);
    }

    for (std::size_t i = 0; i < elements.size(); ++i) {
        for (std::size_t j = 0; j < elements.size(); ++j) {
            const int expected = i < j ? -1 : i > j ? 1 : 0;
            const int actual = compareValues(elements[i], elements[j]);
            if (actual != expected) {
                std::cerr << "comparing " << elements[i].toString(false) << " with "
                          << elements[j].toString(false) << '\n';
            }
            CHECK_EQ(actual, expected);
        }
    }
}

void testNumbersCompareAcrossTypes() {
    const BSONObj doc = BSON("i" << 1 << "d" << 1.0 << "l" << 1LL << "half" << 1.5 << "nan1"
                                 << std::numeric_limits<double>::quiet_NaN() << "nan2"
                                 << std::numeric_limits<double>::quiet_NaN());
    CHECK_EQ(compareValues(doc["i"], doc["d"]), 0);
    CHECK_EQ(compareValues(doc["i"], doc["l"]), 0);
    CHECK_EQ(compareValues(doc["d"], doc["l"]), 0);
    CHECK_EQ(compareValues(doc["l"], doc["half"]), -1);
    CHECK_EQ(compareValues(doc["nan1"], doc["nan2"]), 0);
    CHECK_EQ(compareValues(doc["nan1"], doc["i"]), -1);
    CHECK_EQ(compareValues(doc["l"], doc["nan1"]), 1);
    // Equal values with different types are not binary-equal.
    CHECK(!doc["i"].binaryEqualValues(doc["d"]));
}

void testLongDoublePrecision() {
    // 2^53 + 1 cannot be represented as a double; converting would make these look equal.
    const BSONObj doc = BSON("long" << 9'007'199'254'740'993LL << "double" << 9'007'199'254'740'992.0
                                    << "maxLong" << std::numeric_limits<long long>::max()
                                    << "twoTo63" << 9'223'372'036'854'775'808.0 << "minLong"
                                    << std::numeric_limits<long long>::min() << "minusTwoTo63"
                                    << -9'223'372'036'854'775'808.0 << "inf"
                                    << std::numeric_limits<double>::infinity());
    CHECK_EQ(compareValues(doc["long"], doc["double"]), 1);
    CHECK_EQ(compareValues(doc["double"], doc["long"]), -1);
    CHECK_EQ(compareValues(doc["maxLong"], doc["twoTo63"]), -1);
    CHECK_EQ(compareValues(doc["minLong"], doc["minusTwoTo63"]), 0);
    CHECK_EQ(compareValues(doc["maxLong"], doc["inf"]), -1);
}

void testStrings() {
    BSONObjBuilder builder;
    builder.append("withNul", std::string_view("a\0b", 3)).append("a", "a");
    const BSONObj doc = builder.obj();
    CHECK_EQ(compareValues(doc["withNul"], doc["a"]), 1);
    // Byte order, not dictionary order: uppercase sorts before lowercase.
    CHECK_EQ(compareValues(BSON("x" << "B").firstElement(), BSON("x" << "a").firstElement()), -1);
}

void testFieldNames() {
    const BSONObj docA = BSON("a" << 1);
    const BSONObj docB = BSON("b" << 1);
    const BSONElement a = docA.firstElement();
    const BSONElement b = docB.firstElement();
    CHECK_EQ(a.woCompare(b), -1);
    CHECK_EQ(a.woCompare(b, false), 0);
    // Type order dominates field names.
    CHECK_EQ(BSON("z" << 1).firstElement().woCompare(BSON("a" << "x").firstElement()), -1);
}

void testObjectCompare() {
    CHECK_EQ(fromjson("{a: 1, b: 2}").woCompare(fromjson("{a: 1, b: 2}")), 0);
    CHECK_EQ(fromjson("{a: 1}").woCompare(fromjson("{a: 1.0}")), 0);
    CHECK_EQ(fromjson("{a: 1}").woCompare(fromjson("{a: 1, b: 1}")), -1);
    CHECK_EQ(fromjson("{a: 1, b: 1}").woCompare(fromjson("{a: 1}")), 1);
    CHECK_EQ(fromjson("{a: 1}").woCompare(fromjson("{b: 1}")), -1);
    CHECK_EQ(fromjson("{a: 1}").woCompare(fromjson("{b: 1}"), BSONObj(), false), 0);
    // Field order matters: documents are ordered lists, not maps.
    CHECK(fromjson("{a: 1, b: 2}").woCompare(fromjson("{b: 2, a: 1}")) != 0);
}

void testObjectCompareWithOrdering() {
    const BSONObj ordering = fromjson("{a: 1, b: -1}");
    const BSONObj first = fromjson("{a: 1, b: 1}");
    const BSONObj second = fromjson("{a: 1, b: 2}");
    CHECK_EQ(first.woCompare(second), -1);
    CHECK_EQ(first.woCompare(second, ordering), 1);
    CHECK_EQ(fromjson("{a: 0, b: 9}").woCompare(second, ordering), -1);
}

void testElementSet() {
    const BSONObj doc = BSON_ARRAY(1 << 1.0 << 1LL << 2 << "1");
    BSONElementSet set;
    for (BSONElement element : doc) {
        set.insert(element);
    }
    CHECK_EQ(set.size(), 3u);

    BSONObjCmp less;
    CHECK(less(fromjson("{a: 1}"), fromjson("{a: 2}")));
    CHECK(!less(fromjson("{a: 1}"), fromjson("{a: 1.0}")));
}

} // namespace

int main() {
    testCanonicalOrder();
    testNumbersCompareAcrossTypes();
    testLongDoublePrecision();
    testStrings();
    testFieldNames();
    testObjectCompare();
    testObjectCompareWithOrdering();
    testElementSet();
    return testing::report("bson_compare");
}
