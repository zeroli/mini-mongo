#include "mongo/bson/bsonelement.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <ostream>

#include "mongo/base/compare_numbers.h"
#include "mongo/base/data_view.h"
#include "mongo/bson/bsonobj.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

const char kEOOElement[] = {0};

// Inside BSONElement, `String`, `Bool` and `Date` name member functions, so the BSONType
// enumerators are written as mongo::String etc.
int computeSize(const char* data, int fieldNameSize) {
    const char* value = data + 1 + fieldNameSize;
    const int header = 1 + fieldNameSize;
    const auto readInt = [value](int offset) { return ConstDataView(value).read<int>(offset); };
    switch (static_cast<BSONType>(static_cast<signed char>(*data))) {
        case EOO:
            return 1;
        case Undefined:
        case jstNULL:
        case MinKey:
        case MaxKey:
            return header;
        case mongo::Bool:
            return header + 1;
        case NumberInt:
            return header + 4;
        case NumberDouble:
        case NumberLong:
        case mongo::Date:
        case bsonTimestamp:
            return header + 8;
        case jstOID:
            return header + 12;
        case NumberDecimal:
            return header + 16;
        case mongo::String:
        case Code:
        case Symbol:
            return header + 4 + readInt(0);
        case DBRef:
            return header + 4 + readInt(0) + 12;
        case Object:
        case Array:
        case CodeWScope:
            // The int32 prefix counts itself.
            return header + readInt(0);
        case BinData:
            return header + 4 + 1 + readInt(0);
        case RegEx: {
            const std::size_t patternSize = std::strlen(value) + 1;
            const std::size_t flagsSize = std::strlen(value + patternSize) + 1;
            return header + static_cast<int>(patternSize + flagsSize);
        }
    }
    msgasserted(10320, "BSONElement: bad type " + std::to_string(static_cast<int>(*data)));
}

long long clampToLong(double value) {
    if (std::isnan(value)) {
        return 0;
    }
    // 2^63 is exactly representable as a double, unlike LLONG_MAX.
    constexpr double kTwoTo63 = 9223372036854775808.0;
    if (value >= kTwoTo63) {
        return std::numeric_limits<long long>::max();
    }
    if (value < -kTwoTo63) {
        return std::numeric_limits<long long>::min();
    }
    return static_cast<long long>(value);
}

void appendDoubleNice(std::string& out, double value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.16g", value);
    out += buffer;
    // Keep doubles distinguishable from integers: 5.0 rather than 5. Skip inf, nan and 1e+20.
    if (std::strpbrk(buffer, ".ein") == nullptr) {
        out += ".0";
    }
}

void appendHex(std::string& out, const char* data, int length, const char* digits) {
    for (int i = 0; i < length; ++i) {
        const auto byte = static_cast<unsigned char>(data[i]);
        out += digits[byte >> 4];
        out += digits[byte & 0xF];
    }
}

constexpr const char* kUpperHex = "0123456789ABCDEF";
constexpr const char* kLowerHex = "0123456789abcdef";
constexpr int kMaxToStringRecursionDepth = 100;

} // namespace

BSONElement::BSONElement() : BSONElement(kEOOElement) {}

BSONElement::BSONElement(const char* data) : data_(data) {
    fieldNameSize_ = eoo() ? 0 : static_cast<int>(std::strlen(data_ + 1)) + 1;
    totalSize_ = computeSize(data_, fieldNameSize_);
}

bool BSONElement::isNumber() const {
    switch (type()) {
        case NumberDouble:
        case NumberInt:
        case NumberLong:
            return true;
        default:
            return false;
    }
}

double BSONElement::_numberDouble() const {
    return ConstDataView(value()).read<double>();
}

int BSONElement::_numberInt() const {
    return ConstDataView(value()).read<int>();
}

long long BSONElement::_numberLong() const {
    return ConstDataView(value()).read<long long>();
}

double BSONElement::numberDouble() const {
    switch (type()) {
        case NumberDouble:
            return _numberDouble();
        case NumberInt:
            return _numberInt();
        case NumberLong:
            return static_cast<double>(_numberLong());
        default:
            return 0;
    }
}

long long BSONElement::numberLong() const {
    switch (type()) {
        case NumberDouble:
            return clampToLong(_numberDouble());
        case NumberInt:
            return _numberInt();
        case NumberLong:
            return _numberLong();
        default:
            return 0;
    }
}

int BSONElement::numberInt() const {
    const long long value = numberLong();
    if (value > std::numeric_limits<int>::max()) {
        return std::numeric_limits<int>::max();
    }
    if (value < std::numeric_limits<int>::min()) {
        return std::numeric_limits<int>::min();
    }
    return static_cast<int>(value);
}

bool BSONElement::boolean() const {
    return *value() != 0;
}

