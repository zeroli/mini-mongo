#include <ctime>
#include <set>
#include <string>

#include "check.hpp"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/bson/oid.h"
#include "mongo/util/assert_util.h"

using namespace mongo;

namespace {

void testDefaultIsZero() {
    CHECK_EQ(OID().toString(), std::string("000000000000000000000000"));
}

void testParseAndFormat() {
    const OID oid = OID::createFromString("507f1f77bcf86cd799439011");
    CHECK_EQ(oid.toString(), std::string("507f1f77bcf86cd799439011"));
    CHECK_EQ(OID::createFromString("507F1F77BCF86CD799439011"), oid);
    // The first 4 bytes are the big-endian creation time.
    CHECK_EQ(oid.getTimestamp(), 0x507f1f77u);
    CHECK_EQ(oid.asDateT().toMillisSinceEpoch(), 0x507f1f77LL * 1000);

    CHECK_EQ(OID::parse("507f").getStatus().code(), ErrorCodes::BadValue);
    CHECK_EQ(OID::parse("507f1f77bcf86cd79943901z").getStatus().code(), ErrorCodes::BadValue);
    CHECK_THROWS_CODE(OID::createFromString("nope"), ErrorCodes::BadValue);
}

void testGenerate() {
    const auto before = static_cast<std::uint32_t>(std::time(nullptr));
    const OID first = OID::gen();
    const OID second = OID::gen();
    const auto after = static_cast<std::uint32_t>(std::time(nullptr));

    CHECK(first != second);
    CHECK(first.getTimestamp() >= before);
    CHECK(first.getTimestamp() <= after);
    // Same process: the 5 random bytes are shared, the 3-byte counter increments.
    CHECK_EQ(std::string(first.view() + 4, 5), std::string(second.view() + 4, 5));
    const auto counterOf = [](const OID& oid) {
        const auto* bytes = reinterpret_cast<const unsigned char*>(oid.view());
        return (bytes[9] << 16) | (bytes[10] << 8) | bytes[11];
    };
    CHECK_EQ(counterOf(second), (counterOf(first) + 1) & 0xFFFFFF);
}

void testUniqueness() {
    std::set<std::string> seen;
    for (int i = 0; i < 10'000; ++i) {
        seen.insert(OID::gen().toString());
    }
    CHECK_EQ(seen.size(), 10'000u);
}

void testOrderingFollowsTime() {
    const Date_t date = Date_t::fromMillisSinceEpoch(1'700'000'000'000LL);
    const OID low = OID::minForDate(date);
    const OID high = OID::maxForDate(date);
    const OID inside = OID::createFromString("6553f100" "0102030405060708");
    CHECK_EQ(low.getTimestamp(), 1'700'000'000u);
    CHECK(low < inside);
    CHECK(inside < high);
    CHECK(high < OID::minForDate(Date_t::fromMillisSinceEpoch(1'700'000'001'000LL)));
}

void testRegenMachineId() {
    const OID before = OID::gen();
    OID::regenMachineId();
    const OID after = OID::gen();
    CHECK(std::string(before.view() + 4, 5) != std::string(after.view() + 4, 5));
}

void testHasher() {
    const OID oid = OID::gen();
    CHECK_EQ(OID::Hasher()(oid), OID::Hasher()(OID::from(oid.view())));
}

void testBSONIntegration() {
    const OID oid = OID::createFromString("507f1f77bcf86cd799439011");
    const BSONObj doc = BSON("_id" << oid);
    CHECK_EQ(doc.objsize(), 4 + 1 + 4 + 12 + 1);
    CHECK_EQ(doc["_id"].type(), jstOID);
    CHECK_EQ(doc["_id"].OID(), oid);
    CHECK_EQ(doc.toString(), std::string("{ _id: ObjectId('507f1f77bcf86cd799439011') }"));
    CHECK_THROWS_CODE(BSON("a" << 1)["a"].OID(), static_cast<ErrorCodes::Error>(13111));

    BSONObjBuilder builder;
    builder.genOID().append("x", 1);
    const BSONObj generated = builder.obj();
    CHECK_EQ(generated.firstElement().fieldNameStringData(), std::string_view("_id"));
    CHECK_EQ(generated.firstElement().type(), jstOID);
}

void testTimestampIntegration() {
    const BSONObj doc = BSON("ts" << Timestamp(100, 7));
    CHECK_EQ(doc["ts"].type(), bsonTimestamp);
    CHECK_EQ(doc["ts"].timestamp(), Timestamp(100, 7));
    CHECK_EQ(doc.toString(), std::string("{ ts: Timestamp(100, 7) }"));
    // Seconds occupy the high 32 bits, so the little-endian bytes are inc then secs.
    CHECK_EQ(doc.hexDump(), std::string("11 00 00 00 11 74 73 00 07 00 00 00 64 00 00 00 00"));
    CHECK(Timestamp(1, 99) < Timestamp(2, 0));
}

} // namespace

int main() {
    testDefaultIsZero();
    testParseAndFormat();
    testGenerate();
    testUniqueness();
    testOrderingFollowsTime();
    testRegenMachineId();
    testHasher();
    testBSONIntegration();
    testTimestampIntegration();
    return testing::report("oid");
}
