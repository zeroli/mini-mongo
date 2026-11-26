#include "mongo/db/matcher/expression_parser.h"

#include <cmath>
#include <string>

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/matcher/expression_array.h"
#include "mongo/db/matcher/expression_leaf.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

constexpr int kMaxFilterDepth = 100;

using ExpressionPtr = std::unique_ptr<MatchExpression>;

bool startsWithDollar(std::string_view name) {
    return !name.empty() && name[0] == '$';
}

// {$gt: 1, $lt: 5} is an operator object; {x: 1} or {} is a value to compare against.
bool isOperatorObject(const BSONElement& element) {
    return element.type() == Object && !element.embeddedObject().isEmpty() &&
        startsWithDollar(element.embeddedObject().firstElement().fieldNameStringData());
}

// A list with a single child is replaced by that child.
ExpressionPtr collapse(std::unique_ptr<ListOfMatchExpression> list) {
    if (list->numChildren() == 1) {
        return list->releaseChild(0);
    }
    return list;
}

class Parser {
public:
    // Top level, and the inside of $and/$or/$nor and object-form $elemMatch.
    ExpressionPtr parseFilter(const BSONObj& filter, int depth) {
        checkDepth(depth);
        auto root = std::make_unique<AndMatchExpression>();
        for (BSONElement element : filter) {
            const std::string_view name = element.fieldNameStringData();
            if (startsWithDollar(name)) {
                parseTopLevelOperator(element, *root, depth);
            } else {
                parseField(name, element, *root, depth);
            }
        }
        return collapse(std::move(root));
    }

private:
    static void checkDepth(int depth) {
        uassert(ErrorCodes::BadValue,
                "exceeded depth limit of " + std::to_string(kMaxFilterDepth) + " when parsing filter",
                depth <= kMaxFilterDepth);
    }

    void parseTopLevelOperator(const BSONElement& element, AndMatchExpression& root, int depth) {
        const std::string_view name = element.fieldNameStringData();
        if (name == "$and" || name == "$or" || name == "$nor") {
            uassert(ErrorCodes::BadValue,
                    std::string(name) + " must be an array",
                    element.type() == Array);
            std::unique_ptr<ListOfMatchExpression> list;
            if (name == "$and") {
                list = std::make_unique<AndMatchExpression>();
            } else if (name == "$or") {
                list = std::make_unique<OrMatchExpression>();
            } else {
                list = std::make_unique<NorMatchExpression>();
            }
            for (BSONElement clause : element.embeddedObject()) {
                uassert(ErrorCodes::BadValue,
                        "$and/$or/$nor entries need to be full objects",
                        clause.type() == Object);
                list->add(parseFilter(clause.embeddedObject(), depth + 1));
            }
            uassert(ErrorCodes::BadValue,
                    std::string(name) + " argument must be a non-empty array",
                    list->numChildren() > 0);
            root.add(std::move(list));
            return;
        }
        if (name == "$comment") {
            return;
        }
        if (name == "$alwaysTrue" || name == "$alwaysFalse") {
            uassert(ErrorCodes::FailedToParse,
                    std::string(name) + " must be an integer value of 1",
                    element.isNumber() && element.numberDouble() == 1);
            if (name == "$alwaysTrue") {
                root.add(std::make_unique<AlwaysTrueMatchExpression>());
            } else {
                root.add(std::make_unique<AlwaysFalseMatchExpression>());
            }
            return;
        }
        uasserted(ErrorCodes::BadValue, "unknown top level operator: " + std::string(name));
    }

    // `path: value` or `path: {<operators>}`.
    void parseField(std::string_view path, const BSONElement& element, AndMatchExpression& root, int depth) {
        if (isOperatorObject(element)) {
            parseOperators(path, element.embeddedObject(), root, depth);
            return;
        }
        if (element.type() == RegEx) {
            root.add(std::make_unique<RegexMatchExpression>(path, element.regex(), element.regexFlags()));
            return;
        }
        root.add(std::make_unique<ComparisonMatchExpression>(MatchExpression::EQ, path, element));
    }

    // Adds one expression per operator of `operators` (e.g. {$gte: 1, $lt: 5}) to `root`.
    void parseOperators(std::string_view path, const BSONObj& operators, AndMatchExpression& root, int depth) {
        checkDepth(depth);
        for (BSONElement op : operators) {
            const std::string_view name = op.fieldNameStringData();
            uassert(ErrorCodes::BadValue, "unknown operator: " + std::string(name), startsWithDollar(name));
            if (name == "$options") {
                uassert(ErrorCodes::BadValue, "$options needs a $regex", operators.hasField("$regex"));
                continue;
            }
            if (auto expression = parseOperator(path, op, operators, depth)) {
                root.add(std::move(expression));
            }
        }
    }

