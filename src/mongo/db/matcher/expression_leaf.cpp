#include "mongo/db/matcher/expression_leaf.h"

#include <cmath>

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/matcher/path.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

const char* comparisonOperatorName(MatchExpression::MatchType type) {
    switch (type) {
        case MatchExpression::EQ:
            return "$eq";
        case MatchExpression::LT:
            return "$lt";
        case MatchExpression::LTE:
            return "$lte";
        case MatchExpression::GT:
            return "$gt";
        case MatchExpression::GTE:
            return "$gte";
        default:
            msgasserted(ErrorCodes::InternalError, "not a comparison");
    }
}

bool isNaN(const BSONElement& element) {
    return element.type() == NumberDouble && std::isnan(element._numberDouble());
}

BSONObj wrapElement(const BSONElement& element) {
    BSONObjBuilder builder;
    builder.appendAs(element, "");
    return builder.obj();
}

struct TypeAlias {
    const char* name;
    BSONType type;
};

constexpr TypeAlias kTypeAliases[] = {
    {"double", NumberDouble},  {"string", String},         {"object", Object},
    {"array", Array},          {"binData", BinData},       {"undefined", Undefined},
    {"objectId", jstOID},      {"bool", Bool},             {"date", Date},
    {"null", jstNULL},         {"regex", RegEx},           {"dbPointer", DBRef},
    {"javascript", Code},      {"symbol", Symbol},         {"javascriptWithScope", CodeWScope},
    {"int", NumberInt},        {"timestamp", bsonTimestamp}, {"long", NumberLong},
    {"decimal", NumberDecimal}, {"minKey", MinKey},        {"maxKey", MaxKey},
};

} // namespace

// ---- PathMatchExpression ----

bool PathMatchExpression::matchesBSON(const BSONObj& doc, MatchDetails* details) const {
    return traversePath(doc, fieldRef_, traverseLeafArray_, [&](const BSONElement& value, std::string_view offset) {
        if (!matchesSingleElement(value, details)) {
            return false;
        }
        if (details && !offset.empty()) {
            details->setElemMatchKey(std::string(offset));
        }
        return true;
    });
}

void PathMatchExpression::serialize(BSONObjBuilder& builder) const {
    BSONObjBuilder operators(builder.subobjStart(path_));
    serializeOperators(operators);
}

// ---- ComparisonMatchExpression ----

ComparisonMatchExpression::ComparisonMatchExpression(MatchType type,
                                                     std::string_view path,
                                                     const BSONElement& rhs)
    : PathMatchExpression(type, path, true), rhsHolder_(wrapElement(rhs)), rhs_(rhsHolder_.firstElement()) {
    uassert(ErrorCodes::BadValue, "cannot compare to undefined", rhs_.type() != Undefined);
}

bool ComparisonMatchExpression::compare(MatchType type, const BSONElement& element, const BSONElement& rhs) {
    if (element.type() != rhs.type()) {
        const int elementType = element.canonicalType();
        const int rhsType = rhs.canonicalType();
        if (elementType != rhsType) {
            // Missing/undefined (0) and null (5) are treated as equal.
            if (elementType + rhsType == 5) {
                return type == EQ || type == LTE || type == GTE;
            }
            // MinKey and MaxKey bound every other type.
            if (rhs.type() == MaxKey) {
                return type == LT || type == LTE;
            }
            if (rhs.type() == MinKey) {
                return type == GT || type == GTE;
            }
            return false;
        }
    }

    if (type != EQ && (isNaN(element) || isNaN(rhs))) {
        // NaN only compares equal to NaN; it is neither less nor greater than anything.
        return (type == LTE || type == GTE) && isNaN(element) && isNaN(rhs);
    }

    const int result = BSONElement::compareElements(element, rhs);
    switch (type) {
        case EQ:
            return result == 0;
        case LT:
            return result < 0;
        case LTE:
            return result <= 0;
        case GT:
            return result > 0;
        case GTE:
            return result >= 0;
        default:
            msgasserted(ErrorCodes::InternalError, "not a comparison");
    }
}

bool ComparisonMatchExpression::matchesSingleElement(const BSONElement& element, MatchDetails*) const {
    return compare(matchType(), element, rhs_);
}

void ComparisonMatchExpression::serializeOperators(BSONObjBuilder& builder) const {
    builder.appendAs(rhs_, comparisonOperatorName(matchType()));
}

// ---- RegexMatchExpression ----

RegexMatchExpression::RegexMatchExpression(std::string_view path,
                                           std::string_view pattern,
                                           std::string_view options)
    : PathMatchExpression(REGEX, path, true), pattern_(pattern), options_(options) {
    uassert(ErrorCodes::BadValue,
            "Regular expression cannot contain an embedded null byte",
            pattern_.find('\0') == std::string::npos);
    auto flags = std::regex::ECMAScript;
    for (char option : options_) {
        switch (option) {
            case 'i':
                flags |= std::regex::icase;
                break;
            case 'm':
                flags |= std::regex::multiline;
                break;
            default:
                // std::regex has no equivalent of PCRE's x (extended) and s (dotall) modes.
                uasserted(ErrorCodes::BadValue,
                          std::string("invalid flag in regex options: ") + option);
        }
    }
    try {
        regex_ = std::regex(pattern_, flags);
    } catch (const std::regex_error& error) {
        uasserted(ErrorCodes::BadValue, "Regular expression is invalid: " + std::string(error.what()));
    }
}

