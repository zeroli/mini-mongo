#pragma once

#include <optional>
#include <ostream>
#include <utility>

#include "mongo/base/status.h"
#include "mongo/util/assert_util.h"

namespace mongo {

// Either a value of type T, or a non-OK Status. MongoDB's equivalent of std::expected.
template <typename T>
class StatusWith {
public:
    // Implicit so that functions can simply `return status;`. The status must be an error.
    StatusWith(Status status) : status_(std::move(status)) {
        invariant(!status_.isOK());
    }

    StatusWith(ErrorCodes::Error code, std::string reason) : StatusWith(Status(code, std::move(reason))) {}

    // Implicit so that functions can simply `return value;`.
    StatusWith(T value) : status_(Status::OK()), value_(std::move(value)) {}

    bool isOK() const {
        return status_.isOK();
    }

    const Status& getStatus() const {
        return status_;
    }

    const T& getValue() const& {
        invariant(isOK());
        return *value_;
    }

    T& getValue() & {
        invariant(isOK());
        return *value_;
    }

    // Returns by value so that `parse(x).getValue()` never yields a reference into a temporary.
    T getValue() && {
        invariant(isOK());
        return std::move(*value_);
    }

private:
    Status status_;
    std::optional<T> value_;
};

// Throws AssertionException if `statusWith` is an error, otherwise returns the moved-out value.
template <typename T>
T uassertStatusOK(StatusWith<T> statusWith) {
    uassertStatusOK(statusWith.getStatus());
    return std::move(statusWith).getValue();
}

} // namespace mongo
