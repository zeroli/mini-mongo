#include "mongo/db/update/modifier_nodes.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/bson/dotted_path_support.h"
#include "mongo/db/matcher/expression_parser.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

BSONObj wrap(const BSONElement& element) {
    BSONObjBuilder builder;
    builder.appendAs(element, "");
    return builder.obj();
}

template <typename T>
BSONObj wrapValue(const T& value) {
    BSONObjBuilder builder;
    builder.append("", value);
    return builder.obj();
}

std::string lastPart(const std::string& path) {
    const std::size_t dot = path.rfind('.');
    return dot == std::string::npos ? path : path.substr(dot + 1);
}

// "{_id: 1}" as used in MongoDB's error messages.
std::string idForMessage(const ApplyContext& context) {
    const BSONElement id = context.originalDoc["_id"];
    return id.eoo() ? "{}" : "{" + id.toString() + "}";
}

void requireArray(const BSONElement& existing, const char* op, const std::string& path, const ApplyContext& context) {
    if (existing.type() == Array) {
        return;
    }
    if (std::string_view(op) == "$push") {
        uasserted(ErrorCodes::BadValue,
                  "The field '" + lastPart(path) + "' must be an array but is of type " + typeName(existing.type()) +
                      " in document " + idForMessage(context));
    }
    uasserted(ErrorCodes::BadValue,
              std::string("Cannot apply ") + op + " to a non-array field. Field named '" + lastPart(path) +
                  "' has a non-array type " + typeName(existing.type()));
}

bool containsValue(const std::vector<BSONElement>& values, const BSONElement& candidate) {
    return std::any_of(values.begin(), values.end(),
                       [&](const BSONElement& value) { return value.woCompare(candidate, false) == 0; });
}

ModifyResult arrayResult(const std::vector<BSONElement>& elements) {
    BSONArrayBuilder array;
    for (const BSONElement& element : elements) {
        array.append(element);
    }
    BSONObjBuilder holder;
    holder.appendArray("", array.arr());
    return ModifyResult::set(holder.obj());
}

std::vector<BSONElement> elementsOf(const BSONElement& array) {
    std::vector<BSONElement> elements;
    if (array.type() == Array) {
        for (BSONElement element : array.embeddedObject()) {
            elements.push_back(element);
        }
    }
    return elements;
}

} // namespace

// ---- $set / $setOnInsert ----

SetNode::SetNode(const BSONElement& value, bool onlyOnInsert) : value_(wrap(value)), onlyOnInsert_(onlyOnInsert) {}

ModifyResult SetNode::apply(const BSONElement&, const ApplyContext& context, const std::string&, bool) const {
    if (onlyOnInsert_ && !context.isInsert) {
        return ModifyResult::noop();
    }
    return ModifyResult::set(value_);
}

// ---- $inc / $mul ----

ArithmeticNode::ArithmeticNode(Op op, const BSONElement& operand) : op_(op), operand_(wrap(operand)) {
    uassert(ErrorCodes::TypeMismatch,
            std::string(op == Op::kAdd ? "Cannot increment" : "Cannot multiply") +
                " with non-numeric argument: {" + operand.toString() + "}",
            operand.isNumber());
}

ModifyResult ArithmeticNode::apply(const BSONElement& existing,
                                   const ApplyContext& context,
                                   const std::string& path,
                                   bool) const {
    const BSONElement operand = operand_.firstElement();
    const char* name = op_ == Op::kAdd ? "$inc" : "$mul";
    if (existing.eoo()) {
        if (op_ == Op::kAdd) {
            return ModifyResult::set(operand_);
        }
        // $mul on a missing field stores zero of the operand's type.
        switch (operand.type()) {
            case NumberInt:
                return ModifyResult::set(wrapValue(0));
            case NumberLong:
                return ModifyResult::set(wrapValue(0LL));
            default:
                return ModifyResult::set(wrapValue(0.0));
        }
    }
    if (!existing.isNumber()) {
        uasserted(ErrorCodes::TypeMismatch,
                  std::string("Cannot apply ") + name + " to a value of non-numeric type. " + idForMessage(context) +
                      " has the field '" + lastPart(path) + "' of non-numeric type " + typeName(existing.type()));
    }

    if (existing.type() == NumberDouble || operand.type() == NumberDouble) {
        const double left = existing.numberDouble();
        const double right = operand.numberDouble();
        return ModifyResult::set(wrapValue(op_ == Op::kAdd ? left + right : left * right));
    }
    const long long left = existing.numberLong();
    const long long right = operand.numberLong();
    long long result = 0;
    const bool overflow = op_ == Op::kAdd ? __builtin_add_overflow(left, right, &result)
                                          : __builtin_mul_overflow(left, right, &result);
    if (overflow) {
        uasserted(ErrorCodes::BadValue,
                  std::string("Failed to apply ") + name + " operations to current value (" + existing.toString(false) +
                      ") for document " + idForMessage(context));
    }
    const bool bothInts = existing.type() == NumberInt && operand.type() == NumberInt;
    if (bothInts && result >= std::numeric_limits<int>::min() && result <= std::numeric_limits<int>::max()) {
        return ModifyResult::set(wrapValue(static_cast<int>(result)));
    }
    return ModifyResult::set(wrapValue(result));
}

