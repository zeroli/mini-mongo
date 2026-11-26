#include <cmath>
#include <limits>
#include <string>

#include "check.hpp"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/util/assert_util.h"

using namespace mongo;

namespace {

const BSONObj kDoc = BSON("i" << 7 << "l" << 8LL << "d" << 2.5 << "s" << "hi" << "b" << false
                              << "dt" << Date_t::fromMillisSinceEpoch(1000) << "o"
                              << BSON("x" << 1) << "a" << BSON_ARRAY(1 << 2) << "n" << BSONNULL);

void testLayout() {
    const BSONElement element = kDoc["i"];
    CHECK_EQ(element.type(), NumberInt);
    CHECK_EQ(std::string(element.fieldName()), std::string("i"));
    CHECK_EQ(element.fieldNameStringData(), std::string_view("i"));
    CHECK_EQ(element.size(), 1 + 2 + 4);
    CHECK_EQ(element.valuesize(), 4);
    CHECK_EQ(element.rawdata(), kDoc.objdata() + 4);

    CHECK_EQ(kDoc["s"].size(), 1 + 2 + 4 + 3);
    CHECK_EQ(kDoc["o"].size(), 1 + 2 + BSON("x" << 1).objsize());
}

void testMissingFieldIsEOO() {
    const BSONElement missing = kDoc["nope"];
    CHECK(missing.eoo());
    CHECK_EQ(missing.type(), EOO);
    CHECK_EQ(std::string(missing.fieldName()), std::string());
    CHECK_EQ(missing.size(), 1);
    CHECK(BSONElement().eoo());
}

void testTypedAccessors() {
    CHECK_EQ(kDoc["i"].Int(), 7);
    CHECK_EQ(kDoc["l"].Long(), 8LL);
    CHECK_EQ(kDoc["d"].Double(), 2.5);
    CHECK_EQ(kDoc["s"].String(), std::string("hi"));
    CHECK_EQ(kDoc["s"].valueStringData(), std::string_view("hi"));
    CHECK_EQ(kDoc["b"].Bool(), false);
    CHECK_EQ(kDoc["dt"].Date().toMillisSinceEpoch(), 1000LL);
    CHECK_EQ(kDoc["o"].Obj().toString(), std::string("{ x: 1 }"));
    CHECK_EQ(kDoc["a"].Obj().toString(), std::string("{ 0: 1, 1: 2 }"));
}

void testCheckedAccessorsThrow() {
    CHECK_THROWS_CODE(kDoc["s"].Int(), static_cast<ErrorCodes::Error>(13111));
    try {
        kDoc["s"].Int();
    } catch (const DBException& exception) {
        CHECK_EQ(exception.reason(), std::string("wrong type for field (s) string != int"));
    }
    CHECK_THROWS_CODE(kDoc["i"].Long(), static_cast<ErrorCodes::Error>(13111));
    CHECK_THROWS_CODE(kDoc["i"].Obj(), static_cast<ErrorCodes::Error>(10065));
    CHECK_THROWS_CODE(kDoc["nope"].String(), static_cast<ErrorCodes::Error>(13111));
}

void testNumericConversions() {
    CHECK(kDoc["i"].isNumber());
    CHECK(kDoc["d"].isNumber());
    CHECK(!kDoc["s"].isNumber());
    CHECK_EQ(kDoc["i"].numberDouble(), 7.0);
    CHECK_EQ(kDoc["l"].numberInt(), 8);
    CHECK_EQ(kDoc["d"].numberInt(), 2);
    CHECK_EQ(kDoc["d"].numberLong(), 2LL);
    CHECK_EQ(kDoc["s"].numberLong(), 0LL);

    const BSONObj extremes = BSON("big" << 1e300 << "small" << -1e300 << "nan"
                                        << std::numeric_limits<double>::quiet_NaN() << "huge"
                                        << 5'000'000'000LL);
    CHECK_EQ(extremes["big"].numberLong(), std::numeric_limits<long long>::max());
    CHECK_EQ(extremes["small"].numberLong(), std::numeric_limits<long long>::min());
    CHECK_EQ(extremes["nan"].numberLong(), 0LL);
    CHECK_EQ(extremes["huge"].numberInt(), std::numeric_limits<int>::max());
}

void testTrueValue() {
    const BSONObj doc = BSON("zero" << 0 << "zeroDouble" << 0.0 << "zeroLong" << 0LL << "one" << 1
                                    << "empty" << "" << "f" << false << "t" << true << "null"
                                    << BSONNULL << "undefined" << BSONUndefined << "obj"
                                    << BSONObj());
    CHECK(!doc["zero"].trueValue());
    CHECK(!doc["zeroDouble"].trueValue());
    CHECK(!doc["zeroLong"].trueValue());
    CHECK(doc["one"].trueValue());
    CHECK(doc["empty"].trueValue());
    CHECK(!doc["f"].trueValue());
    CHECK(doc["t"].trueValue());
    CHECK(!doc["null"].trueValue());
    CHECK(!doc["undefined"].trueValue());
    CHECK(doc["obj"].trueValue());
    CHECK(!doc["missing"].trueValue());
}

void testStrIsLenient() {
    CHECK_EQ(kDoc["s"].str(), std::string("hi"));
    CHECK_EQ(kDoc["i"].str(), std::string());
}

void testBinDataAndRegex() {
    const char bytes[] = {'\x01', '\x02', '\x03'};
    BSONObjBuilder builder;
    builder.appendBinData("b", 3, MD5Type, bytes);
    builder.appendRegex("r", "^a.*", "im");
    const BSONObj doc = builder.obj();

    int length = 0;
    const char* data = doc["b"].binData(length);
    CHECK_EQ(length, 3);
    CHECK_EQ(std::string(data, 3), std::string(bytes, 3));
    CHECK_EQ(doc["b"].binDataType(), MD5Type);
    CHECK_EQ(std::string(doc["r"].regex()), std::string("^a.*"));
    CHECK_EQ(std::string(doc["r"].regexFlags()), std::string("im"));
}

void testAppendElements() {
    BSONObjBuilder builder;
    builder.append(kDoc["s"]);
    builder.appendAs(kDoc["i"], "renamed");
    CHECK(builder.obj().binaryEqual(BSON("s" << "hi" << "renamed" << 7)));

    // Elements flow through streams and array builders under new names.
    CHECK(BSON("y" << kDoc["o"]).binaryEqual(BSON("y" << BSON("x" << 1))));
    CHECK(BSON_ARRAY(kDoc["i"] << kDoc["s"]).binaryEqual(BSON_ARRAY(7 << "hi")));
}

} // namespace

int main() {
    testLayout();
    testMissingFieldIsEOO();
    testTypedAccessors();
    testCheckedAccessorsThrow();
    testNumericConversions();
    testTrueValue();
    testStrIsLenient();
    testBinDataAndRegex();
    testAppendElements();
    return testing::report("bsonelement");
}