    ExpressionPtr parseOperator(std::string_view path, const BSONElement& op, const BSONObj& operators, int depth) {
        const std::string_view name = op.fieldNameStringData();
        if (name == "$eq") {
            return comparison(MatchExpression::EQ, path, op);
        }
        if (name == "$lt") {
            return comparison(MatchExpression::LT, path, op);
        }
        if (name == "$lte") {
            return comparison(MatchExpression::LTE, path, op);
        }
        if (name == "$gt") {
            return comparison(MatchExpression::GT, path, op);
        }
        if (name == "$gte") {
            return comparison(MatchExpression::GTE, path, op);
        }
        if (name == "$ne") {
            uassert(ErrorCodes::BadValue, "Can't have regex as arg to $ne.", op.type() != RegEx);
            return std::make_unique<PathNotMatchExpression>(path, comparison(MatchExpression::EQ, path, op));
        }
        if (name == "$in") {
            return in(path, op);
        }
        if (name == "$nin") {
            return std::make_unique<PathNotMatchExpression>(path, in(path, op));
        }
        if (name == "$exists") {
            auto exists = std::make_unique<ExistsMatchExpression>(path);
            if (op.trueValue()) {
                return exists;
            }
            return std::make_unique<PathNotMatchExpression>(path, std::move(exists));
        }
        if (name == "$type") {
            return type(path, op);
        }
        if (name == "$size") {
            return size(path, op);
        }
        if (name == "$mod") {
            return mod(path, op);
        }
        if (name == "$regex") {
            return regex(path, op, operators);
        }
        if (name == "$all") {
            return all(path, op, depth);
        }
        if (name == "$elemMatch") {
            return elemMatch(path, op, depth);
        }
        if (name == "$not") {
            return negation(path, op, depth);
        }
        uasserted(ErrorCodes::BadValue, "unknown operator: " + std::string(name));
    }

    static ExpressionPtr comparison(MatchExpression::MatchType type, std::string_view path, const BSONElement& rhs) {
        return std::make_unique<ComparisonMatchExpression>(type, path, rhs);
    }

    static ExpressionPtr in(std::string_view path, const BSONElement& op) {
        uassert(ErrorCodes::BadValue, std::string(op.fieldNameStringData()) + " needs an array", op.type() == Array);
        for (BSONElement value : op.embeddedObject()) {
            uassert(ErrorCodes::BadValue, "cannot nest $ under $in", !isOperatorObject(value));
        }
        return std::make_unique<InMatchExpression>(path, op.embeddedObject());
    }

    static ExpressionPtr type(std::string_view path, const BSONElement& op) {
        TypeMatchExpression::TypeSet types;
        if (op.type() == Array) {
            for (BSONElement item : op.embeddedObject()) {
                uassertStatusOK(TypeMatchExpression::parseType(item, types));
            }
            uassert(ErrorCodes::FailedToParse,
                    "$type must match at least one type",
                    types.allNumbers || !types.types.empty());
        } else {
            uassertStatusOK(TypeMatchExpression::parseType(op, types));
        }
        return std::make_unique<TypeMatchExpression>(path, std::move(types));
    }

    static ExpressionPtr size(std::string_view path, const BSONElement& op) {
        uassert(ErrorCodes::BadValue, "$size needs a number", op.isNumber());
        const double value = op.numberDouble();
        uassert(ErrorCodes::BadValue, "$size must be a whole number", value == std::floor(value));
        uassert(ErrorCodes::BadValue, "$size may not be negative", value >= 0);
        return std::make_unique<SizeMatchExpression>(path, op.numberInt());
    }

    static ExpressionPtr mod(std::string_view path, const BSONElement& op) {
        uassert(ErrorCodes::BadValue, "malformed mod, needs to be an array", op.type() == Array);
        const BSONObj args = op.embeddedObject();
        uassert(ErrorCodes::BadValue, "malformed mod, not enough elements", args.nFields() >= 2);
        uassert(ErrorCodes::BadValue, "malformed mod, too many elements", args.nFields() == 2);
        const BSONElement divisor = args["0"];
        const BSONElement remainder = args["1"];
        uassert(ErrorCodes::BadValue,
                "malformed mod, divisor and remainder must be numbers",
                divisor.isNumber() && remainder.isNumber());
        return std::make_unique<ModMatchExpression>(path, divisor.numberLong(), remainder.numberLong());
    }