// ---- $min / $max ----

CompareNode::CompareNode(const BSONElement& value, bool isMax) : value_(wrap(value)), isMax_(isMax) {}

ModifyResult CompareNode::apply(const BSONElement& existing, const ApplyContext&, const std::string&, bool) const {
    if (existing.eoo()) {
        return ModifyResult::set(value_);
    }
    const int comparison = value_.firstElement().woCompare(existing, false);
    if ((isMax_ && comparison > 0) || (!isMax_ && comparison < 0)) {
        return ModifyResult::set(value_);
    }
    return ModifyResult::noop();
}

// ---- $currentDate ----

ModifyResult CurrentDateNode::apply(const BSONElement&, const ApplyContext& context, const std::string&, bool) const {
    if (asTimestamp_) {
        const auto seconds = static_cast<std::uint32_t>(context.now.toMillisSinceEpoch() / 1000);
        return ModifyResult::set(wrapValue(Timestamp(seconds, 1)));
    }
    return ModifyResult::set(wrapValue(context.now));
}

// ---- $rename ----

ModifyResult RenameSourceNode::apply(const BSONElement& existing, const ApplyContext&, const std::string& path, bool insideArray) const {
    uassert(ErrorCodes::BadValue, "The source field cannot be an array element, '" + path + "'", !insideArray);
    return existing.eoo() ? ModifyResult::noop() : ModifyResult::remove();
}

BSONElement RenameDestinationNode::source(const ApplyContext& context) const {
    std::string_view rest = sourcePath_;
    const BSONElement element = dotted_path_support::extractElementAtPathOrArrayAlongPath(context.originalDoc, rest);
    uassert(ErrorCodes::BadValue,
            "The source field cannot be an array element, '" + sourcePath_ + "'",
            !(element.type() == Array && !rest.empty()));
    return element;
}

bool RenameDestinationNode::createsMissingField(const ApplyContext& context) const {
    return !source(context).eoo();
}

ModifyResult RenameDestinationNode::apply(const BSONElement&, const ApplyContext& context, const std::string& path, bool insideArray) const {
    uassert(ErrorCodes::BadValue, "The destination field cannot be an array element, '" + path + "'", !insideArray);
    const BSONElement value = source(context);
    if (value.eoo()) {
        return ModifyResult::noop();
    }
    return ModifyResult::set(wrap(value));
}

// ---- $push ----

ModifyResult PushNode::apply(const BSONElement& existing, const ApplyContext& context, const std::string& path, bool) const {
    if (!existing.eoo()) {
        requireArray(existing, "$push", path, context);
    }
    std::vector<BSONElement> elements = elementsOf(existing);

    // $position counts from the front, or from the back when negative; it is clamped.
    auto insertAt = static_cast<long long>(elements.size());
    if (spec_.position) {
        const auto size = static_cast<long long>(elements.size());
        insertAt = *spec_.position >= 0 ? std::min(*spec_.position, size) : std::max(0LL, size + *spec_.position);
    }
    std::vector<BSONElement> pushed;
    for (BSONElement value : spec_.values) {
        pushed.push_back(value);
    }
    elements.insert(elements.begin() + insertAt, pushed.begin(), pushed.end());

    if (spec_.sortDirection) {
        const int direction = *spec_.sortDirection;
        std::stable_sort(elements.begin(), elements.end(), [direction](const BSONElement& left, const BSONElement& right) {
            return left.woCompare(right, false) * direction < 0;
        });
    } else if (spec_.sortPattern) {
        const SortPattern& pattern = *spec_.sortPattern;
        std::stable_sort(elements.begin(), elements.end(), [&pattern](const BSONElement& left, const BSONElement& right) {
            const BSONObj leftDoc = left.type() == Object ? left.embeddedObject() : BSONObj();
            const BSONObj rightDoc = right.type() == Object ? right.embeddedObject() : BSONObj();
            return pattern.compareSortKeys(pattern.computeSortKey(leftDoc), pattern.computeSortKey(rightDoc)) < 0;
        });
    }

    if (spec_.slice) {
        const auto size = static_cast<long long>(elements.size());
        if (*spec_.slice >= 0 && *spec_.slice < size) {
            elements.resize(static_cast<std::size_t>(*spec_.slice));
        } else if (*spec_.slice < 0 && -*spec_.slice < size) {
            elements.erase(elements.begin(), elements.end() + *spec_.slice);
        }
    }
    return arrayResult(elements);
}

