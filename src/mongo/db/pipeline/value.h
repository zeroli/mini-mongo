#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "mongo/bson/bsonobj.h"
#include "mongo/util/time_support.h"

namespace mongo {

class BSONObjBuilder;

// One value flowing through an aggregation expression: any BSON value, or "missing" (the field
// does not exist). MongoDB has a dedicated Value/Document representation for this; mini-mongo
// keeps a single-element BSONObj {"": value}.
class Value {
public:
    // Missing.
    Value() = default;

    // Copies the element's value; EOO gives missing.
    explicit Value(const BSONElement& element);

    static Value null();
    static Value fromInt(int value);
    static Value fromLong(long long value);
    static Value fromDouble(double value);
    static Value fromBool(bool value);
    static Value fromString(std::string_view value);
    static Value fromDate(Date_t value);
    static Value fromObject(const BSONObj& value);
    // Missing elements are skipped.
    static Value fromArray(const std::vector<Value>& values);

    bool missing() const {
        return element_.eoo();
    }

    // Missing, null or undefined: what most operators treat as "no value".
    bool nullish() const {
        return missing() || element_.type() == jstNULL || element_.type() == Undefined;
    }

    BSONType type() const {
        return element_.type();
    }

    bool isNumeric() const {
        return element_.isNumber();
    }

    const BSONElement& element() const {
        return element_;
    }

    // Truthiness for $cond, $and, $or, $not: false for missing, null, false and 0.
    bool coerceToBool() const {
        return !missing() && element_.trueValue();
    }

    // Element values of an array (the value must be an array).
    std::vector<Value> arrayElements() const;

    // Appends under `name`; nothing for missing.
    void appendTo(BSONObjBuilder& builder, std::string_view name) const;

    // The type name used in error messages; "missing" for missing.
    std::string typeName() const;

    // "5", "\"x\"", "{ a: 1 }" or "MISSING".
    std::string toString() const;

    // BSON order (1 == 1.0); missing sorts before every value.
    static int compare(const Value& left, const Value& right);

private:
    BSONObj holder_;
    BSONElement element_;
};

// Orders Values for std::map / std::set, e.g. $group keys.
struct ValueLess {
    bool operator()(const Value& left, const Value& right) const {
        return Value::compare(left, right) < 0;
    }
};

// Adds or multiplies numbers keeping MongoDB's result type: int if every input is an int and the
// result fits, else long, else double (also when a long overflows).
class NumericFold {
public:
    explicit NumericFold(bool multiply);

    // `number` must be numeric.
    void apply(const BSONElement& number);

    Value result() const;

private:
    bool multiply_;
    BSONType widest_ = NumberInt;
    long long longValue_;
    double doubleValue_;
    bool overflowed_ = false;
};

} // namespace mongo
