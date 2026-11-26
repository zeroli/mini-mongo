#include <string>

#include "check.hpp"
#include "mongo/util/base64.h"
#include "mongo/util/hex.h"
#include "mongo/util/time_support.h"

using namespace mongo;

namespace {

void testHex() {
    const char bytes[] = {'\x00', '\x1f', '\xab'};
    CHECK_EQ(hexblob::encode(bytes, 3), std::string("001FAB"));
    CHECK_EQ(hexblob::encodeLower(bytes, 3), std::string("001fab"));
    CHECK_EQ(hexblob::decode("001fAB").getValue(), std::string(bytes, 3));
    CHECK(!hexblob::decode("abc").isOK());
    CHECK(!hexblob::decode("zz").isOK());
}

void testBase64() {
    CHECK_EQ(base64::encode(""), std::string(""));
    CHECK_EQ(base64::encode("M"), std::string("TQ=="));
    CHECK_EQ(base64::encode("Ma"), std::string("TWE="));
    CHECK_EQ(base64::encode("Man"), std::string("TWFu"));
    CHECK_EQ(base64::encode(std::string("\xff\xfe", 2)), std::string("//4="));

    CHECK_EQ(base64::decode("TQ==").getValue(), std::string("M"));
    CHECK_EQ(base64::decode("TWE=").getValue(), std::string("Ma"));
    CHECK_EQ(base64::decode("TWFu").getValue(), std::string("Man"));
    CHECK_EQ(base64::decode("//4=").getValue(), std::string("\xff\xfe", 2));
    CHECK(!base64::decode("TQ=").isOK());
    CHECK(!base64::decode("T=QA").isOK());
    CHECK(!base64::decode("TQ=a").isOK());
    CHECK(!base64::decode("T*==").isOK());
}

void testISODateFormat() {
    const auto iso = [](long long millis) {
        return dateToISOStringUTC(Date_t::fromMillisSinceEpoch(millis));
    };
    CHECK_EQ(iso(0), std::string("1970-01-01T00:00:00Z"));
    CHECK_EQ(iso(1500), std::string("1970-01-01T00:00:01.500Z"));
    CHECK_EQ(iso(-1), std::string("1969-12-31T23:59:59.999Z"));
    CHECK_EQ(iso(951'782'400'000LL), std::string("2000-02-29T00:00:00Z"));
    CHECK_EQ(iso(253'402'300'799'999LL), std::string("9999-12-31T23:59:59.999Z"));
}

void testISODateParse() {
    const auto millis = [](const char* text) {
        return dateFromISOString(text).getValue().toMillisSinceEpoch();
    };
    CHECK_EQ(millis("1970-01-01T00:00:00Z"), 0LL);
    CHECK_EQ(millis("1970-01-01T00:00:01.500Z"), 1500LL);
    CHECK_EQ(millis("1969-12-31T23:59:59.999Z"), -1LL);
    CHECK_EQ(millis("2000-02-29T08:00:00+08:00"), 951'782'400'000LL);
    CHECK_EQ(millis("2000-02-28T19:00:00-05:00"), 951'782'400'000LL);

    CHECK(!dateFromISOString("2000-02-29").isOK());
    CHECK(!dateFromISOString("2000-13-01T00:00:00Z").isOK());
    CHECK(!dateFromISOString("2000-01-01T00:00:00").isOK());
    CHECK(!dateFromISOString("2000-01-01T00:00:00Zjunk").isOK());
    CHECK_EQ(dateFromISOString("x").getStatus().code(), ErrorCodes::BadValue);
}

} // namespace

int main() {
    testHex();
    testBase64();
    testISODateFormat();
    testISODateParse();
    return testing::report("encoding");
}
