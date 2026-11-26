#pragma once

#include <chrono>
#include <string>
#include <string_view>

#include "mongo/base/status_with.h"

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

// "2024-01-02T03:04:05.006Z"; the fraction is omitted when the milliseconds are zero.
// Only valid for years 0..9999.
std::string dateToISOStringUTC(Date_t date);

// Parses "YYYY-MM-DDTHH:MM:SS[.fff](Z|+HH:MM|-HH:MM)".
StatusWith<Date_t> dateFromISOString(std::string_view text);

} // namespace mongo
