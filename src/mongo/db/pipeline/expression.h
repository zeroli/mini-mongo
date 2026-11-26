#pragma once

#include <memory>
#include <string>
#include <vector>

#include "mongo/bson/bsonobj.h"
#include "mongo/db/pipeline/value.h"

namespace mongo {

// An aggregation expression, evaluated against one document ($$ROOT):
//     "$a.b"                       field path (fans out over arrays)
//     "$$ROOT", "$$REMOVE"         variables
//     {$add: ["$price", "$tax"]}   operator
//     {total: "$a", n: 1}          object of expressions
//     ["$a", 2]                    array of expressions
//     5, "text"                    constants
// Supported operators: $add $subtract $multiply $divide $mod $abs $concat $toUpper $toLower
// $eq $ne $gt $gte $lt $lte $cmp $and $or $not $cond $ifNull $size $arrayElemAt $in $literal.
// Parsing throws a DBException with MongoDB's error code on invalid input.
class Expression {
public:
    virtual ~Expression() = default;

    virtual Value evaluate(const BSONObj& root) const = 0;

    // Any expression value: a constant, a "$path" string, an operator object, an object or array.
    static std::unique_ptr<Expression> parseOperand(const BSONElement& element);

    // {$op: args} or {field: expression, ...}.
    static std::unique_ptr<Expression> parseObject(const BSONObj& obj);
};

// "$a.b" or "$$ROOT.a.b". Exposed because $group and $unwind take field paths.
class ExpressionFieldPath : public Expression {
public:
    // `path` is without the leading "$", e.g. "a.b" or "$ROOT.a".
    explicit ExpressionFieldPath(std::string_view path);

    Value evaluate(const BSONObj& root) const override;

    // The path below $$ROOT, e.g. "a.b"; empty for "$$ROOT" itself.
    const std::vector<std::string>& parts() const {
        return parts_;
    }

private:
    std::vector<std::string> parts_;
    bool remove_ = false;
};

} // namespace mongo
