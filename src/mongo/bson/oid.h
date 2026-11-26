#pragma once

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <string>
#include <string_view>

#include "mongo/base/status_with.h"
#include "mongo/util/time_support.h"

namespace mongo {

// A 12-byte ObjectId, the default type of `_id`:
//
//   | 4 bytes: seconds since epoch, big-endian | 5 bytes: per-process random | 3 bytes: counter |
//
// The timestamp and counter are big-endian so that byte-wise comparison orders ObjectIds by
// creation time. This keeps inserts into the `_id` index mostly append-only.
class OID {
public:
    static constexpr int kOIDSize = 12;
    static constexpr int kTimestampSize = 4;
    static constexpr int kInstanceUniqueSize = 5;
    static constexpr int kIncrementSize = 3;

    // All zero bytes.
    OID() : data_{} {}

    // Generates a new, process-wide unique ObjectId.
    static OID gen();

    // Parses 24 hex digits.
    static StatusWith<OID> parse(std::string_view hex);

    // Like parse() but throws BadValue.
    static OID createFromString(std::string_view hex);

    // Copies 12 raw bytes, e.g. from a BSON element.
    static OID from(const void* bytes);

    // The smallest/largest ObjectId with the given creation time; useful for range queries on _id.
    static OID minForDate(Date_t date);
    static OID maxForDate(Date_t date);

    // Regenerates the per-process random bytes. A forked child must call this so that it does not
    // produce the same ObjectIds as its parent.
    static void regenMachineId();

    std::uint32_t getTimestamp() const;
    Date_t asDateT() const;

    // 24 lowercase hex digits.
    std::string toString() const;

    const char* view() const {
        return reinterpret_cast<const char*>(data_);
    }

    int compare(const OID& other) const;

    friend bool operator==(const OID& left, const OID& right) {
        return left.compare(right) == 0;
    }
    friend bool operator!=(const OID& left, const OID& right) {
        return left.compare(right) != 0;
    }
    friend bool operator<(const OID& left, const OID& right) {
        return left.compare(right) < 0;
    }

    struct Hasher {
        std::size_t operator()(const OID& oid) const;
    };

private:
    void setTimestamp(std::uint32_t seconds);

    unsigned char data_[kOIDSize];
};

std::ostream& operator<<(std::ostream& stream, const OID& oid);

} // namespace mongo
