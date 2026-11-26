#include "mongo/bson/timestamp.h"

#include <ostream>

namespace mongo {

std::string Timestamp::toString() const {
    return "Timestamp(" + std::to_string(seconds_) + ", " + std::to_string(increment_) + ")";
}

std::ostream& operator<<(std::ostream& stream, const Timestamp& timestamp) {
    return stream << timestamp.toString();
}

} // namespace mongo
