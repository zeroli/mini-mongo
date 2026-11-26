#include "mongo/db/pipeline/expression.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <map>
#include <optional>

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

[[noreturn]] void fail(int code, const std::string& message) {
    uasserted(code, message);
}

class ExpressionConstant : public Expression {
public:
    explicit ExpressionConstant(Value value) : value_(std::move(value)) {}
    Value evaluate(const BSONObj&) const override {
        return value_;
    }

private:
    Value value_;
};

class ExpressionObject : public Expression {
public:
    void add(std::string name, std::unique_ptr<Expression> expression) {
        fields_.emplace_back(std::move(name), std::move(expression));
    }

    Value evaluate(const BSONObj& root) const override {
        BSONObjBuilder builder;
        for (const auto& [name, expression] : fields_) {
            expression->evaluate(root).appendTo(builder, name);
        }
        return Value::fromObject(builder.obj());
    }

private:
    std::vector<std::pair<std::string, std::unique_ptr<Expression>>> fields_;
};

class ExpressionArray : public Expression {
public:
    explicit ExpressionArray(std::vector<std::unique_ptr<Expression>> items) : items_(std::move(items)) {}

    Value evaluate(const BSONObj& root) const override {
        std::vector<Value> values;
        for (const auto& item : items_) {
            Value value = item->evaluate(root);
            // An array cannot hold "missing"; MongoDB stores null instead.
            values.push_back(value.missing() ? Value::null() : std::move(value));
        }
        return Value::fromArray(values);
    }

private:
    std::vector<std::unique_ptr<Expression>> items_;
};

// --- Arithmetic -------------------------------------------------------------------------------

bool anyNullish(const std::vector<Value>& args) {
    return std::any_of(args.begin(), args.end(), [](const Value& value) { return value.nullish(); });
}

Value add(const std::vector<Value>& args) {
    if (anyNullish(args)) {
        return Value::null();
    }
    NumericFold sum(false);
    std::optional<Date_t> date;
    for (const Value& arg : args) {
        if (arg.type() == Date) {
            uassert(16612, "only one date allowed in an $add expression", !date);
            date = arg.element().date();
        } else if (arg.isNumeric()) {
            sum.apply(arg.element());
        } else {
            fail(16554, "$add only supports numeric or date types, not " + arg.typeName());
        }
    }
    if (date) {
        const long long millis = std::llround(sum.result().element().numberDouble());
        return Value::fromDate(Date_t::fromMillisSinceEpoch(date->toMillisSinceEpoch() + millis));
    }
    return sum.result();
}

Value subtract(const std::vector<Value>& args) {
    const Value& left = args[0];
    const Value& right = args[1];
    if (left.nullish() || right.nullish()) {
        return Value::null();
    }
    if (left.type() == Date && right.type() == Date) {
        return Value::fromLong(left.element().date().toMillisSinceEpoch() - right.element().date().toMillisSinceEpoch());
    }
    if (left.type() == Date && right.isNumeric()) {
        return Value::fromDate(Date_t::fromMillisSinceEpoch(left.element().date().toMillisSinceEpoch() -
                                                            std::llround(right.element().numberDouble())));
    }
    if (!left.isNumeric() || !right.isNumeric()) {
        fail(16556, "cant $subtract a " + right.typeName() + " from a " + left.typeName());
    }
    if (left.type() == NumberDouble || right.type() == NumberDouble) {
        return Value::fromDouble(left.element().numberDouble() - right.element().numberDouble());
    }
    long long result = 0;
    if (__builtin_sub_overflow(left.element().numberLong(), right.element().numberLong(), &result)) {
        return Value::fromDouble(left.element().numberDouble() - right.element().numberDouble());
    }
    if (left.type() == NumberInt && right.type() == NumberInt && result >= std::numeric_limits<int>::min() &&
        result <= std::numeric_limits<int>::max()) {
        return Value::fromInt(static_cast<int>(result));
    }
    return Value::fromLong(result);
}

