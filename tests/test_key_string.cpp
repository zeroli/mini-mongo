#include <cmath>
#include <functional>
#include <limits>
#include <string>
#include <vector>

#include "check.hpp"
#include "mongo/bson/bsonmisc.h"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/bson/json.h"
#include "mongo/bson/oid.h"
#include "mongo/db/storage/key_string.h"
#include "mongo/util/time_support.h"

using namespace mongo;

namespace {

int sign(int value) {
    return (value > 0) - (value < 0);
}

BSONObj one(const std::function<void(BSONObjBuilder&)>& append) {
    BSONObjBuilder builder;
    append(builder);
    return builder.obj();
}

// Values of every indexable type, including the tricky corners of the numeric encoding.
std::vector<BSONObj> sampleValues() {
    const double inf = std::numeric_limits<double>::infinity();
    const long long minLong = std::numeric_limits<long long>::min();
    const long long maxLong = std::numeric_limits<long long>::max();
    std::vector<BSONObj> values = {
        BSON("" << MINKEY),
        BSON("" << MAXKEY),
        BSON("" << BSONUndefined),
        BSON("" << BSONNULL),
        BSON("" << std::nan("")),
        BSON("" << -inf),
        BSON("" << -1e300),
        BSON("" << minLong),
        BSON("" << -9223372036854775808.0),
        BSON("" << (minLong + 1)),
        BSON("" << -5.5),
        BSON("" << -5),
        BSON("" << -5LL),
        BSON("" << -4.75),
        BSON("" << -0.5),
        BSON("" << -1e-300),
        BSON("" << 0),
        BSON("" << -0.0),
        BSON("" << 0.0),
        BSON("" << 1e-300),
        BSON("" << 0.5),
        BSON("" << 1),
        BSON("" << 1LL),
        BSON("" << 1.0),
        BSON("" << 1.5),
        BSON("" << 2),
        BSON("" << 9007199254740992.0),
        BSON("" << 9007199254740993LL),
        BSON("" << 9223372036854774784.0),
        BSON("" << maxLong),
        BSON("" << 9223372036854775808.0),
        BSON("" << 1e300),
        BSON("" << inf),
        BSON("" << ""),
        BSON("" << std::string_view("a\0", 2)),
        BSON("" << "a"),
        BSON("" << "ab"),
        BSON("" << "b"),
        BSON("" << "\xff"),
        BSON("" << BSONObj()),
        BSON("" << BSON("a" << 1)),
        BSON("" << BSON("a" << 1 << "b" << 1)),
        BSON("" << BSON("a" << 2)),
        BSON("" << BSON("a" << -1)),
        BSON("" << BSON("a" << 5)),
        BSON("" << BSON("b" << -1)),
        BSON("" << BSON("a" << "x")),
        BSON("" << BSON("a" << BSONNULL)),
        BSON("" << BSON("ab" << 1)),
        BSON("" << BSON_ARRAY(1)),
        BSON("" << BSON_ARRAY(1 << 2)),
        BSON("" << BSON_ARRAY(2)),
        BSON("" << BSON_ARRAY("a")),
        BSON("" << BSON_ARRAY(BSON_ARRAY(1))),
        one([](BSONObjBuilder& b) { b.appendArray("", BSONObj()); }),
        one([](BSONObjBuilder& b) { b.appendBinData("", 2, BinDataGeneral, "ab"); }),
        one([](BSONObjBuilder& b) { b.appendBinData("", 2, MD5Type, "ab"); }),
        one([](BSONObjBuilder& b) { b.appendBinData("", 3, BinDataGeneral, "aaa"); }),
        one([](BSONObjBuilder& b) { b.appendBinData("", 2, BinDataGeneral, "ac"); }),
        BSON("" << OID::createFromString("000000000000000000000000")),
        BSON("" << OID::createFromString("5f0000000000000000000001")),
        BSON("" << OID::createFromString("ff0000000000000000000000")),
        BSON("" << false),
        BSON("" << true),
        BSON("" << Date_t::fromMillisSinceEpoch(-1)),
        BSON("" << Date_t::fromMillisSinceEpoch(0)),
        BSON("" << Date_t::fromMillisSinceEpoch(1)),
        BSON("" << Timestamp(1, 1)),
        BSON("" << Timestamp(1, 2)),
        BSON("" << Timestamp(0xFFFFFFFF, 0)),
        one([](BSONObjBuilder& b) { b.appendRegex("", "a"); }),
        one([](BSONObjBuilder& b) { b.appendRegex("", "a", "i"); }),
        one([](BSONObjBuilder& b) { b.appendRegex("", "ab"); }),
        one([](BSONObjBuilder& b) { b.appendRegex("", "b"); }),
    };
    return values;
}

// The defining property: memcmp order of KeyStrings equals BSON order, for every pair.
void checkOrderMatchesBSON(const char* pattern) {
    const BSONObj keyPattern = fromjson(pattern);
    const Ordering ordering = Ordering::make(keyPattern);
    const int direction = keyPattern.firstElement().numberInt();
    const std::vector<BSONObj> values = sampleValues();
    std::vector<std::string> encoded;
    for (const BSONObj& value : values) {
        encoded.push_back(key_string::encode(value, ordering));
    }
    for (std::size_t i = 0; i < values.size(); ++i) {
        for (std::size_t j = 0; j < values.size(); ++j) {
            const int expected = direction * sign(values[i].firstElement().woCompare(values[j].firstElement(), false));
            const int actual = sign(encoded[i].compare(encoded[j]));
            if (expected != actual) {
                std::cerr << "order mismatch for " << pattern << ": " << values[i].toString() << " vs "
                          << values[j].toString() << " expected " << expected << " got " << actual << '\n';
                ++testing::failures;
            }
        }
    }
}

void testCompoundKeys() {
    const Ordering ordering = Ordering::make(fromjson("{a: 1, b: -1}"));
    const auto encode = [&](const char* json) { return key_string::encode(fromjson(json), ordering); };
    // The first field decides, then the second in reverse.
    CHECK(encode("{'': 1, '': 'z'}") < encode("{'': 2, '': 'a'}"));
    CHECK(encode("{'': 1, '': 'z'}") < encode("{'': 1, '': 'a'}"));
    CHECK(encode("{'': 1, '': 'a'}") < encode("{'': 1, '': ''}"));
    // Field names inside the key are ignored.
    CHECK_EQ(encode("{x: 1, y: 2}"), encode("{'': 1, '': 2}"));
}

void testLayout() {
    const Ordering ascending = Ordering::allAscending();
    // Type byte 50 (positive number), 8-byte integer part, 8-byte fraction, then kEnd.
    CHECK_EQ(key_string::toHex(key_string::encode(fromjson("{'': 1}"), ascending)),
             std::string("320000000000000001000000000000000004"));
    CHECK_EQ(key_string::toHex(key_string::encode(fromjson("{'': 'ab'}"), ascending)), std::string("3C61620004"));
    CHECK_EQ(key_string::toHex(key_string::encode(fromjson("{'': true}"), ascending)), std::string("6F04"));
    // Descending inverts every byte of the value but not the end marker.
    CHECK_EQ(key_string::toHex(key_string::encode(fromjson("{'': true}"), Ordering::make(fromjson("{a: -1}")))),
             std::string("9004"));
}

void testDiscriminatorsAndRecordIds() {
    const Ordering ordering = Ordering::allAscending();
    const BSONObj key = fromjson("{'': 5}");
    const std::string before = key_string::encode(key, ordering, key_string::Discriminator::kExclusiveBefore);
    const std::string after = key_string::encode(key, ordering, key_string::Discriminator::kExclusiveAfter);
    const std::string inclusive = key_string::encode(key, ordering);

    key_string::Builder builder(ordering, key);
    const std::string withSmallId = key_string::withRecordId(builder.getBuffer(), RecordId(1));
    const std::string withLargeId = key_string::withRecordId(inclusive, RecordId(1'000'000));
    // before < (5, any RecordId) < after, and entries with equal keys are ordered by RecordId.
    CHECK(before < withSmallId);
    CHECK(withSmallId < withLargeId);
    CHECK(withLargeId < after);
    CHECK(after < key_string::encode(fromjson("{'': 6}"), ordering, key_string::Discriminator::kExclusiveBefore));

    CHECK(key_string::decodeRecordIdAtEnd(withLargeId) == RecordId(1'000'000));
    CHECK_EQ(std::string(key_string::withoutRecordId(withLargeId)), inclusive);

    key_string::Builder appended(ordering);
    appended.appendBSONElement(key.firstElement());
    appended.appendRecordId(RecordId(1));
    CHECK_EQ(appended.getBuffer(), withSmallId);
}

} // namespace

int main() {
    checkOrderMatchesBSON("{a: 1}");
    checkOrderMatchesBSON("{a: -1}");
    testCompoundKeys();
    testLayout();
    testDiscriminatorsAndRecordIds();
    return testing::report("key_string");
}
