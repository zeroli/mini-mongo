#include <string>

#include "check.hpp"
#include "mongo/util/assert_util.h"

using namespace mongo;

namespace {

void testUassert() {
    uassert(ErrorCodes::BadValue, "never thrown", 1 + 1 == 2);

    try {
        uassert(ErrorCodes::TypeMismatch, "expected a number", false);
        CHECK(false);
    } catch (const AssertionException& exception) {
        CHECK_EQ(exception.code(), ErrorCodes::TypeMismatch);
        CHECK_EQ(exception.reason(), std::string("expected a number"));
        CHECK_EQ(std::string(exception.what()), std::string("TypeMismatch: expected a number"));
        CHECK_EQ(exception.toStatus().code(), ErrorCodes::TypeMismatch);
    }

    // Location codes without a name in ErrorCodes still work.
    CHECK_THROWS_CODE(uassert(13111, "wrong type for field", false),
                      static_cast<ErrorCodes::Error>(13111));
}

void testUassertMessageIsLazy() {
    int evaluations = 0;
    auto buildMessage = [&] {
        ++evaluations;
        return std::string("expensive");
    };
    uassert(ErrorCodes::BadValue, buildMessage(), true);
    CHECK_EQ(evaluations, 0);
    CHECK_THROWS_CODE(uassert(ErrorCodes::BadValue, buildMessage(), false), ErrorCodes::BadValue);
    CHECK_EQ(evaluations, 1);
}

void testUassertStatusOK() {
    uassertStatusOK(Status::OK());
    CHECK_THROWS_CODE(uassertStatusOK(Status(ErrorCodes::NamespaceNotFound, "ns not found")),
                      ErrorCodes::NamespaceNotFound);
}

void testMassert() {
    CHECK_THROWS(massert(ErrorCodes::InternalError, "internal", false), AssertionException);
    // AssertionException is a DBException is a std::exception.
    CHECK_THROWS(uasserted(ErrorCodes::BadValue, "x"), DBException);
    CHECK_THROWS(uasserted(ErrorCodes::BadValue, "x"), std::exception);
}

} // namespace

int main() {
    testUassert();
    testUassertMessageIsLazy();
    testUassertStatusOK();
    testMassert();
    return testing::report("assert_util");
}
