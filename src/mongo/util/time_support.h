#pragma once

#include <chrono>

namespace mongo {

// A point in time with millisecond precision, stored as milliseconds since the Unix epoch.
// This is exactly what the BSON Date type stores.
class Date_t {
public:
    Date_t() = default;

    static Date_t fromMillisSinceEpoch(long long millis) {
        Date_t date;
        date.millis_ = millis;
        return date;
    }

    static Date_t now() {
        using namespace std::chrono;
        return fromMillisSinceEpoch(
            duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());
    }

    long long toMillisSinceEpoch() const {
        return millis_;
    }

    friend bool operator==(Date_t left, Date_t right) {
        return left.millis_ == right.millis_;
    }
    friend bool operator!=(Date_t left, Date_t right) {
        return !(left == right);
    }

private:
    long long millis_ = 0;
};

} // namespace mongo
