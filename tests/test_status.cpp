#include <sstream>
#include <string>

#include "check.hpp"
#include "mongo/base/status.h"
#include "mongo/base/status_with.h"

using namespace mongo;

namespace {

void testErrorCodes() {
    CHECK_EQ(static_cast<int>(ErrorCodes::BadValue), 2);
    CHECK_EQ(static_cast<int>(ErrorCodes::DuplicateKey), 11000);
    CHECK_EQ(ErrorCodes::errorString(ErrorCodes::NamespaceNotFound), std::string("NamespaceNotFound"));
    CHECK_EQ(ErrorCodes::errorString(static_cast<ErrorCodes::Error>(13111)), std::string("Location13111"));
}

void testOkStatus() {
    Status status = Status::OK();
    CHECK(status.isOK());
    CHECK_EQ(status.code(), ErrorCodes::OK);
    CHECK_EQ(status.reason(), std::string());
    CHECK_EQ(status.toString(), std::string("OK"));
    // An OK code ignores the reason.
    CHECK(Status(ErrorCodes::OK, "ignored").isOK());
}

void testErrorStatus() {
    Status status(ErrorCodes::BadValue, "x must be positive");
    CHECK(!status.isOK());
    CHECK_EQ(status.code(), ErrorCodes::BadValue);
    CHECK_EQ(status.codeString(), std::string("BadValue"));
    CHECK_EQ(status.reason(), std::string("x must be positive"));
    CHECK_EQ(status.toString(), std::string("BadValue: x must be positive"));

    std::ostringstream stream;
    stream << status;
    CHECK_EQ(stream.str(), std::string("BadValue: x must be positive"));

    // Copies share the same immutable ErrorInfo.
    Status copy = status;
    CHECK_EQ(copy.reason(), status.reason());
}

void testEquality() {
    CHECK(Status(ErrorCodes::BadValue, "a") == Status(ErrorCodes::BadValue, "b"));
    CHECK(Status(ErrorCodes::BadValue, "a") != Status(ErrorCodes::InternalError, "a"));
    CHECK(Status(ErrorCodes::BadValue, "a") == ErrorCodes::BadValue);
    CHECK(Status::OK() == ErrorCodes::OK);
}

void testWithContext() {
    Status inner(ErrorCodes::FailedToParse, "unexpected '}'");
    Status outer = inner.withContext("parsing filter");
    CHECK_EQ(outer.code(), ErrorCodes::FailedToParse);
    CHECK_EQ(outer.reason(), std::string("parsing filter :: caused by :: unexpected '}'"));
    CHECK(Status::OK().withContext("ignored").isOK());
}

StatusWith<int> parsePositive(int value) {
    if (value <= 0) {
        return Status(ErrorCodes::BadValue, "not positive");
    }
    return value;
}

void testStatusWith() {
    auto good = parsePositive(42);
    CHECK(good.isOK());
    CHECK_EQ(good.getValue(), 42);

    auto bad = parsePositive(-1);
    CHECK(!bad.isOK());
    CHECK_EQ(bad.getStatus().code(), ErrorCodes::BadValue);

    CHECK_EQ(uassertStatusOK(parsePositive(7)), 7);
    CHECK_THROWS_CODE(uassertStatusOK(parsePositive(0)), ErrorCodes::BadValue);
}

} // namespace

int main() {
    testErrorCodes();
    testOkStatus();
    testErrorStatus();
    testEquality();
    testWithContext();
    testStatusWith();
    return testing::report("status");
}
