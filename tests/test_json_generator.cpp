#include <limits>
#include <string>

#include "check.hpp"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/bson/json.h"

using namespace mongo;

namespace {

constexpr auto kCanonical = JsonStringFormat::ExtendedCanonicalV2_0_0;
constexpr auto kRelaxed = JsonStringFormat::ExtendedRelaxedV2_0_0;

void testRelaxedBasics() {
    const BSONObj doc = BSON("a" << 1 << "b" << 2.0 << "c" << 0.1 << "l" << 5LL << "s"
                                 << "x\"y\\z\n\x01" << "arr" << BSON_ARRAY(true << BSONNULL)
                                 << "o" << BSON("k" << "v") << "e" << BSONObj());
    CHECK_EQ(doc.jsonString(),
             std::string(R"({"a":1,"b":2.0,"c":0.1,"l":5,"s":"x\"y\\z\n\u0001",)"
                         R"("arr":[true,null],"o":{"k":"v"},"e":{}})"));
}

void testCanonicalNumbers() {
    const BSONObj doc = BSON("i" << 1 << "l" << 2LL << "d" << 3.0 << "big" << 1e300);
    CHECK_EQ(doc.jsonString(kCanonical),
             std::string(R"({"i":{"$numberInt":"1"},"l":{"$numberLong":"2"},)"
                         R"("d":{"$numberDouble":"3.0"},"big":{"$numberDouble":"1e+300"}})"));
}

void testNonFiniteDoubles() {
    const BSONObj doc = BSON("n" << std::numeric_limits<double>::quiet_NaN() << "p"
                                 << std::numeric_limits<double>::infinity());
    CHECK_EQ(doc.jsonString(kRelaxed),
             std::string(R"({"n":{"$numberDouble":"NaN"},"p":{"$numberDouble":"Infinity"}})"));
}

void testDates() {
    const BSONObj doc = BSON("a" << Date_t::fromMillisSinceEpoch(1500) << "b"
                                 << Date_t::fromMillisSinceEpoch(-1));
    CHECK_EQ(doc.jsonString(kRelaxed),
             std::string(R"({"a":{"$date":"1970-01-01T00:00:01.500Z"},)"
                         R"("b":{"$date":{"$numberLong":"-1"}}})"));
    CHECK_EQ(doc.jsonString(kCanonical),
             std::string(R"({"a":{"$date":{"$numberLong":"1500"}},)"
                         R"("b":{"$date":{"$numberLong":"-1"}}})"));
}

void testOtherTypes() {
    const char bytes[] = {'\x01', '\x02'};
    BSONObjBuilder builder;
    builder.append("_id", OID::createFromString("507f1f77bcf86cd799439011"));
    builder.appendBinData("bin", 2, MD5Type, bytes);
    builder.appendRegex("re", "^a\"", "i");
    builder.append("ts", Timestamp(1, 2));
    builder.append("min", MINKEY).append("max", MAXKEY).append("u", BSONUndefined);
    CHECK_EQ(builder.obj().jsonString(),
             std::string(R"({"_id":{"$oid":"507f1f77bcf86cd799439011"},)"
                         R"("bin":{"$binary":{"base64":"AQI=","subType":"05"}},)"
                         R"("re":{"$regularExpression":{"pattern":"^a\"","options":"i"}},)"
                         R"("ts":{"$timestamp":{"t":1,"i":2}},"min":{"$minKey":1},)"
                         R"("max":{"$maxKey":1},"u":{"$undefined":true}})"));
}

void testElementJsonString() {
    const BSONObj doc = BSON("a" << BSON_ARRAY(1 << "x"));
    CHECK_EQ(doc["a"].jsonString(kRelaxed), std::string(R"("a":[1,"x"])"));
    CHECK_EQ(doc["a"].jsonString(kRelaxed, false), std::string(R"([1,"x"])"));
}

BSONObj everyType() {
    const char bytes[] = {'\x00', '\xff', '\x10'};
    BSONObjBuilder builder;
    builder.append("_id", OID::gen());
    builder.append("int", -7).append("long", 1LL).append("double", 0.1).append("negZero", -0.0);
    builder.append("tiny", 5e-324).append("huge", 1.7976931348623157e308);
    builder.append("str", "héllo \"\t\x7f").append("bool", true).appendNull("null");
    builder.append("date", Date_t::fromMillisSinceEpoch(1'700'000'000'123LL));
    builder.append("oldDate", Date_t::fromMillisSinceEpoch(-86'400'000LL));
    builder.appendBinData("bin", 3, BinDataGeneral, bytes);
    builder.appendRegex("re", "a/b\\d", "imsx");
    builder.append("ts", Timestamp(4'000'000'000u, 1));
    builder.append("min", MINKEY).append("max", MAXKEY).append("undef", BSONUndefined);
    builder.append("nested", BSON("arr" << BSON_ARRAY(1 << BSON("x" << 2LL) << BSONArray())));
    return builder.obj();
}

void testCanonicalRoundTrip() {
    const BSONObj original = everyType();
    const BSONObj reparsed = fromjson(original.jsonString(kCanonical));
    CHECK_EQ(reparsed.toString(), original.toString());
    CHECK(reparsed.binaryEqual(original));
}

void testRelaxedRoundTripLosesNumericTypes() {
    // Relaxed output prints a small long as a plain number, which parses back as an int.
    const BSONObj original = BSON("l" << 5LL);
    const BSONObj reparsed = fromjson(original.jsonString(kRelaxed));
    CHECK_EQ(reparsed["l"].type(), NumberInt);
}

} // namespace

int main() {
    testRelaxedBasics();
    testCanonicalNumbers();
    testNonFiniteDoubles();
    testDates();
    testOtherTypes();
    testElementJsonString();
    testCanonicalRoundTrip();
    testRelaxedRoundTripLosesNumericTypes();
    return testing::report("json_generator");
}
