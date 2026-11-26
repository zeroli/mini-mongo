#pragma once

#include <iosfwd>
#include <memory>
#include <string>
#include <string_view>

#include "mongo/base/error_codes.h"

namespace mongo {

// The result of an operation that can fail: either OK, or an error code plus a reason.
//
// Like MongoDB, an OK Status holds only a null pointer, so returning Status::OK() on the hot
// path is as cheap as returning a pointer. Error details live in an immutable, shared ErrorInfo,
// which makes copying an error Status cheap as well.
class Status {
public:
    static Status OK() {
        return Status();
    }

    // A code of ErrorCodes::OK yields an OK Status and the reason is ignored.
    Status(ErrorCodes::Error code, std::string reason);

    bool isOK() const {
        return !error_;
    }

    ErrorCodes::Error code() const {
        return error_ ? error_->code : ErrorCodes::OK;
    }

    std::string codeString() const {
        return ErrorCodes::errorString(code());
    }

    // Empty for an OK Status.
    const std::string& reason() const;

    // "OK" or "<CodeName>: <reason>".
    std::string toString() const;

    // Returns an error with the same code and reason "<context> :: caused by :: <reason>".
    // MongoDB uses this convention to build error chains while propagating a Status upward.
    Status withContext(std::string_view context) const;

    // Equality only compares codes, matching MongoDB semantics.
    friend bool operator==(const Status& left, const Status& right) {
        return left.code() == right.code();
    }
    friend bool operator!=(const Status& left, const Status& right) {
        return !(left == right);
    }
    friend bool operator==(const Status& status, ErrorCodes::Error code) {
        return status.code() == code;
    }
    friend bool operator!=(const Status& status, ErrorCodes::Error code) {
        return !(status == code);
    }

private:
    Status() = default;

    struct ErrorInfo {
        ErrorCodes::Error code;
        std::string reason;
    };

    std::shared_ptr<const ErrorInfo> error_;
};

std::ostream& operator<<(std::ostream& stream, const Status& status);

} // namespace mongo
