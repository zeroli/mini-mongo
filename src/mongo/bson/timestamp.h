#pragma once

#include <cstdint>
#include <iosfwd>
#include <string>

namespace mongo {

// The BSON Timestamp type: (seconds, increment), stored as one little-endian uint64 with the
// seconds in the high 32 bits so that comparing the uint64 orders by time, then increment.
// Replication uses it to order oplog entries; users rarely need it.
class Timestamp {
public:
    Timestamp() = default;
    Timestamp(std::uint32_t seconds, std::uint32_t increment) : seconds_(seconds), increment_(increment) {}

    static Timestamp fromULL(unsigned long long value) {
        return Timestamp(static_cast<std::uint32_t>(value >> 32), static_cast<std::uint32_t>(value));
    }

    std::uint32_t getSecs() const {
        return seconds_;
    }

    std::uint32_t getInc() const {
        return increment_;
    }

    unsigned long long asULL() const {
        return (static_cast<unsigned long long>(seconds_) << 32) | increment_;
    }

    std::string toString() const;

    friend bool operator==(const Timestamp& left, const Timestamp& right) {
        return left.asULL() == right.asULL();
    }
    friend bool operator!=(const Timestamp& left, const Timestamp& right) {
        return !(left == right);
    }
    friend bool operator<(const Timestamp& left, const Timestamp& right) {
        return left.asULL() < right.asULL();
    }

private:
    std::uint32_t seconds_ = 0;
    std::uint32_t increment_ = 0;
};

std::ostream& operator<<(std::ostream& stream, const Timestamp& timestamp);

} // namespace mongo
