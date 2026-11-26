#pragma once

#include <memory>
#include <regex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "mongo/bson/bsonobj.h"
#include "mongo/db/field_ref.h"
#include "mongo/db/matcher/expression.h"

namespace mongo {

// A predicate on the values at one path. matchesBSON() visits every value the path reaches
// (see traversePath) and succeeds if any value satisfies matchesSingleElement().
class PathMatchExpression : public MatchExpression {
public:
    PathMatchExpression(MatchType type, std::string_view path, bool traverseLeafArray)
        : MatchExpression(type), path_(path), fieldRef_(path), traverseLeafArray_(traverseLeafArray) {}

    // Empty for predicates inside {$elemMatch: {$gt: ...}}, which only test single values.
    const std::string& path() const {
        return path_;
    }

    bool matchesBSON(const BSONObj& doc, MatchDetails* details) const override;

    // Appends `path: { <operators> }`.
    void serialize(BSONObjBuilder& builder) const override;

private:
    std::string path_;
    FieldRef fieldRef_;
    bool traverseLeafArray_;
};

// $eq, $lt, $lte, $gt, $gte. Values of different canonical types never compare, so
// {age: {$gt: 5}} does not match {age: "six"}. null, undefined and a missing field are equal.
class ComparisonMatchExpression : public PathMatchExpression {
public:
    // `rhs` is copied. Throws BadValue for undefined.
    ComparisonMatchExpression(MatchType type, std::string_view path, const BSONElement& rhs);

    const BSONElement& getData() const {
        return rhs_;
    }

    bool matchesSingleElement(const BSONElement& element, MatchDetails* details) const override;
    void serializeOperators(BSONObjBuilder& builder) const override;

    // The comparison rule shared with $in; `type` is EQ, LT, LTE, GT or GTE.
    static bool compare(MatchType type, const BSONElement& element, const BSONElement& rhs);

private:
    BSONObj rhsHolder_;
    BSONElement rhs_;
};

// {name: /^al/i} or {name: {$regex: "^al", $options: "i"}}. Matches strings, and regex values
// with the same pattern and options. Supported options: i (case-insensitive), m (multiline).
class RegexMatchExpression : public PathMatchExpression {
public:
    // Throws BadValue for invalid patterns or unsupported options.
    RegexMatchExpression(std::string_view path, std::string_view pattern, std::string_view options);

    bool matchesSingleElement(const BSONElement& element, MatchDetails* details) const override;
    void serializeOperators(BSONObjBuilder& builder) const override;

private:
    std::string pattern_;
    std::string options_;
    std::regex regex_;
};

// {qty: {$mod: [4, 0]}}: numeric values whose truncated remainder matches.
class ModMatchExpression : public PathMatchExpression {
public:
    ModMatchExpression(std::string_view path, long long divisor, long long remainder);

    bool matchesSingleElement(const BSONElement& element, MatchDetails* details) const override;
    void serializeOperators(BSONObjBuilder& builder) const override;

private:
    long long divisor_;
    long long remainder_;
};

// {field: {$exists: true}}. {$exists: false} is NOT of this.
class ExistsMatchExpression : public PathMatchExpression {
public:
    explicit ExistsMatchExpression(std::string_view path) : PathMatchExpression(EXISTS, path, true) {}

    bool matchesSingleElement(const BSONElement& element, MatchDetails* details) const override;
    void serializeOperators(BSONObjBuilder& builder) const override;
};

// {status: {$in: ["A", "B", /^C/]}}: equal to any value or matching any regex.
class InMatchExpression : public PathMatchExpression {
public:
    // `values` is an array whose elements are equalities or regexes; it is copied.
    InMatchExpression(std::string_view path, const BSONObj& values);

    bool matchesSingleElement(const BSONElement& element, MatchDetails* details) const override;
    void serializeOperators(BSONObjBuilder& builder) const override;

    const std::vector<BSONElement>& getEqualities() const {
        return equalities_;
    }

    bool hasRegex() const {
        return !regexes_.empty();
    }

private:
    BSONObj values_;
    std::vector<BSONElement> equalities_;
    std::vector<std::unique_ptr<RegexMatchExpression>> regexes_;
};

// {field: {$type: "string"}} or {$type: ["int", 2]}. The alias "number" covers int, long,
// double and decimal.
class TypeMatchExpression : public PathMatchExpression {
public:
    struct TypeSet {
        std::set<BSONType> types;
        bool allNumbers = false;
    };

    TypeMatchExpression(std::string_view path, TypeSet types)
        : PathMatchExpression(TYPE_OPERATOR, path, true), types_(std::move(types)) {}

    // Parses a type code (2) or alias ("string") into `types`.
    static Status parseType(const BSONElement& element, TypeSet& types);

    bool matchesSingleElement(const BSONElement& element, MatchDetails* details) const override;
    void serializeOperators(BSONObjBuilder& builder) const override;

private:
    TypeSet types_;
};

// Wraps a $ne / $nin / $not / {$exists: false} on one path so that it serializes as
// `path: {$not: {...}}` while matching as the negation of the whole path predicate.
class PathNotMatchExpression : public NotMatchExpression {
public:
    PathNotMatchExpression(std::string_view path, std::unique_ptr<MatchExpression> child)
        : NotMatchExpression(std::move(child)), path_(path) {}

    void serialize(BSONObjBuilder& builder) const override;

private:
    std::string path_;
};

} // namespace mongo