Value multiply(const std::vector<Value>& args) {
    if (anyNullish(args)) {
        return Value::null();
    }
    NumericFold product(true);
    for (const Value& arg : args) {
        if (!arg.isNumeric()) {
            fail(16555, "$multiply only supports numeric types, not " + arg.typeName());
        }
        product.apply(arg.element());
    }
    return product.result();
}

Value divide(const std::vector<Value>& args) {
    if (anyNullish(args)) {
        return Value::null();
    }
    if (!args[0].isNumeric() || !args[1].isNumeric()) {
        fail(16609, "$divide only supports numeric types, not " + args[0].typeName() + " and " + args[1].typeName());
    }
    const double divisor = args[1].element().numberDouble();
    uassert(ErrorCodes::BadValue, "can't $divide by zero", divisor != 0);
    return Value::fromDouble(args[0].element().numberDouble() / divisor);
}

Value mod(const std::vector<Value>& args) {
    if (anyNullish(args)) {
        return Value::null();
    }
    const Value& left = args[0];
    const Value& right = args[1];
    if (!left.isNumeric() || !right.isNumeric()) {
        fail(16611, "$mod only supports numeric types, not " + left.typeName() + " and " + right.typeName());
    }
    uassert(16610, "can't $mod by zero", right.element().numberDouble() != 0);
    if (left.type() == NumberDouble || right.type() == NumberDouble) {
        return Value::fromDouble(std::fmod(left.element().numberDouble(), right.element().numberDouble()));
    }
    const long long divisor = right.element().numberLong();
    // LLONG_MIN % -1 overflows in C++; the answer is 0.
    const long long result = divisor == -1 ? 0 : left.element().numberLong() % divisor;
    if (left.type() == NumberInt && right.type() == NumberInt) {
        return Value::fromInt(static_cast<int>(result));
    }
    return Value::fromLong(result);
}

Value absoluteValue(const std::vector<Value>& args) {
    const Value& arg = args[0];
    if (arg.nullish()) {
        return Value::null();
    }
    if (!arg.isNumeric()) {
        fail(28765, "$abs only supports numeric types, not " + arg.typeName());
    }
    if (arg.type() == NumberDouble) {
        return Value::fromDouble(std::fabs(arg.element().numberDouble()));
    }
    const long long value = arg.element().numberLong();
    uassert(28680, "can't take $abs of long long min", value != std::numeric_limits<long long>::min());
    if (arg.type() == NumberInt && value != std::numeric_limits<int>::min()) {
        return Value::fromInt(static_cast<int>(std::llabs(value)));
    }
    return Value::fromLong(std::llabs(value));
}

// --- Strings ----------------------------------------------------------------------------------

Value concat(const std::vector<Value>& args) {
    if (anyNullish(args)) {
        return Value::null();
    }
    std::string out;
    for (const Value& arg : args) {
        if (arg.type() != String) {
            fail(16702, "$concat only supports strings, not " + arg.typeName());
        }
        out += arg.element().valueStringData();
    }
    return Value::fromString(out);
}

std::string coerceToString(const Value& value) {
    if (value.nullish()) {
        return "";
    }
    return value.type() == String ? std::string(value.element().valueStringData()) : value.toString();
}

Value toUpper(const std::vector<Value>& args) {
    std::string text = coerceToString(args[0]);
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return std::toupper(c); });
    return Value::fromString(text);
}

Value toLower(const std::vector<Value>& args) {
    std::string text = coerceToString(args[0]);
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return std::tolower(c); });
    return Value::fromString(text);
}

// --- Comparison and logic ---------------------------------------------------------------------

Value compareThreeWay(const std::vector<Value>& args) {
    const int order = Value::compare(args[0], args[1]);
    return Value::fromInt((order > 0) - (order < 0));
}

template <bool (*Test)(int)>
Value comparison(const std::vector<Value>& args) {
    return Value::fromBool(Test(Value::compare(args[0], args[1])));
}

