#pragma once

#include <exception>
#include <string>

#include "mongo/base/status.h"

namespace mongo {

// Base class of every exception thrown by mini-mongo. It always carries a non-OK Status,
// so code can convert freely between the exception world and the Status world.
class DBException : public std::exception {
public:
    const char* what() const noexcept override {
        return what_.c_str();
    }

    const Status& toStatus() const {
        return status_;
    }

    ErrorCodes::Error code() const {
        return status_.code();
    }

    const std::string& reason() const {
        return status_.reason();
    }

protected:
    explicit DBException(Status status);

private:
    Status status_;
    std::string what_;
};

// Thrown by uassert (user errors) and massert (internal errors).
class AssertionException : public DBException {
public:
    explicit AssertionException(Status status) : DBException(std::move(status)) {}
};

[[noreturn]] void uasserted(int code, const std::string& message);
[[noreturn]] void uasserted(const Status& status);
[[noreturn]] void msgasserted(int code, const std::string& message);

// Prints the failed expression and aborts the process: an invariant failure means a bug.
[[noreturn]] void invariantFailed(const char* expression, const char* file, unsigned line);

// Converts an error Status into an AssertionException; no-op for OK.
inline void uassertStatusOK(const Status& status) {
    if (!status.isOK()) {
        uasserted(status);
    }
}

// Like MongoDB, `msg` is only evaluated when `expr` is false, so building it may be expensive.
#define uassert(code, msg, expr)                                \
    do {                                                        \
        if (!(expr)) {                                          \
            ::mongo::uasserted(static_cast<int>(code), (msg)); \
        }                                                       \
    } while (false)

#define massert(code, msg, expr)                                  \
    do {                                                          \
        if (!(expr)) {                                            \
            ::mongo::msgasserted(static_cast<int>(code), (msg)); \
        }                                                         \
    } while (false)

#define invariant(expr)                                               \
    do {                                                              \
        if (!(expr)) {                                                \
            ::mongo::invariantFailed(#expr, __FILE__, __LINE__);      \
        }                                                             \
    } while (false)

} // namespace mongo
