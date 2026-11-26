#include "mongo/db/pipeline/value.h"

#include <limits>

#include "mongo/bson/bsonmisc.h"
#include "mongo/bson/bsonobjbuilder.h"

namespace mongo {

namespace {

Value fromHolder(BSONObj holder) {
    return Value(holder.firstElement());
}

} // namespace

Value::Value(const BSONElement& element) {
    if (element.eoo()) {
        return;
    }
    BSONObjBuilder builder;
    builder.appendAs(element, "");
    holder_ = builder.obj();
    element_ = holder_.firstElement();
}

Value Value::null() {
    return fromHolder(BSON("" << BSONNULL));
}

Value Value::fromInt(int value) {
    return fromHolder(BSON("" << value));
}

Value Value::fromLong(long long value) {
    return fromHolder(BSON("" << value));
}

Value Value::fromDouble(double value) {
    return fromHolder(BSON("" << value));
}

Value Value::fromBool(bool value) {
    return fromHolder(BSON("" << value));
}

Value Value::fromString(std::string_view value) {
    return fromHolder(BSON("" << value));
}

Value Value::fromDate(Date_t value) {
    return fromHolder(BSON("" << value));
}

Value Value::fromObject(const BSONObj& value) {
    return fromHolder(BSON("" << value));
}

Value Value::fromArray(const std::vector<Value>& values) {
    BSONArrayBuilder array;
    for (const Value& value : values) {
        if (!value.missing()) {
            array.append(value.element());
        }
    }
    BSONObjBuilder builder;
    builder.appendArray("", array.arr());
    return fromHolder(builder.obj());
}

std::vector<Value> Value::arrayElements() const {
    std::vector<Value> values;
    for (const BSONElement& element : element_.embeddedObject()) {
        values.emplace_back(element);
    }
    return values;
}

void Value::appendTo(BSONObjBuilder& builder, std::string_view name) const {
    if (!missing()) {
        builder.appendAs(element_, name);
    }
}

std::string Value::typeName() const {
    return missing() ? "missing" : mongo::typeName(element_.type());
}

std::string Value::toString() const {
    return missing() ? "MISSING" : element_.toString(false);
}

int Value::compare(const Value& left, const Value& right) {
    if (left.missing() || right.missing()) {
        return static_cast<int>(right.missing()) - static_cast<int>(left.missing());
    }
    return left.element_.woCompare(right.element_, false);
}

NumericFold::NumericFold(bool multiply)
    : multiply_(multiply), longValue_(multiply ? 1 : 0), doubleValue_(multiply ? 1 : 0) {}

void NumericFold::apply(const BSONElement& number) {
    if (number.type() == NumberDouble) {
        widest_ = NumberDouble;
    } else if (number.type() == NumberLong && widest_ == NumberInt) {
        widest_ = NumberLong;
    }
    doubleValue_ = multiply_ ? doubleValue_ * number.numberDouble() : doubleValue_ + number.numberDouble();
    if (!overflowed_ && number.type() != NumberDouble) {
        const long long operand = number.numberLong();
        overflowed_ = multiply_ ? __builtin_mul_overflow(longValue_, operand, &longValue_)
                                : __builtin_add_overflow(longValue_, operand, &longValue_);
    }
}

Value NumericFold::result() const {
    if (widest_ == NumberDouble || overflowed_) {
        return Value::fromDouble(doubleValue_);
    }
    if (widest_ == NumberInt && longValue_ >= std::numeric_limits<int>::min() &&
        longValue_ <= std::numeric_limits<int>::max()) {
        return Value::fromInt(static_cast<int>(longValue_));
    }
    return Value::fromLong(longValue_);
}

} // namespace mongo
