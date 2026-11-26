#pragma once

#include <memory>
#include <optional>
#include <string>

#include "mongo/bson/bsonobj.h"
#include "mongo/db/matcher/expression.h"
#include "mongo/db/query/sort_pattern.h"
#include "mongo/db/update/update_node.h"

namespace mongo {

// The leaf update operators. Each stores an owned copy of its argument.

// $set, and $setOnInsert when `onlyOnInsert`.
class SetNode : public ModifierNode {
public:
    SetNode(const BSONElement& value, bool onlyOnInsert);
    ModifyResult apply(const BSONElement&, const ApplyContext& context, const std::string&, bool) const override;
    bool createsMissingField(const ApplyContext& context) const override {
        return !onlyOnInsert_ || context.isInsert;
    }

private:
    BSONObj value_;
    bool onlyOnInsert_;
};

class UnsetNode : public ModifierNode {
public:
    ModifyResult apply(const BSONElement& existing, const ApplyContext&, const std::string&, bool) const override {
        return existing.eoo() ? ModifyResult::noop() : ModifyResult::remove();
    }
    bool createsMissingField(const ApplyContext&) const override {
        return false;
    }
};

// $inc and $mul. int op int stays int unless it overflows (then long); long overflow is an
// error; anything with a double is a double.
class ArithmeticNode : public ModifierNode {
public:
    enum class Op { kAdd, kMultiply };

    ArithmeticNode(Op op, const BSONElement& operand);
    ModifyResult apply(const BSONElement& existing, const ApplyContext& context, const std::string& path, bool) const override;
    bool createsMissingField(const ApplyContext&) const override {
        return true;
    }

private:
    Op op_;
    BSONObj operand_;
};

// $min and $max: replace the value if the argument is smaller / larger (BSON order, any types).
class CompareNode : public ModifierNode {
public:
    CompareNode(const BSONElement& value, bool isMax);
    ModifyResult apply(const BSONElement& existing, const ApplyContext&, const std::string&, bool) const override;
    bool createsMissingField(const ApplyContext&) const override {
        return true;
    }

private:
    BSONObj value_;
    bool isMax_;
};

// $currentDate: a Date, or a Timestamp when `asTimestamp`.
class CurrentDateNode : public ModifierNode {
public:
    explicit CurrentDateNode(bool asTimestamp) : asTimestamp_(asTimestamp) {}
    ModifyResult apply(const BSONElement&, const ApplyContext& context, const std::string&, bool) const override;
    bool createsMissingField(const ApplyContext&) const override {
        return true;
    }

private:
    bool asTimestamp_;
};

// $rename is two leaves: the source is removed and the destination gets the source's value.
// Neither may be inside an array.
class RenameSourceNode : public ModifierNode {
public:
    ModifyResult apply(const BSONElement& existing, const ApplyContext&, const std::string& path, bool insideArray) const override;
    bool createsMissingField(const ApplyContext&) const override {
        return false;
    }
};

class RenameDestinationNode : public ModifierNode {
public:
    explicit RenameDestinationNode(std::string sourcePath) : sourcePath_(std::move(sourcePath)) {}
    ModifyResult apply(const BSONElement&, const ApplyContext& context, const std::string& path, bool insideArray) const override;
    // Only created if the source exists.
    bool createsMissingField(const ApplyContext& context) const override;

private:
    BSONElement source(const ApplyContext& context) const;

    std::string sourcePath_;
};

// $push with optional $each / $position / $sort / $slice.
class PushNode : public ModifierNode {
public:
    struct Spec {
        BSONObj values;  // Array of values to insert.
        std::optional<long long> position;
        std::optional<long long> slice;
        // Either a whole-value direction (1 / -1) or a pattern applied to embedded documents.
        std::optional<int> sortDirection;
        std::optional<SortPattern> sortPattern;
    };

    explicit PushNode(Spec spec) : spec_(std::move(spec)) {}
    ModifyResult apply(const BSONElement& existing, const ApplyContext& context, const std::string& path, bool) const override;
    bool createsMissingField(const ApplyContext&) const override {
        return true;
    }

private:
    Spec spec_;
};

// $addToSet (with optional $each): appends values that are not already present.
class AddToSetNode : public ModifierNode {
public:
    explicit AddToSetNode(BSONObj values) : values_(values.getOwned()) {}
    ModifyResult apply(const BSONElement& existing, const ApplyContext&, const std::string& path, bool) const override;
    bool createsMissingField(const ApplyContext&) const override {
        return true;
    }

private:
    BSONObj values_;
};

// $pull: removes array elements that equal a value or match a condition.
class PullNode : public ModifierNode {
public:
    // Throws BadValue if the condition is not a valid filter.
    explicit PullNode(const BSONElement& condition);
    ModifyResult apply(const BSONElement& existing, const ApplyContext& context, const std::string& path, bool) const override;
    bool createsMissingField(const ApplyContext&) const override {
        return false;
    }

private:
    bool matches(const BSONElement& element) const;

    BSONObj condition_;
    std::unique_ptr<MatchExpression> expression_;
    // {items: {qty: 0}} matches documents in the array as a query; {items: {$gt: 3}} or
    // {items: 5} test each value.
    bool matchElementsAsDocuments_;
};

// $pullAll: removes every element equal to one of the values.
class PullAllNode : public ModifierNode {
public:
    explicit PullAllNode(BSONObj values) : values_(values.getOwned()) {}
    ModifyResult apply(const BSONElement& existing, const ApplyContext& context, const std::string& path, bool) const override;
    bool createsMissingField(const ApplyContext&) const override {
        return false;
    }

private:
    BSONObj values_;
};

// $pop: removes the last (1) or first (-1) element.
class PopNode : public ModifierNode {
public:
    explicit PopNode(bool fromFront) : fromFront_(fromFront) {}
    ModifyResult apply(const BSONElement& existing, const ApplyContext&, const std::string& path, bool) const override;
    bool createsMissingField(const ApplyContext&) const override {
        return false;
    }

private:
    bool fromFront_;
};

} // namespace mongo