    static ExpressionPtr regex(std::string_view path, const BSONElement& op, const BSONObj& operators) {
        const BSONElement optionsElement = operators["$options"];
        std::string options;
        if (!optionsElement.eoo()) {
            uassert(ErrorCodes::BadValue, "$options has to be a string", optionsElement.type() == String);
            options = optionsElement.str();
        }
        if (op.type() == RegEx) {
            uassert(ErrorCodes::BadValue,
                    "options set in both $regex and $options",
                    options.empty() || std::string_view(op.regexFlags()).empty());
            return std::make_unique<RegexMatchExpression>(path, op.regex(), options.empty() ? op.regexFlags() : options);
        }
        uassert(ErrorCodes::BadValue, "$regex has to be a string", op.type() == String);
        return std::make_unique<RegexMatchExpression>(path, op.valueStringData(), options);
    }

    // {$all: [a, b]} is {path: a} AND {path: b}; {$all: [{$elemMatch: ...}, ...]} ANDs elemMatches.
    ExpressionPtr all(std::string_view path, const BSONElement& op, int depth) {
        uassert(ErrorCodes::BadValue, "$all needs an array", op.type() == Array);
        const BSONObj values = op.embeddedObject();
        if (values.isEmpty()) {
            return std::make_unique<AlwaysFalseMatchExpression>();
        }
        auto list = std::make_unique<AndMatchExpression>();
        const bool elemMatchForm = isOperatorObject(values.firstElement());
        for (BSONElement value : values) {
            if (elemMatchForm) {
                uassert(ErrorCodes::BadValue,
                        "$all/$elemMatch has to be consistent",
                        isOperatorObject(value) &&
                            value.embeddedObject().firstElement().fieldNameStringData() == "$elemMatch");
                list->add(elemMatch(path, value.embeddedObject().firstElement(), depth));
            } else {
                uassert(ErrorCodes::BadValue, "no $ expressions in $all", !isOperatorObject(value));
                if (value.type() == RegEx) {
                    list->add(std::make_unique<RegexMatchExpression>(path, value.regex(), value.regexFlags()));
                } else {
                    list->add(comparison(MatchExpression::EQ, path, value));
                }
            }
        }
        return collapse(std::move(list));
    }

    ExpressionPtr elemMatch(std::string_view path, const BSONElement& op, int depth) {
        uassert(ErrorCodes::BadValue, "$elemMatch needs an Object", op.type() == Object);
        const BSONObj spec = op.embeddedObject();
        // {$elemMatch: {$gt: 1}} tests the elements themselves; {$elemMatch: {a: 1}} or
        // {$elemMatch: {$or: [...]}} treats each element as a document.
        const std::string_view first = spec.isEmpty() ? std::string_view() : spec.firstElement().fieldNameStringData();
        const bool valueForm = startsWithDollar(first) && first != "$and" && first != "$or" && first != "$nor";
        if (!valueForm) {
            return std::make_unique<ElemMatchObjectMatchExpression>(path, parseFilter(spec, depth + 1));
        }
        auto result = std::make_unique<ElemMatchValueMatchExpression>(path);
        AndMatchExpression conditions;
        parseOperators("", spec, conditions, depth + 1);
        while (conditions.numChildren() > 0) {
            result->add(conditions.releaseChild(0));
        }
        return result;
    }

    // {$not: {$gt: 5}} or {$not: /regex/}.
    ExpressionPtr negation(std::string_view path, const BSONElement& op, int depth) {
        if (op.type() == RegEx) {
            return std::make_unique<PathNotMatchExpression>(
                path, std::make_unique<RegexMatchExpression>(path, op.regex(), op.regexFlags()));
        }
        uassert(ErrorCodes::BadValue, "$not needs a regex or a document", op.type() == Object);
        uassert(ErrorCodes::BadValue, "$not cannot be empty", !op.embeddedObject().isEmpty());
        uassert(ErrorCodes::BadValue, "$not needs operators, such as {$not: {$gt: 5}}", isOperatorObject(op));
        auto conditions = std::make_unique<AndMatchExpression>();
        parseOperators(path, op.embeddedObject(), *conditions, depth + 1);
        return std::make_unique<PathNotMatchExpression>(path, collapse(std::move(conditions)));
    }
};

} // namespace

StatusWithMatchExpression MatchExpressionParser::parse(const BSONObj& filter) {
    try {
        return Parser().parseFilter(filter, 0);
    } catch (const DBException& exception) {
        return exception.toStatus();
    }
}

} // namespace mongo