bool isEqual(int order) {
    return order == 0;
}
bool isNotEqual(int order) {
    return order != 0;
}
bool isGreater(int order) {
    return order > 0;
}
bool isGreaterOrEqual(int order) {
    return order >= 0;
}
bool isLess(int order) {
    return order < 0;
}
bool isLessOrEqual(int order) {
    return order <= 0;
}

Value logicalAnd(const std::vector<Value>& args) {
    return Value::fromBool(std::all_of(args.begin(), args.end(), [](const Value& v) { return v.coerceToBool(); }));
}

Value logicalOr(const std::vector<Value>& args) {
    return Value::fromBool(std::any_of(args.begin(), args.end(), [](const Value& v) { return v.coerceToBool(); }));
}

Value logicalNot(const std::vector<Value>& args) {
    return Value::fromBool(!args[0].coerceToBool());
}

Value cond(const std::vector<Value>& args) {
    return args[0].coerceToBool() ? args[1] : args[2];
}

Value ifNull(const std::vector<Value>& args) {
    for (std::size_t i = 0; i + 1 < args.size(); ++i) {
        if (!args[i].nullish()) {
            return args[i];
        }
    }
    return args.back();
}

// --- Arrays -----------------------------------------------------------------------------------

Value size(const std::vector<Value>& args) {
    if (args[0].type() != Array || args[0].missing()) {
        fail(17124, "The argument to $size must be an array. Type of argument is: " + args[0].typeName());
    }
    return Value::fromInt(args[0].element().embeddedObject().nFields());
}

Value arrayElemAt(const std::vector<Value>& args) {
    if (anyNullish(args)) {
        return Value::null();
    }
    if (args[0].type() != Array) {
        fail(28689, "$arrayElemAt's first argument must be an array, but is " + args[0].typeName());
    }
    if (!args[1].isNumeric()) {
        fail(28690, "$arrayElemAt's second argument must be a numeric value, but is " + args[1].typeName());
    }
    const std::vector<Value> elements = args[0].arrayElements();
    long long index = args[1].element().numberLong();
    if (index < 0) {
        index += static_cast<long long>(elements.size());
    }
    if (index < 0 || index >= static_cast<long long>(elements.size())) {
        return Value();
    }
    return elements[static_cast<std::size_t>(index)];
}

Value in(const std::vector<Value>& args) {
    if (args[1].missing() || args[1].type() != Array) {
        fail(40081, "$in requires an array as a second argument, found: " + args[1].typeName());
    }
    for (const Value& element : args[1].arrayElements()) {
        if (Value::compare(element, args[0]) == 0) {
            return Value::fromBool(true);
        }
    }
    return Value::fromBool(false);
}

// --- Operator table ---------------------------------------------------------------------------

using Evaluator = Value (*)(const std::vector<Value>&);

struct OperatorInfo {
    Evaluator evaluate;
    std::size_t minArgs;
    std::size_t maxArgs;  // SIZE_MAX for variadic.
};

constexpr std::size_t kVariadic = std::numeric_limits<std::size_t>::max();

const std::map<std::string, OperatorInfo, std::less<>>& operators() {
    static const std::map<std::string, OperatorInfo, std::less<>> table = {
        {"$add", {add, 0, kVariadic}},
        {"$subtract", {subtract, 2, 2}},
        {"$multiply", {multiply, 0, kVariadic}},
        {"$divide", {divide, 2, 2}},
        {"$mod", {mod, 2, 2}},
        {"$abs", {absoluteValue, 1, 1}},
        {"$concat", {concat, 0, kVariadic}},
        {"$toUpper", {toUpper, 1, 1}},
        {"$toLower", {toLower, 1, 1}},
        {"$cmp", {compareThreeWay, 2, 2}},
        {"$eq", {comparison<isEqual>, 2, 2}},
        {"$ne", {comparison<isNotEqual>, 2, 2}},
        {"$gt", {comparison<isGreater>, 2, 2}},
        {"$gte", {comparison<isGreaterOrEqual>, 2, 2}},
        {"$lt", {comparison<isLess>, 2, 2}},
        {"$lte", {comparison<isLessOrEqual>, 2, 2}},
        {"$and", {logicalAnd, 0, kVariadic}},
        {"$or", {logicalOr, 0, kVariadic}},
        {"$not", {logicalNot, 1, 1}},
        {"$cond", {cond, 3, 3}},
        {"$ifNull", {ifNull, 2, kVariadic}},
        {"$size", {size, 1, 1}},
        {"$arrayElemAt", {arrayElemAt, 2, 2}},
        {"$in", {in, 2, 2}},
    };
    return table;
}

