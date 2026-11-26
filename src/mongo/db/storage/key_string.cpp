#include "mongo/db/storage/key_string.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

#include "mongo/util/assert_util.h"
#include "mongo/util/hex.h"

namespace mongo {
namespace key_string {

namespace {

// Type bytes, taken from MongoDB's key_string.cpp so that hex dumps can be compared. Their order
// is the canonical BSON type order.
constexpr std::uint8_t kMinKey = 10;
constexpr std::uint8_t kUndefined = 15;
constexpr std::uint8_t kNullish = 20;
constexpr std::uint8_t kNumeric = 30;
constexpr std::uint8_t kStringLike = 60;
constexpr std::uint8_t kObject = 70;
constexpr std::uint8_t kArray = 80;
constexpr std::uint8_t kBinData = 90;
constexpr std::uint8_t kOID = 100;
constexpr std::uint8_t kBool = 110;
constexpr std::uint8_t kDate = 120;
constexpr std::uint8_t kTimestamp = 130;
constexpr std::uint8_t kRegEx = 140;
constexpr std::uint8_t kDBRef = 150;
constexpr std::uint8_t kCode = 160;
constexpr std::uint8_t kCodeWithScope = 170;
constexpr std::uint8_t kMaxKey = 240;

// Numbers of every BSON type share one encoding so that 1, 1.0 and NumberLong(1) are equal keys.
// MongoDB has 22 numeric subtypes to keep small integers short; mini-mongo uses a fixed width.
constexpr std::uint8_t kNumericNaN = kNumeric + 0;
constexpr std::uint8_t kNumericNegativeLargeMagnitude = kNumeric + 1;  // <= -2^63, including -Inf.
constexpr std::uint8_t kNumericNegative = kNumeric + 2;
constexpr std::uint8_t kNumericZero = kNumeric + 11;
constexpr std::uint8_t kNumericPositive = kNumeric + 20;
constexpr std::uint8_t kNumericPositiveLargeMagnitude = kNumeric + 21;  // >= 2^63, including +Inf.

constexpr std::uint8_t kBoolFalse = kBool + 0;
constexpr std::uint8_t kBoolTrue = kBool + 1;

// End-of-values marker and the discriminators around it.
constexpr std::uint8_t kLess = 1;
constexpr std::uint8_t kEnd = 4;
constexpr std::uint8_t kGreater = 254;

constexpr double kTwoTo63 = 9223372036854775808.0;
constexpr std::uint64_t kSignBit = std::uint64_t{1} << 63;

void appendByte(std::string& out, std::uint8_t byte) {
    out.push_back(static_cast<char>(byte));
}

// Big-endian, so that memcmp compares like the unsigned integer.
void appendUInt64(std::string& out, std::uint64_t value) {
    for (int shift = 56; shift >= 0; shift -= 8) {
        appendByte(out, static_cast<std::uint8_t>(value >> shift));
    }
}

void appendUInt32(std::string& out, std::uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) {
        appendByte(out, static_cast<std::uint8_t>(value >> shift));
    }
}

void invertBytes(std::string& bytes, std::size_t from) {
    for (std::size_t i = from; i < bytes.size(); ++i) {
        bytes[i] = static_cast<char>(~static_cast<unsigned char>(bytes[i]));
    }
}

std::uint64_t doubleBits(double value) {
    std::uint64_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

// The bit pattern of a non-negative double orders like the value. Negative numbers store their
// magnitude inverted, so a larger magnitude sorts first.
void appendMagnitude(std::string& out, bool negative, std::uint64_t integerPart, double fraction) {
    const std::size_t start = out.size();
    appendUInt64(out, integerPart);
    appendUInt64(out, doubleBits(fraction));
    if (negative) {
        invertBytes(out, start);
    }
}

void appendLargeMagnitude(std::string& out, bool negative, double magnitude) {
    appendByte(out, negative ? kNumericNegativeLargeMagnitude : kNumericPositiveLargeMagnitude);
    const std::size_t start = out.size();
    appendUInt64(out, doubleBits(magnitude));
    if (negative) {
        invertBytes(out, start);
    }
}

void appendDouble(std::string& out, double value) {
    if (std::isnan(value)) {
        appendByte(out, kNumericNaN);
        return;
    }
    if (value == 0) {  // Also -0.0.
        appendByte(out, kNumericZero);
        return;
    }
    const bool negative = value < 0;
    const double magnitude = std::fabs(value);
    if (magnitude >= kTwoTo63) {
        appendLargeMagnitude(out, negative, magnitude);
        return;
    }
    double integerPart;
    // modf is exact: integerPart + fraction == magnitude without rounding.
    const double fraction = std::modf(magnitude, &integerPart);
    appendByte(out, negative ? kNumericNegative : kNumericPositive);
    appendMagnitude(out, negative, static_cast<std::uint64_t>(integerPart), fraction);
}

void appendLong(std::string& out, long long value) {
    if (value == 0) {
        appendByte(out, kNumericZero);
        return;
    }
    if (value == std::numeric_limits<long long>::min()) {
        // -2^63 is exactly representable as a double, so it matches -9223372036854775808.0.
        appendLargeMagnitude(out, true, kTwoTo63);
        return;
    }
    const bool negative = value < 0;
    appendByte(out, negative ? kNumericNegative : kNumericPositive);
    appendMagnitude(out, negative, static_cast<std::uint64_t>(negative ? -value : value), 0.0);
}

// NUL bytes are escaped as 00 FF so that the terminating 00 sorts before any continuation:
// "a" < "a\0" < "ab".
void appendEscapedString(std::string& out, std::string_view value) {
    for (const char c : value) {
        out.push_back(c);
        if (c == '\0') {
            appendByte(out, 0xFF);
        }
    }
    appendByte(out, 0);
}

// The type byte used before a field name inside an object: one per canonical type, so that
// objects compare by (type, name, value) like BSONObj::woCompare.
std::uint8_t genericType(BSONType type) {
    switch (type) {
        case MinKey:
            return kMinKey;
        case Undefined:
            return kUndefined;
        case EOO:
        case jstNULL:
            return kNullish;
        case NumberDouble:
        case NumberInt:
        case NumberLong:
        case NumberDecimal:
            return kNumeric;
        case String:
        case Symbol:
            return kStringLike;
        case Object:
            return kObject;
        case Array:
            return kArray;
        case BinData:
            return kBinData;
        case jstOID:
            return kOID;
        case Bool:
            return kBool;
        case Date:
            return kDate;
        case bsonTimestamp:
            return kTimestamp;
        case RegEx:
            return kRegEx;
        case DBRef:
            return kDBRef;
        case Code:
            return kCode;
        case CodeWScope:
            return kCodeWithScope;
        case MaxKey:
            return kMaxKey;
    }
    return kNullish;
}

void appendValue(std::string& out, const BSONElement& element);

void appendObjectContents(std::string& out, const BSONObj& obj) {
    for (const BSONElement& element : obj) {
        appendByte(out, genericType(element.type()));
        const std::string_view name = element.fieldNameStringData();
        out.append(name.data(), name.size());
        appendByte(out, 0);
        appendValue(out, element);
    }
    appendByte(out, 0);
}

void appendValue(std::string& out, const BSONElement& element) {
    switch (element.type()) {
        case MinKey:
            appendByte(out, kMinKey);
            return;
        case MaxKey:
            appendByte(out, kMaxKey);
            return;
        case Undefined:
            appendByte(out, kUndefined);
            return;
        case EOO:
        case jstNULL:
            appendByte(out, kNullish);
            return;
        case NumberDouble:
            appendDouble(out, element._numberDouble());
            return;
        case NumberInt:
            appendLong(out, element._numberInt());
            return;
        case NumberLong:
            appendLong(out, element._numberLong());
            return;
        case String:
        case Symbol:
            appendByte(out, kStringLike);
            appendEscapedString(out, element.valueStringData());
            return;
        case Code:
            appendByte(out, kCode);
            appendEscapedString(out, element.valueStringData());
            return;
        case Object:
            appendByte(out, kObject);
            appendObjectContents(out, element.embeddedObject());
            return;
        case Array:
            appendByte(out, kArray);
            for (const BSONElement& item : element.embeddedObject()) {
                appendValue(out, item);
            }
            appendByte(out, 0);
            return;
        case BinData: {
            // BSON orders binData by length, then subtype, then bytes.
            int length = 0;
            const char* data = element.binData(length);
            appendByte(out, kBinData);
            appendUInt32(out, static_cast<std::uint32_t>(length));
            appendByte(out, static_cast<std::uint8_t>(element.binDataType()));
            out.append(data, static_cast<std::size_t>(length));
            return;
        }
        case jstOID:
            appendByte(out, kOID);
            out.append(element.value(), 12);
            return;
        case Bool:
            appendByte(out, element.boolean() ? kBoolTrue : kBoolFalse);
            return;
        case Date:
            appendByte(out, kDate);
            // Flipping the sign bit makes two's complement order like unsigned bytes.
            appendUInt64(out, static_cast<std::uint64_t>(element.date().toMillisSinceEpoch()) ^ kSignBit);
            return;
        case bsonTimestamp:
            appendByte(out, kTimestamp);
            appendUInt64(out, element.timestamp().asULL());
            return;
        case RegEx: {
            appendByte(out, kRegEx);
            const char* pattern = element.regex();
            out.append(pattern, std::strlen(pattern) + 1);
            const char* flags = element.regexFlags();
            out.append(flags, std::strlen(flags) + 1);
            return;
        }
        case NumberDecimal:
        case DBRef:
        case CodeWScope:
            break;
    }
    uasserted(ErrorCodes::NotImplemented,
              std::string("mini-mongo cannot index values of type ") + typeName(element.type()));
}

} // namespace

Builder::Builder(Ordering ordering, const BSONObj& key, Discriminator discriminator) : ordering_(ordering) {
    for (const BSONElement& element : key) {
        appendBSONElement(element);
    }
    appendDiscriminator(discriminator);
}

void Builder::appendBSONElement(const BSONElement& element) {
    invariant(!ended_);
    const std::size_t start = buffer_.size();
    appendValue(buffer_, element);
    if (ordering_.descending(numValues_)) {
        invertBytes(buffer_, start);
    }
    ++numValues_;
}

void Builder::endValues(Discriminator discriminator) {
    invariant(!ended_);
    if (discriminator == Discriminator::kExclusiveBefore) {
        appendByte(buffer_, kLess);
    } else if (discriminator == Discriminator::kExclusiveAfter) {
        appendByte(buffer_, kGreater);
    }
    appendByte(buffer_, kEnd);
    ended_ = true;
}

void Builder::appendDiscriminator(Discriminator discriminator) {
    endValues(discriminator);
}

void Builder::appendRecordId(const RecordId& recordId) {
    if (!ended_) {
        endValues(Discriminator::kInclusive);
    }
    appendUInt64(buffer_, static_cast<std::uint64_t>(recordId.getLong()) ^ kSignBit);
}

const std::string& Builder::getBuffer() {
    if (!ended_) {
        endValues(Discriminator::kInclusive);
    }
    return buffer_;
}

std::string encode(const BSONObj& key, Ordering ordering, Discriminator discriminator) {
    Builder builder(ordering, key, discriminator);
    return builder.getBuffer();
}

RecordId decodeRecordIdAtEnd(std::string_view keyString) {
    invariant(keyString.size() > 8);
    std::uint64_t value = 0;
    for (const char c : keyString.substr(keyString.size() - 8)) {
        value = (value << 8) | static_cast<unsigned char>(c);
    }
    return RecordId(static_cast<long long>(value ^ kSignBit));
}

std::string_view withoutRecordId(std::string_view keyString) {
    invariant(keyString.size() > 8);
    return keyString.substr(0, keyString.size() - 8);
}

std::string withRecordId(std::string_view keyString, const RecordId& recordId) {
    std::string out(keyString);
    appendUInt64(out, static_cast<std::uint64_t>(recordId.getLong()) ^ kSignBit);
    return out;
}

std::string toHex(std::string_view keyString) {
    return hexblob::encode(keyString.data(), keyString.size());
}

} // namespace key_string
} // namespace mongo
