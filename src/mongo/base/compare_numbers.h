#pragma once

#include <climits>
#include <cmath>

namespace mongo {

// Total orders over numbers of different types, returning -1, 0 or 1.
// NaN is defined to be equal to itself and less than every other number, so that numbers can be
// sorted and indexed even when NaN is present.

inline int compareInts(int left, int right) {
    return left == right ? 0 : left < right ? -1 : 1;
}

inline int compareLongs(long long left, long long right) {
    return left == right ? 0 : left < right ? -1 : 1;
}

inline int compareDoubles(double left, double right) {
    if (left == right) {
        return 0;
    }
    if (left < right) {
        return -1;
    }
    if (left > right) {
        return 1;
    }
    // At least one side is NaN.
    if (std::isnan(left)) {
        return std::isnan(right) ? 0 : -1;
    }
    return 1;
}

// Converting a long to double loses precision above 2^53, so compare without that conversion.
inline int compareLongToDouble(long long left, double right) {
    if (std::isnan(right)) {
        return 1;
    }
    constexpr long long kEndOfPreciseDoubles = 1LL << 53;
    if (left <= kEndOfPreciseDoubles && left >= -kEndOfPreciseDoubles) {
        return compareDoubles(static_cast<double>(left), right);
    }
    // Doubles outside the long range (including infinities) are above or below every long.
    constexpr double kBoundOfLongRange = -static_cast<double>(LLONG_MIN);  // 2^63
    if (right >= kBoundOfLongRange) {
        return -1;
    }
    if (right < -kBoundOfLongRange) {
        return 1;
    }
    // Here |left| > 2^53, so a fractional part of `right` cannot change the outcome after
    // truncating `right` to a long.
    return compareLongs(left, static_cast<long long>(right));
}

inline int compareDoubleToLong(double left, long long right) {
    return -compareLongToDouble(right, left);
}

} // namespace mongo