class ExpressionOperator : public Expression {
public:
    ExpressionOperator(Evaluator evaluator, std::vector<std::unique_ptr<Expression>> args)
        : evaluator_(evaluator), args_(std::move(args)) {}

    Value evaluate(const BSONObj& root) const override {
        std::vector<Value> values;
        values.reserve(args_.size());
        for (const auto& arg : args_) {
            values.push_back(arg->evaluate(root));
        }
        return evaluator_(values);
    }

private:
    Evaluator evaluator_;
    std::vector<std::unique_ptr<Expression>> args_;
};

// {$cond: {if: ..., then: ..., else: ...}} is the same as {$cond: [..., ..., ...]}.
std::vector<std::unique_ptr<Expression>> parseCondObject(const BSONObj& spec) {
    BSONElement ifPart;
    BSONElement thenPart;
    BSONElement elsePart;
    for (const BSONElement& element : spec) {
        const std::string_view name = element.fieldNameStringData();
        if (name == "if") {
            ifPart = element;
        } else if (name == "then") {
            thenPart = element;
        } else if (name == "else") {
            elsePart = element;
        } else {
            fail(17083, "Unrecognized parameter to $cond: " + std::string(name));
        }
    }
    uassert(17080, "Missing 'if' parameter to $cond", !ifPart.eoo());
    uassert(17081, "Missing 'then' parameter to $cond", !thenPart.eoo());
    uassert(17082, "Missing 'else' parameter to $cond", !elsePart.eoo());
    std::vector<std::unique_ptr<Expression>> args;
    args.push_back(Expression::parseOperand(ifPart));
    args.push_back(Expression::parseOperand(thenPart));
    args.push_back(Expression::parseOperand(elsePart));
    return args;
}

std::unique_ptr<Expression> parseOperator(const BSONElement& spec) {
    const std::string_view name = spec.fieldNameStringData();
    if (name == "$literal") {
        return std::make_unique<ExpressionConstant>(Value(spec));
    }
    const auto& table = operators();
    const auto it = table.find(name);
    if (it == table.end()) {
        fail(ErrorCodes::InvalidPipelineOperator, "Unrecognized expression '" + std::string(name) + "'");
    }
    std::vector<std::unique_ptr<Expression>> args;
    if (name == "$cond" && spec.type() == Object) {
        args = parseCondObject(spec.embeddedObject());
    } else if (spec.type() == Array) {
        for (const BSONElement& arg : spec.embeddedObject()) {
            args.push_back(Expression::parseOperand(arg));
        }
    } else {
        args.push_back(Expression::parseOperand(spec));
    }
    const OperatorInfo& info = it->second;
    if (args.size() < info.minArgs || args.size() > info.maxArgs) {
        const std::string expected = info.minArgs == info.maxArgs
            ? "exactly " + std::to_string(info.minArgs)
            : "at least " + std::to_string(info.minArgs);
        fail(16020,
             "Expression " + std::string(name) + " takes " + expected + " arguments. " + std::to_string(args.size()) +
                 " were passed in.");
    }
    return std::make_unique<ExpressionOperator>(info.evaluate, std::move(args));
}