bool BSONElement::trueValue() const {
    switch (type()) {
        case EOO:
        case jstNULL:
        case Undefined:
            return false;
        case mongo::Bool:
            return boolean();
        case NumberDouble:
            return _numberDouble() != 0;
        case NumberInt:
            return _numberInt() != 0;
        case NumberLong:
            return _numberLong() != 0;
        default:
            return true;
    }
}

Date_t BSONElement::date() const {
    return Date_t::fromMillisSinceEpoch(_numberLong());
}

mongo::OID BSONElement::_oid() const {
    return mongo::OID::from(value());
}

mongo::Timestamp BSONElement::timestamp() const {
    return mongo::Timestamp::fromULL(ConstDataView(value()).read<unsigned long long>());
}

int BSONElement::valuestrsize() const {
    return ConstDataView(value()).read<int>();
}

const char* BSONElement::valuestr() const {
    return value() + 4;
}

std::string_view BSONElement::valueStringData() const {
    return std::string_view(valuestr(), valuestrsize() - 1);
}

std::string BSONElement::str() const {
    return type() == mongo::String ? std::string(valueStringData()) : std::string();
}

BSONObj BSONElement::embeddedObject() const {
    invariant(isABSONObj());
    return BSONObj(value());
}

const char* BSONElement::binData(int& length) const {
    length = ConstDataView(value()).read<int>();
    return value() + 5;
}

BinDataType BSONElement::binDataType() const {
    return static_cast<BinDataType>(static_cast<unsigned char>(value()[4]));
}

const char* BSONElement::regex() const {
    return value();
}

const char* BSONElement::regexFlags() const {
    return value() + std::strlen(value()) + 1;
}

const BSONElement& BSONElement::chk(BSONType expected) const {
    if (type() != expected) {
        uasserted(13111,
                  "wrong type for field (" + std::string(fieldNameStringData()) + ") " +
                      typeName(type()) + " != " + typeName(expected));
    }
    return *this;
}

std::string BSONElement::String() const {
    return std::string(chk(mongo::String).valueStringData());
}

int BSONElement::Int() const {
    return chk(NumberInt)._numberInt();
}

long long BSONElement::Long() const {
    return chk(NumberLong)._numberLong();
}

double BSONElement::Double() const {
    return chk(NumberDouble)._numberDouble();
}

bool BSONElement::Bool() const {
    return chk(mongo::Bool).boolean();
}

Date_t BSONElement::Date() const {
    return chk(mongo::Date).date();
}

mongo::OID BSONElement::OID() const {
    return chk(jstOID)._oid();
}

BSONObj BSONElement::Obj() const {
    uassert(10065,
            "invalid parameter: expected an object (" + std::string(fieldNameStringData()) + ")",
            isABSONObj());
    return embeddedObject();
}

BSONElement BSONElement::operator[](std::string_view fieldName) const {
    // The embedded object is a view into the same buffer, so the result outlives the temporary.
    return Obj().getField(fieldName);
}

namespace {

int sign(int value) {
    return value < 0 ? -1 : value > 0 ? 1 : 0;
}

} // namespace

int BSONElement::woCompare(const BSONElement& other, bool considerFieldName) const {
    if (type() != other.type()) {
        if (const int diff = canonicalType() - other.canonicalType()) {
            return sign(diff);
        }
    }
    if (considerFieldName) {
        if (const int diff = fieldNameStringData().compare(other.fieldNameStringData())) {
            return sign(diff);
        }
    }
    return compareElements(*this, other);
}

