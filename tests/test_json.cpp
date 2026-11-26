#include <cmath>
#include <limits>
#include <string>

#include "check.hpp"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/bson/json.h"
#include "mongo/util/assert_util.h"

using namespace mongo;

namespace {

const ErrorCodes::Error kParseError = static_cast<ErrorCodes::Error>(16619);

// Compares bytes and prints both documents on mismatch.
#define CHECK_BSON_EQ(actual, expected) CHECK_EQ((actual).toString(), (expected).toString()); \
    CHECK((actual).binaryEqual(expected))

void testBasicDocument() {
    const BSONObj parsed = fromjson(
        "{a: 1, 'b': \"x\", \"c\": [1, 2.5, true, false, null], d: {e: -3}, $f_1: {}, g: []}");
    const BSONObj expected = BSON("a" << 1 << "b" << "x" << "c"
                                      << BSON_ARRAY(1 << 2.5 << true << false << BSONNULL) << "d"
                                      << BSON("e" << -3) << "$f_1" << BSONObj() << "g" << BSONArray());
    CHECK_BSON_EQ(parsed, expected);
}

void testEmptyInputs() {
    CHECK(fromjson("").binaryEqual(BSONObj()));
    CHECK(fromjson("   ").binaryEqual(BSONObj()));
    CHECK(fromjson("{}").binaryEqual(BSONObj()));
    CHECK(fromjson(" { } ").binaryEqual(BSONObj()));
}

void testTopLevelArray() {
    CHECK_BSON_EQ(fromjson("[1, 'a']"), BSON("0" << 1 << "1" << "a"));
}

void testNumberTypes() {
    const BSONObj doc = fromjson(
        "{i: 2147483647, minInt: -2147483648, l: 2147483648, maxLong: 9223372036854775807,"
        " tooBig: 9223372036854775808, d: 1.0, e: 1e3, neg: -0.5}");
    CHECK_EQ(doc["i"].type(), NumberInt);
    CHECK_EQ(doc["minInt"].type(), NumberInt);
    CHECK_EQ(doc["l"].type(), NumberLong);
    CHECK_EQ(doc["maxLong"].Long(), std::numeric_limits<long long>::max());
    CHECK_EQ(doc["tooBig"].type(), NumberDouble);
    CHECK_EQ(doc["d"].type(), NumberDouble);
    CHECK_EQ(doc["e"].Double(), 1000.0);
    CHECK_EQ(doc["neg"].Double(), -0.5);
}

void testSpecialNumbers() {
    const BSONObj doc = fromjson("{a: NaN, b: Infinity, c: -Infinity, d: undefined}");
    CHECK(std::isnan(doc["a"].Double()));
    CHECK_EQ(doc["b"].Double(), std::numeric_limits<double>::infinity());
    CHECK_EQ(doc["c"].Double(), -std::numeric_limits<double>::infinity());
    CHECK_EQ(doc["d"].type(), Undefined);
}

void testStringEscapes() {
    const BSONObj doc = fromjson(R"({s: "q\"s\'b\\/\/n\nt\tu\u00e9e\ud83d\ude00", t: 'it\'s'})");
    CHECK_EQ(doc["s"].String(), std::string("q\"s'b\\//n\nt\tu\xC3\xA9" "e\xF0\x9F\x98\x80"));
    CHECK_EQ(doc["t"].String(), std::string("it's"));
}

void testShellConstructors() {
    const BSONObj doc = fromjson(
        "{id: ObjectId('507f1f77bcf86cd799439011'), d1: new Date(1000), d2: Date(-5),"
        " d3: ISODate(\"1970-01-01T00:00:01Z\"), l1: NumberLong(5), l2: NumberLong(\"-6\"),"
        " i: NumberInt(3), ts: Timestamp(1, 2), u: UUID(\"00010203-0405-0607-0809-0a0b0c0d0e0f\"),"
        " r: /^a\\/b\\d/i}");
    CHECK_EQ(doc["id"].OID().toString(), std::string("507f1f77bcf86cd799439011"));
    CHECK_EQ(doc["d1"].Date().toMillisSinceEpoch(), 1000LL);
    CHECK_EQ(doc["d2"].Date().toMillisSinceEpoch(), -5LL);
    CHECK_EQ(doc["d3"].Date().toMillisSinceEpoch(), 1000LL);
    CHECK_EQ(doc["l1"].Long(), 5LL);
    CHECK_EQ(doc["l2"].Long(), -6LL);
    CHECK_EQ(doc["i"].Int(), 3);
    CHECK_EQ(doc["ts"].timestamp(), Timestamp(1, 2));
    CHECK_EQ(doc["u"].toString(false), std::string("UUID(\"00010203-0405-0607-0809-0a0b0c0d0e0f\")"));
    CHECK_EQ(std::string(doc["r"].regex()), std::string("^a/b\\d"));
    CHECK_EQ(std::string(doc["r"].regexFlags()), std::string("i"));

    CHECK_EQ(fromjson("{id: ObjectId()}")["id"].type(), jstOID);
}