// ---- $addToSet ----

ModifyResult AddToSetNode::apply(const BSONElement& existing, const ApplyContext& context, const std::string& path, bool) const {
    if (!existing.eoo()) {
        requireArray(existing, "$addToSet", path, context);
    }
    std::vector<BSONElement> elements = elementsOf(existing);
    bool added = false;
    for (BSONElement value : values_) {
        if (!containsValue(elements, value)) {
            elements.push_back(value);
            added = true;
        }
    }
    if (!added && !existing.eoo()) {
        return ModifyResult::noop();
    }
    return arrayResult(elements);
}

// ---- $pull / $pullAll ----

PullNode::PullNode(const BSONElement& condition) : condition_(wrap(condition)) {
    const BSONElement value = condition_.firstElement();
    const bool isOperatorObject = value.type() == Object && !value.embeddedObject().isEmpty() &&
        value.embeddedObject().firstElement().fieldNameStringData().substr(0, 1) == "$";
    const std::string_view firstOperator =
        isOperatorObject ? value.embeddedObject().firstElement().fieldNameStringData() : std::string_view();
    const bool isLogical = firstOperator == "$and" || firstOperator == "$or" || firstOperator == "$nor";
    matchElementsAsDocuments_ = value.type() == Object && (!isOperatorObject || isLogical);

    BSONObj filter;
    if (matchElementsAsDocuments_) {
        filter = value.embeddedObject();
    } else {
        BSONObjBuilder builder;
        builder.appendAs(value, "value");
        filter = builder.obj();
    }
    expression_ = uassertStatusOK(MatchExpressionParser::parse(filter));
}

bool PullNode::matches(const BSONElement& element) const {
    if (matchElementsAsDocuments_) {
        return element.type() == Object && expression_->matchesBSON(element.embeddedObject());
    }
    return expression_->matchesSingleElement(element);
}

ModifyResult PullNode::apply(const BSONElement& existing, const ApplyContext& context, const std::string& path, bool) const {
    if (existing.eoo()) {
        return ModifyResult::noop();
    }
    requireArray(existing, "$pull", path, context);
    std::vector<BSONElement> kept;
    for (BSONElement element : existing.embeddedObject()) {
        if (!matches(element)) {
            kept.push_back(element);
        }
    }
    if (kept.size() == static_cast<std::size_t>(existing.embeddedObject().nFields())) {
        return ModifyResult::noop();
    }
    return arrayResult(kept);
}

ModifyResult PullAllNode::apply(const BSONElement& existing, const ApplyContext& context, const std::string& path, bool) const {
    if (existing.eoo()) {
        return ModifyResult::noop();
    }
    requireArray(existing, "$pullAll", path, context);
    std::vector<BSONElement> toRemove;
    for (BSONElement value : values_) {
        toRemove.push_back(value);
    }
    std::vector<BSONElement> kept;
    for (BSONElement element : existing.embeddedObject()) {
        if (!containsValue(toRemove, element)) {
            kept.push_back(element);
        }
    }
    if (kept.size() == static_cast<std::size_t>(existing.embeddedObject().nFields())) {
        return ModifyResult::noop();
    }
    return arrayResult(kept);
}

// ---- $pop ----

ModifyResult PopNode::apply(const BSONElement& existing, const ApplyContext&, const std::string& path, bool) const {
    if (existing.eoo()) {
        return ModifyResult::noop();
    }
    uassert(ErrorCodes::BadValue,
            "Path '" + path + "' contains an element of non-array type '" + typeName(existing.type()) + "'",
            existing.type() == Array);
    std::vector<BSONElement> elements = elementsOf(existing);
    if (elements.empty()) {
        return ModifyResult::noop();
    }
    if (fromFront_) {
        elements.erase(elements.begin());
    } else {
        elements.pop_back();
    }
    return arrayResult(elements);
}

} // namespace mongo