int BSONElement::compareElements(const BSONElement& left, const BSONElement& right) {
    switch (left.type()) {
        case EOO:
        case Undefined:
        case jstNULL:
        case MinKey:
        case MaxKey:
            // These types carry no value; only the canonical type matters.
            return sign(left.canonicalType() - right.canonicalType());
        case mongo::Bool:
            return sign(left.boolean() - right.boolean());
        case bsonTimestamp:
            // Unsigned: a timestamp is (seconds, increment), not a signed date.
            return left.timestamp() < right.timestamp()    ? -1
                : left.timestamp() == right.timestamp() ? 0
                                                        : 1;
        case mongo::Date:
            return compareLongs(left._numberLong(), right._numberLong());
        case NumberInt:
            switch (right.type()) {
                case NumberInt:
                    return compareInts(left._numberInt(), right._numberInt());
                case NumberLong:
                    return compareLongs(left._numberInt(), right._numberLong());
                default:
                    // Every int is exactly representable as a double.
                    return compareDoubles(left._numberInt(), right._numberDouble());
            }
        case NumberLong:
            switch (right.type()) {
                case NumberInt:
                    return compareLongs(left._numberLong(), right._numberInt());
                case NumberLong:
                    return compareLongs(left._numberLong(), right._numberLong());
                default:
                    return compareLongToDouble(left._numberLong(), right._numberDouble());
            }
        case NumberDouble:
            switch (right.type()) {
                case NumberInt:
                    return compareDoubles(left._numberDouble(), right._numberInt());
                case NumberLong:
                    return compareDoubleToLong(left._numberDouble(), right._numberLong());
                default:
                    return compareDoubles(left._numberDouble(), right._numberDouble());
            }
        case jstOID:
            return sign(std::memcmp(left.value(), right.value(), mongo::OID::kOIDSize));
        case mongo::String:
        case Symbol:
        case Code:
            // Binary comparison of UTF-8 bytes; collations are out of scope.
            return sign(left.valueStringData().compare(right.valueStringData()));
        case Object:
        case Array:
            // Field names inside embedded documents always matter.
            return sign(left.embeddedObject().woCompare(right.embeddedObject(), BSONObj(), true));
        case BinData: {
            // Shorter binary sorts first, then by subtype, then by bytes.
            const int leftSize = ConstDataView(left.value()).read<int>();
            const int rightSize = ConstDataView(right.value()).read<int>();
            if (leftSize != rightSize) {
                return leftSize < rightSize ? -1 : 1;
            }
            return sign(std::memcmp(left.value() + 4, right.value() + 4, leftSize + 1));
        }
        case RegEx:
            if (const int diff = std::strcmp(left.regex(), right.regex())) {
                return sign(diff);
            }
            return sign(std::strcmp(left.regexFlags(), right.regexFlags()));
        case DBRef:
        case CodeWScope:
        case NumberDecimal:
            break;
    }
    uasserted(ErrorCodes::NotImplemented,
              std::string("comparison not supported for BSON type ") + typeName(left.type()));
}

bool BSONElement::binaryEqual(const BSONElement& other) const {
    return size() == other.size() && std::memcmp(data_, other.data_, size()) == 0;
}

bool BSONElement::binaryEqualValues(const BSONElement& other) const {
    return type() == other.type() && valuesize() == other.valuesize() &&
        std::memcmp(value(), other.value(), valuesize()) == 0;
}

std::string BSONElement::toString(bool includeFieldName) const {
    std::string out;
    toString(out, includeFieldName, 0);
    return out;
}

void BSONElement::toString(std::string& out, bool includeFieldName, int depth) const {
    if (depth > kMaxToStringRecursionDepth) {
        out += "...";
        return;
    }
    if (includeFieldName && !eoo()) {
        out += fieldNameStringData();
        out += ": ";
    }
    switch (type()) {
        case EOO:
            out += "EOO";
            break;
        case Object:
            embeddedObject().toString(out, false, depth + 1);
            break;
        case Array:
            embeddedObject().toString(out, true, depth + 1);
            break;
        case NumberDouble:
            appendDoubleNice(out, _numberDouble());
            break;
        case NumberInt:
            out += std::to_string(_numberInt());
            break;
        case NumberLong:
            out += std::to_string(_numberLong());
            break;
        case mongo::String:
        case Symbol:
            out += '"';
            out += valueStringData();
            out += '"';
            break;
        case Code:
            out += valueStringData();
            break;
        case mongo::Bool:
            out += boolean() ? "true" : "false";
            break;
        case mongo::Date:
            out += "new Date(" + std::to_string(date().toMillisSinceEpoch()) + ")";
            break;
        case jstNULL:
            out += "null";
            break;
        case Undefined:
            out += "undefined";
            break;
        case MinKey:
            out += "MinKey";
            break;
        case MaxKey:
            out += "MaxKey";
            break;
        case RegEx:
            out += '/';
            out += regex();
            out += '/';
            out += regexFlags();
            break;
        case jstOID:
            out += "ObjectId('" + _oid().toString() + "')";
            break;
        case BinData: {
            int length;
            const char* data = binData(length);
            if (binDataType() == newUUID && length == 16) {
                // 8-4-4-4-12 hex digits.
                out += "UUID(\"";
                appendHex(out, data, 4, kLowerHex);
                out += '-';
                appendHex(out, data + 4, 2, kLowerHex);
                out += '-';
                appendHex(out, data + 6, 2, kLowerHex);
                out += '-';
                appendHex(out, data + 8, 2, kLowerHex);
                out += '-';
                appendHex(out, data + 10, 6, kLowerHex);
                out += "\")";
                break;
            }
            out += "BinData(" + std::to_string(static_cast<int>(binDataType())) + ", ";
            appendHex(out, data, length, kUpperHex);
            out += ')';
            break;
        }
        case bsonTimestamp:
            out += timestamp().toString();
            break;
        default:
            out += "?type=" + std::to_string(static_cast<int>(type()));
            break;
    }
}

std::ostream& operator<<(std::ostream& stream, const BSONElement& element) {
    return stream << element.toString();
}

} // namespace mongo
