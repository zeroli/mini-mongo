#include "mongo/util/assert_util.h"

#include <cstdlib>
#include <iostream>

namespace mongo {

DBException::DBException(Status status) : status_(std::move(status)), what_(status_.toString()) {}

void uasserted(int code, const std::string& message) {
    uasserted(Status(static_cast<ErrorCodes::Error>(code), message));
}

void uasserted(const Status& status) {
    throw AssertionException(status);
}

void msgasserted(int code, const std::string& message) {
    // MongoDB also logs internal errors here; mini-mongo only writes to stderr.
    std::cerr << "Assertion: " << code << ": " << message << std::endl;
    throw AssertionException(Status(static_cast<ErrorCodes::Error>(code), message));
}

void invariantFailed(const char* expression, const char* file, unsigned line) {
    std::cerr << "Invariant failure " << expression << " " << file << ":" << line << std::endl;
    std::abort();
}

} // namespace mongo
