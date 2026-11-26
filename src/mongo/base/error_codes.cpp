#include "mongo/base/error_codes.h"

#include <ostream>

namespace mongo {

std::string ErrorCodes::errorString(Error code) {
    switch (code) {
#define MINI_MONGO_ERROR_CASE(name, value) \
    case name:                             \
        return #name;
        MINI_MONGO_ERROR_CODES(MINI_MONGO_ERROR_CASE)
#undef MINI_MONGO_ERROR_CASE
    }
    return "Location" + std::to_string(static_cast<int>(code));
}

std::ostream& operator<<(std::ostream& stream, ErrorCodes::Error code) {
    return stream << ErrorCodes::errorString(code);
}

} // namespace mongo
