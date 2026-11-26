#pragma once

#include <iosfwd>
#include <string>
#include <string_view>

#include "mongo/bson/bsontypes.h"
#include "mongo/bson/oid.h"
#include "mongo/bson/timestamp.h"
#include "mongo/util/time_support.h"

namespace mongo {

class BSONObj;

// A read-only view of one element inside a BSON document: type byte, field name, value.
//
// A BSONElement does not own memory. It is only valid while the document it points into is
// alive, so never keep an element obtained from a temporary BSONObj.
//
// Accessors assume the bytes are well-formed; untrusted input must go through validateBSON first.
class BSONElement {
public:
    // The EOO element, returned when a field is not found.
    BSONElement();

    // `data` points at the element's type byte.
    explicit BSONElement(const char* data);

    BSONType type() const {
        return static_cast<BSONType>(static_cast<signed char>(*data_));
    }

    bool eoo() const {
        return type() == EOO;
    }

    bool ok() const {
        return !eoo();
    }

    int canonicalType() const {
        return canonicalizeBSONType(type());
    }

    // Empty for EOO.
    const char* fieldName() const {
        return eoo() ? "" : data_ + 1;
    }

    std::string_view fieldNameStringData() const {
        return std::string_view(fieldName(), fieldNameSize_ == 0 ? 0 : fieldNameSize_ - 1);
    }

    // Total bytes: type byte + field name with NUL + value.
    int size() const {
        return totalSize_;
    }

    const char* rawdata() const {
        return data_;
    }

    const char* value() const {
        return data_ + 1 + fieldNameSize_;
    }

    int valuesize() const {
        return totalSize_ - 1 - fieldNameSize_;
    }

    bool isNumber() const;
    bool isABSONObj() const {
        return type() == Object || type() == Array;
    }

    // Raw accessors: no type check, the caller must already know the type.
    double _numberDouble() const;
    int _numberInt() const;
    long long _numberLong() const;

    // Converts any numeric type; returns 0 for non-numbers. Out-of-range doubles are clamped.
    double numberDouble() const;
    long long numberLong() const;
    int numberInt() const;

    bool boolean() const;

    // Truthiness as used by query and aggregation: false for EOO, null, undefined, false and 0.
    bool trueValue() const;

    Date_t date() const;

    mongo::OID _oid() const;

    // For the Timestamp type.
    mongo::Timestamp timestamp() const;

    // For String, Code and Symbol: the string length including its NUL, and the bytes.
    int valuestrsize() const;
    const char* valuestr() const;
    std::string_view valueStringData() const;

    // The string value, or "" if this is not a String.
    std::string str() const;

    // For Object and Array. The result points into the same buffer as this element.
    BSONObj embeddedObject() const;

    const char* binData(int& length) const;
    BinDataType binDataType() const;

    const char* regex() const;
    const char* regexFlags() const;

    // Checked accessors: throw AssertionException(13111) when the type does not match.
    const BSONElement& chk(BSONType expected) const;
    std::string String() const;
    int Int() const;
    long long Long() const;
    double Double() const;
    bool Bool() const;
    Date_t Date() const;
    mongo::OID OID() const;
    BSONObj Obj() const;

    // Field lookup inside an embedded object: `doc["address"]["city"]`. Throws if not an object.
    BSONElement operator[](std::string_view fieldName) const;

    // Orders elements by canonical type, then (optionally) field name, then value; returns
    // negative, zero or positive. Numbers compare by value across int/long/double, so
    // {a: 1} and {a: 1.0} compare equal although their bytes differ.
    int woCompare(const BSONElement& other, bool considerFieldName = true) const;

    // Compares the values of two elements of the same canonical type; returns -1, 0 or 1.
    static int compareElements(const BSONElement& left, const BSONElement& right);

    // Byte-wise equality, including the field name.
    bool binaryEqual(const BSONElement& other) const;
    // Byte-wise equality of type and value, ignoring the field name.
    bool binaryEqualValues(const BSONElement& other) const;

    // Shell-like rendering, e.g. `age: 30` or `tags: [ "a", "b" ]`.
    std::string toString(bool includeFieldName = true) const;
    void toString(std::string& out, bool includeFieldName, int depth) const;

    // Extended JSON, e.g. `"_id": {"$oid": "..."}`. Throws NotImplemented for types without a
    // representation in mini-mongo (decimal, DBRef, code with scope).
    std::string jsonString(JsonStringFormat format, bool includeFieldName = true) const;
    void jsonString(std::string& out, JsonStringFormat format, bool includeFieldName) const;

private:
    const char* data_;
    int fieldNameSize_;  // Includes the NUL; 0 for EOO.
    int totalSize_;
};

std::ostream& operator<<(std::ostream& stream, const BSONElement& element);

// Orders by value only, so that 1, 1.0 and NumberLong(1) are equivalent keys.
struct BSONElementCmpWithoutField {
    bool operator()(const BSONElement& left, const BSONElement& right) const {
        return left.woCompare(right, false) < 0;
    }
};

} // namespace mongo
