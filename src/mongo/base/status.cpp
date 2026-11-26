#include "mongo/base/status.h"

#include <ostream>

namespace mongo {

Status::Status(ErrorCodes::Error code, std::string reason) {
    if (code != ErrorCodes::OK) {
        error_ = std::make_shared<const ErrorInfo>(ErrorInfo{code, std::move(reason)});
    }
}

const std::string& Status::reason() const {
    static const std::string kEmpty;
    return error_ ? error_->reason : kEmpty;
}

std::string Status::toString() const {
    if (isOK()) {
        return "OK";
    }
    return codeString() + ": " + reason();
}

Status Status::withContext(std::string_view context) const {
    if (isOK()) {
        return *this;
    }
    std::string newReason{context};
    newReason += " :: caused by :: ";
    newReason += reason();
    return Status(code(), std::move(newReason));
}

std::ostream& operator<<(std::ostream& stream, const Status& status) {
    return stream << status.toString();
}

} // namespace mongo