bool RegexMatchExpression::matchesSingleElement(const BSONElement& element, MatchDetails*) const {
    switch (element.type()) {
        case String:
        case Symbol: {
            const std::string_view value = element.valueStringData();
            return std::regex_search(value.begin(), value.end(), regex_);
        }
        case RegEx:
            return pattern_ == element.regex() && options_ == element.regexFlags();
        default:
            return false;
    }
}

void RegexMatchExpression::serializeOperators(BSONObjBuilder& builder) const {
    builder.append("$regex", pattern_);
    if (!options_.empty()) {
        builder.append("$options", options_);
    }
}

// ---- ModMatchExpression ----

ModMatchExpression::ModMatchExpression(std::string_view path, long long divisor, long long remainder)
    : PathMatchExpression(MOD, path, true), divisor_(divisor), remainder_(remainder) {
    uassert(ErrorCodes::BadValue, "divisor cannot be 0", divisor_ != 0);
}

bool ModMatchExpression::matchesSingleElement(const BSONElement& element, MatchDetails*) const {
    if (!element.isNumber()) {
        return false;
    }
    if (element.type() == NumberDouble && !std::isfinite(element._numberDouble())) {
        return false;
    }
    return element.numberLong() % divisor_ == remainder_;
}

void ModMatchExpression::serializeOperators(BSONObjBuilder& builder) const {
    builder.append("$mod", BSON_ARRAY(divisor_ << remainder_));
}

// ---- ExistsMatchExpression ----

bool ExistsMatchExpression::matchesSingleElement(const BSONElement& element, MatchDetails*) const {
    return !element.eoo();
}

void ExistsMatchExpression::serializeOperators(BSONObjBuilder& builder) const {
    builder.append("$exists", true);
}

// ---- InMatchExpression ----

InMatchExpression::InMatchExpression(std::string_view path, const BSONObj& values)
    : PathMatchExpression(MATCH_IN, path, true), values_(values.getOwned()) {
    for (BSONElement value : values_) {
        if (value.type() == RegEx) {
            regexes_.push_back(std::make_unique<RegexMatchExpression>("", value.regex(), value.regexFlags()));
        } else {
            uassert(ErrorCodes::BadValue, "cannot compare to undefined", value.type() != Undefined);
            equalities_.push_back(value);
        }
    }
}

bool InMatchExpression::matchesSingleElement(const BSONElement& element, MatchDetails*) const {
    for (const BSONElement& equality : equalities_) {
        if (ComparisonMatchExpression::compare(EQ, element, equality)) {
            return true;
        }
    }
    for (const auto& regex : regexes_) {
        if (regex->matchesSingleElement(element, nullptr)) {
            return true;
        }
    }
    return false;
}

void InMatchExpression::serializeOperators(BSONObjBuilder& builder) const {
    builder.appendArray("$in", values_);
}

// ---- TypeMatchExpression ----

Status TypeMatchExpression::parseType(const BSONElement& element, TypeSet& types) {
    if (element.isNumber()) {
        const double code = element.numberDouble();
        const auto isValid = [code] {
            if (code == MinKey || code == MaxKey) {
                return true;
            }
            return code >= NumberDouble && code <= NumberDecimal && code == std::floor(code);
        };
        if (!isValid()) {
            return Status(ErrorCodes::BadValue, "Invalid numerical type code: " + element.toString(false));
        }
        types.types.insert(static_cast<BSONType>(static_cast<int>(code)));
        return Status::OK();
    }
    if (element.type() != String) {
        return Status(ErrorCodes::TypeMismatch, "type must be represented as a number or a string");
    }
    const std::string_view name = element.valueStringData();
    if (name == "number") {
        types.allNumbers = true;
        return Status::OK();
    }
    for (const TypeAlias& alias : kTypeAliases) {
        if (name == alias.name) {
            types.types.insert(alias.type);
            return Status::OK();
        }
    }
    return Status(ErrorCodes::BadValue, "Unknown type name alias: " + std::string(name));
}

bool TypeMatchExpression::matchesSingleElement(const BSONElement& element, MatchDetails*) const {
    if (element.eoo()) {
        return false;
    }
    if (types_.allNumbers && element.isNumber()) {
        return true;
    }
    return types_.types.count(element.type()) > 0;
}

void TypeMatchExpression::serializeOperators(BSONObjBuilder& builder) const {
    BSONArrayBuilder names(builder.subarrayStart("$type"));
    if (types_.allNumbers) {
        names.append("number");
    }
    for (BSONType type : types_.types) {
        names.append(typeName(type));
    }
}

// ---- PathNotMatchExpression ----

void PathNotMatchExpression::serialize(BSONObjBuilder& builder) const {
    BSONObjBuilder operators(builder.subobjStart(path_));
    serializeOperators(operators);
}

} // namespace mongo
