#pragma once

#include <cstdint>

#include "mongo/bson/bsonobj.h"
#include "mongo/util/assert_util.h"

namespace mongo {

// The direction of each field of an index key pattern, packed into a bit mask: bit i set means
// field i is descending. {a: 1, b: -1} has bits 0b10.
class Ordering {
public:
    // Compound indexes have at most 32 fields.
    static constexpr int kMaxCompoundIndexKeys = 32;

    static Ordering make(const BSONObj& keyPattern) {
        std::uint32_t bits = 0;
        int i = 0;
        for (const BSONElement& element : keyPattern) {
            uassert(13103, "too many compound keys", i < kMaxCompoundIndexKeys);
            if (element.isNumber() && element.numberDouble() < 0) {
                bits |= std::uint32_t{1} << i;
            }
            ++i;
        }
        return Ordering(bits);
    }

    static Ordering allAscending() {
        return Ordering(0);
    }

    // The raw bit mask, e.g. to store the ordering on disk.
    static Ordering fromBits(std::uint32_t bits) {
        return Ordering(bits);
    }

    std::uint32_t bits() const {
        return bits_;
    }

    // 1 for ascending, -1 for descending.
    int get(int i) const {
        return descending(i) ? -1 : 1;
    }

    bool descending(int i) const {
        return i < kMaxCompoundIndexKeys && ((bits_ >> i) & 1) != 0;
    }

    friend bool operator==(Ordering left, Ordering right) {
        return left.bits_ == right.bits_;
    }

private:
    explicit Ordering(std::uint32_t bits) : bits_(bits) {}

    std::uint32_t bits_;
};

} // namespace mongo