void testExtendedJsonWrappers() {
    const BSONObj doc = fromjson(
        R"({"oid": {"$oid": "507f1f77bcf86cd799439011"},
            "date1": {"$date": "1970-01-01T00:00:01.500Z"},
            "date2": {"$date": {"$numberLong": "-1000"}},
            "date3": {"$date": 2000},
            "int": {"$numberInt": "7"},
            "long": {"$numberLong": "8"},
            "double": {"$numberDouble": "1.5"},
            "inf": {"$numberDouble": "-Infinity"},
            "min": {"$minKey": 1},
            "max": {"$maxKey": 1},
            "undef": {"$undefined": true},
            "bin": {"$binary": {"subType": "05", "base64": "AQI="}},
            "legacyBin": {"$binary": "AQI=", "$type": "0"},
            "re": {"$regularExpression": {"pattern": "^x", "options": "im"}},
            "ts": {"$timestamp": {"t": 10, "i": 20}}})");
    CHECK_EQ(doc["oid"].OID().toString(), std::string("507f1f77bcf86cd799439011"));
    CHECK_EQ(doc["date1"].Date().toMillisSinceEpoch(), 1500LL);
    CHECK_EQ(doc["date2"].Date().toMillisSinceEpoch(), -1000LL);
    CHECK_EQ(doc["date3"].Date().toMillisSinceEpoch(), 2000LL);
    CHECK_EQ(doc["int"].Int(), 7);
    CHECK_EQ(doc["long"].Long(), 8LL);
    CHECK_EQ(doc["double"].Double(), 1.5);
    CHECK_EQ(doc["inf"].Double(), -std::numeric_limits<double>::infinity());
    CHECK_EQ(doc["min"].type(), MinKey);
    CHECK_EQ(doc["max"].type(), MaxKey);
    CHECK_EQ(doc["undef"].type(), Undefined);
    CHECK_EQ(doc["bin"].toString(false), std::string("BinData(5, 0102)"));
    CHECK_EQ(doc["legacyBin"].toString(false), std::string("BinData(0, 0102)"));
    CHECK_EQ(doc["re"].toString(false), std::string("/^x/im"));
    CHECK_EQ(doc["ts"].timestamp(), Timestamp(10, 20));
}

void testQueryOperatorsStayObjects() {
    CHECK_BSON_EQ(fromjson("{age: {$gt: 5, $lte: 10}, name: {$in: ['a', 'b']}}"),
                  BSON("age" << BSON("$gt" << 5 << "$lte" << 10) << "name"
                             << BSON("$in" << BSON_ARRAY("a" << "b"))));
    // A wrapper keyword only counts as the first field of a nested object.
    CHECK_BSON_EQ(fromjson("{$oid: 1}"), BSON("$oid" << 1));
}

void testErrors() {
    const char* inputs[] = {
        "{a:}",
        "{a: 1",
        "{a: 1,}",
        "[1,]",
        "{1: 2}",
        "{a: 'x}",
        "{a: 1} extra",
        "{a: tru}",
        "{a: trueish}",
        "{a: /x/q}",
        "{a: {$oid: 'zz'}}",
        "{a: {$oid: '507f1f77bcf86cd799439011', b: 1}}",
        "{a: {$numberInt: '3000000000'}}",
        "{a: {$numberLong: 5}}",
        "{a: \"\\q\"}",
        "{a: \"\\ud83d\"}",
        "{a: 1.}",
        "{a: 1e999}",
        "{a: new Foo()}",
        "{a: ISODate('2020-01-01')}",
        "{a: {$binary: {base64: '###=', subType: '00'}}}",
        "{\"a\\u0000b\": 1}",
        "nonsense",
    };
    for (const char* input : inputs) {
        bool threw = false;
        try {
            fromjson(input);
        } catch (const DBException& exception) {
            threw = exception.code() == kParseError;
        }
        if (!threw) {
            std::cerr << "expected parse error for: " << input << '\n';
        }
        CHECK(threw);
    }
}

void testErrorMessage() {
    try {
        fromjson("{a: 1,,}");
        CHECK(false);
    } catch (const DBException& exception) {
        CHECK_EQ(exception.code(), kParseError);
        CHECK_EQ(exception.reason(),
                 std::string("code 9: FailedToParse: Expecting field name ([A-Za-z_$] or quoted "
                             "string): offset 6 of input"));
    }
}

void testDepthLimit() {
    std::string deep;
    for (int i = 0; i < 300; ++i) {
        deep += "{a: ";
    }
    deep += "1";
    for (int i = 0; i < 300; ++i) {
        deep += "}";
    }
    CHECK_THROWS_CODE(fromjson(deep), kParseError);
}

} // namespace

int main() {
    testBasicDocument();
    testEmptyInputs();
    testTopLevelArray();
    testNumberTypes();
    testSpecialNumbers();
    testStringEscapes();
    testShellConstructors();
    testExtendedJsonWrappers();
    testQueryOperatorsStayObjects();
    testErrors();
    testErrorMessage();
    testDepthLimit();
    return testing::report("json");
}