std::vector<std::string> splitFieldPath(std::string_view path) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true) {
        const std::size_t dot = path.find('.', start);
        const std::string_view part = path.substr(start, dot - start);
        uassert(15998, "FieldPath field names may not be empty strings.", !part.empty());
        uassert(16410, "FieldPath field names may not start with '$'.", part.front() != '$');
        parts.emplace_back(part);
        if (dot == std::string_view::npos) {
            return parts;
        }
        start = dot + 1;
    }
}

} // namespace

ExpressionFieldPath::ExpressionFieldPath(std::string_view path) {
    uassert(16872, "'$' by itself is not a valid FieldPath", !path.empty());
    if (path.front() != '$') {
        parts_ = splitFieldPath(path);
        return;
    }
    // A variable: "$ROOT", "$CURRENT.a", "$REMOVE".
    const std::size_t dot = path.find('.');
    const std::string_view variable = path.substr(1, dot == std::string_view::npos ? path.npos : dot - 1);
    if (variable == "REMOVE") {
        remove_ = true;
        return;
    }
    uassert(17276, "Use of undefined variable: " + std::string(variable), variable == "ROOT" || variable == "CURRENT");
    if (dot != std::string_view::npos) {
        parts_ = splitFieldPath(path.substr(dot + 1));
    }
}

namespace {

// Applies parts[index..] to `element`. An array applies the rest of the path to each of its
// elements and collects the results, so "$items.price" on {items: [{price: 1}, {price: 2}]} is [1, 2].
Value walkPath(const std::vector<std::string>& parts, const BSONElement& element, std::size_t index) {
    if (index == parts.size()) {
        return Value(element);
    }
    if (element.type() == Object) {
        const BSONElement child = element.embeddedObject().getField(parts[index]);
        return child.eoo() ? Value() : walkPath(parts, child, index + 1);
    }
    if (element.type() == Array) {
        std::vector<Value> values;
        for (const BSONElement& item : element.embeddedObject()) {
            Value value = walkPath(parts, item, index);
            if (!value.missing()) {
                values.push_back(std::move(value));
            }
        }
        return Value::fromArray(values);
    }
    return Value();
}

} // namespace

Value ExpressionFieldPath::evaluate(const BSONObj& root) const {
    if (remove_) {
        return Value();
    }
    if (parts_.empty()) {
        return Value::fromObject(root);
    }
    const BSONElement first = root.getField(parts_.front());
    return first.eoo() ? Value() : walkPath(parts_, first, 1);
}

std::unique_ptr<Expression> Expression::parseOperand(const BSONElement& element) {
    switch (element.type()) {
        case String: {
            const std::string_view text = element.valueStringData();
            if (!text.empty() && text.front() == '$') {
                return std::make_unique<ExpressionFieldPath>(text.substr(1));
            }
            break;
        }
        case Object:
            return parseObject(element.embeddedObject());
        case Array: {
            std::vector<std::unique_ptr<Expression>> items;
            for (const BSONElement& item : element.embeddedObject()) {
                items.push_back(parseOperand(item));
            }
            return std::make_unique<ExpressionArray>(std::move(items));
        }
        default:
            break;
    }
    return std::make_unique<ExpressionConstant>(Value(element));
}

std::unique_ptr<Expression> Expression::parseObject(const BSONObj& obj) {
    if (!obj.isEmpty() && obj.firstElement().fieldNameStringData().substr(0, 1) == "$") {
        uassert(15983,
                "an expression specification must contain exactly one field, the name of the expression. Found " +
                    std::to_string(obj.nFields()) + " fields in " + obj.toString(),
                obj.nFields() == 1);
        return parseOperator(obj.firstElement());
    }
    auto result = std::make_unique<ExpressionObject>();
    for (const BSONElement& field : obj) {
        const std::string_view name = field.fieldNameStringData();
        uassert(16410, "FieldPath field names may not start with '$'.", name.empty() || name.front() != '$');
        uassert(16412, "FieldPath field names may not contain '.'.", name.find('.') == std::string_view::npos);
        result->add(std::string(name), parseOperand(field));
    }
    return result;
}

} // namespace mongo
