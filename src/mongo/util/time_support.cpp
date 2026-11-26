#include "mongo/util/time_support.h"

#include <cstdio>

namespace mongo {

namespace {

constexpr long long kMillisPerDay = 86'400'000;

long long floorDivide(long long value, long long divisor) {
    long long quotient = value / divisor;
    if ((value % divisor != 0) && ((value < 0) != (divisor < 0))) {
        --quotient;
    }
    return quotient;
}

// Days since 1970-01-01 for a proleptic Gregorian date (Howard Hinnant's algorithm).
long long daysFromCivil(long long year, unsigned month, unsigned day) {
    year -= month <= 2;
    const long long era = (year >= 0 ? year : year - 399) / 400;
    const auto yearOfEra = static_cast<unsigned>(year - era * 400);
    const unsigned dayOfYear = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const unsigned dayOfEra = yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100 + dayOfYear;
    return era * 146'097 + static_cast<long long>(dayOfEra) - 719'468;
}

void civilFromDays(long long days, long long& year, unsigned& month, unsigned& day) {
    days += 719'468;
    const long long era = (days >= 0 ? days : days - 146'096) / 146'097;
    const auto dayOfEra = static_cast<unsigned>(days - era * 146'097);
    const unsigned yearOfEra =
        (dayOfEra - dayOfEra / 1460 + dayOfEra / 36'524 - dayOfEra / 146'096) / 365;
    const unsigned dayOfYear = dayOfEra - (365 * yearOfEra + yearOfEra / 4 - yearOfEra / 100);
    const unsigned monthIndex = (5 * dayOfYear + 2) / 153;
    day = dayOfYear - (153 * monthIndex + 2) / 5 + 1;
    month = monthIndex < 10 ? monthIndex + 3 : monthIndex - 9;
    year = static_cast<long long>(yearOfEra) + era * 400 + (month <= 2);
}

bool readDigits(std::string_view text, std::size_t& position, int count, int& value) {
    if (position + count > text.size()) {
        return false;
    }
    value = 0;
    for (int i = 0; i < count; ++i) {
        const char c = text[position + i];
        if (c < '0' || c > '9') {
            return false;
        }
        value = value * 10 + (c - '0');
    }
    position += count;
    return true;
}

bool readChar(std::string_view text, std::size_t& position, char expected) {
    if (position < text.size() && text[position] == expected) {
        ++position;
        return true;
    }
    return false;
}

} // namespace

std::string dateToISOStringUTC(Date_t date) {
    const long long millis = date.toMillisSinceEpoch();
    const long long days = floorDivide(millis, kMillisPerDay);
    const long long millisOfDay = millis - days * kMillisPerDay;
    long long year;
    unsigned month;
    unsigned day;
    civilFromDays(days, year, month, day);

    const long long seconds = millisOfDay / 1000;
    char buffer[64];
    int length = std::snprintf(buffer,
                               sizeof(buffer),
                               "%04lld-%02u-%02uT%02lld:%02lld:%02lld",
                               year,
                               month,
                               day,
                               seconds / 3600,
                               seconds / 60 % 60,
                               seconds % 60);
    if (millisOfDay % 1000 != 0) {
        length += std::snprintf(buffer + length, sizeof(buffer) - length, ".%03lld", millisOfDay % 1000);
    }
    return std::string(buffer, length) + "Z";
}

StatusWith<Date_t> dateFromISOString(std::string_view text) {
    const auto fail = [&text] {
        return Status(ErrorCodes::BadValue, "invalid ISO-8601 date: " + std::string(text));
    };
    std::size_t position = 0;
    int year, month, day, hour, minute, second;
    if (!readDigits(text, position, 4, year) || !readChar(text, position, '-') ||
        !readDigits(text, position, 2, month) || !readChar(text, position, '-') ||
        !readDigits(text, position, 2, day) || !readChar(text, position, 'T') ||
        !readDigits(text, position, 2, hour) || !readChar(text, position, ':') ||
        !readDigits(text, position, 2, minute) || !readChar(text, position, ':') ||
        !readDigits(text, position, 2, second)) {
        return fail();
    }
    if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 59) {
        return fail();
    }

    int millis = 0;
    if (readChar(text, position, '.')) {
        if (!readDigits(text, position, 3, millis)) {
            return fail();
        }
    }

    long long offsetMinutes = 0;
    if (!readChar(text, position, 'Z')) {
        int sign = 0;
        if (readChar(text, position, '+')) {
            sign = 1;
        } else if (readChar(text, position, '-')) {
            sign = -1;
        } else {
            return fail();
        }
        int offsetHours, offsetMinutePart;
        if (!readDigits(text, position, 2, offsetHours) || !readChar(text, position, ':') ||
            !readDigits(text, position, 2, offsetMinutePart)) {
            return fail();
        }
        offsetMinutes = sign * (offsetHours * 60 + offsetMinutePart);
    }
    if (position != text.size()) {
        return fail();
    }

    const long long days = daysFromCivil(year, month, day);
    const long long localMillis =
        ((days * 24 + hour) * 60 + minute) * 60'000 + second * 1000LL + millis;
    return Date_t::fromMillisSinceEpoch(localMillis - offsetMinutes * 60'000);
}

} // namespace mongo
