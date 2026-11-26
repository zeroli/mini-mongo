#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "mongo/bson/bsonobj.h"
#include "mongo/db/matcher/match_details.h"

namespace mongo {

class BSONObjBuilder;

// A node of a parsed query filter. Leaves test values at a path ({age: {$gt: 30}}); inner nodes
// combine children ($and, $or, $nor, $not). Built by MatchExpressionParser.
class MatchExpression {
public:
    enum MatchType {
        AND,
        OR,
        NOR,
        NOT,
        ALWAYS_TRUE,
        ALWAYS_FALSE,
        EQ,
        LT,
        LTE,
        GT,
        GTE,
        REGEX,
        MOD,
        EXISTS,
        MATCH_IN,
        TYPE_OPERATOR,
        SIZE,
        ELEM_MATCH_OBJECT,
        ELEM_MATCH_VALUE,
    };

    explicit MatchExpression(MatchType type) : matchType_(type) {}
    virtual ~MatchExpression() = default;

    MatchExpression(const MatchExpression&) = delete;
    MatchExpression& operator=(const MatchExpression&) = delete;

    MatchType matchType() const {
        return matchType_;
    }

    // Whether a document matches. `details` may receive the array index that caused the match.
    virtual bool matchesBSON(const BSONObj& doc, MatchDetails* details = nullptr) const = 0;

    // Whether a single value matches, ignoring paths. $elemMatch applies its conditions to each
    // array element this way: {scores: {$elemMatch: {$gt: 80, $lt: 90}}}.
    virtual bool matchesSingleElement(const BSONElement& element, MatchDetails* details = nullptr) const = 0;

    // Appends the canonical form as document fields, e.g. `age: { $gt: 30 }` or `$or: [...]`.
    virtual void serialize(BSONObjBuilder& builder) const = 0;

    // Appends just the operators, e.g. `$gt: 30`, for use inside {$elemMatch: ...} or {$not: ...}.
    // Only path-independent leaves and their $and / $not combinations support this.
    virtual void serializeOperators(BSONObjBuilder& builder) const;

    BSONObj serialize() const;

    std::string toString() const {
        return serialize().toString();
    }

    virtual std::size_t numChildren() const {
        return 0;
    }

    virtual MatchExpression* getChild(std::size_t index) const;

private:
    MatchType matchType_;
};

// The empty filter {}.
class AlwaysTrueMatchExpression : public MatchExpression {
public:
    AlwaysTrueMatchExpression() : MatchExpression(ALWAYS_TRUE) {}
    bool matchesBSON(const BSONObj&, MatchDetails*) const override {
        return true;
    }
    bool matchesSingleElement(const BSONElement&, MatchDetails*) const override {
        return true;
    }
    void serialize(BSONObjBuilder& builder) const override;
};

// For example {$all: []}, which matches nothing.
class AlwaysFalseMatchExpression : public MatchExpression {
public:
    AlwaysFalseMatchExpression() : MatchExpression(ALWAYS_FALSE) {}
    bool matchesBSON(const BSONObj&, MatchDetails*) const override {
        return false;
    }
    bool matchesSingleElement(const BSONElement&, MatchDetails*) const override {
        return false;
    }
    void serialize(BSONObjBuilder& builder) const override;
};

class ListOfMatchExpression : public MatchExpression {
public:
    using MatchExpression::MatchExpression;

    void add(std::unique_ptr<MatchExpression> child) {
        children_.push_back(std::move(child));
    }

    std::size_t numChildren() const override {
        return children_.size();
    }

    MatchExpression* getChild(std::size_t index) const override;

    // Removes and returns a child; used by the parser to restructure the tree.
    std::unique_ptr<MatchExpression> releaseChild(std::size_t index);

protected:
    void serializeChildren(BSONObjBuilder& builder, const char* name) const;

    std::vector<std::unique_ptr<MatchExpression>> children_;
};

class AndMatchExpression : public ListOfMatchExpression {
public:
    AndMatchExpression() : ListOfMatchExpression(AND) {}
    bool matchesBSON(const BSONObj& doc, MatchDetails* details) const override;
    bool matchesSingleElement(const BSONElement& element, MatchDetails* details) const override;
    void serialize(BSONObjBuilder& builder) const override;
    void serializeOperators(BSONObjBuilder& builder) const override;
};

class OrMatchExpression : public ListOfMatchExpression {
public:
    OrMatchExpression() : ListOfMatchExpression(OR) {}
    bool matchesBSON(const BSONObj& doc, MatchDetails* details) const override;
    bool matchesSingleElement(const BSONElement& element, MatchDetails* details) const override;
    void serialize(BSONObjBuilder& builder) const override;
};

class NorMatchExpression : public ListOfMatchExpression {
public:
    NorMatchExpression() : ListOfMatchExpression(NOR) {}
    bool matchesBSON(const BSONObj& doc, MatchDetails* details) const override;
    bool matchesSingleElement(const BSONElement& element, MatchDetails* details) const override;
    void serialize(BSONObjBuilder& builder) const override;
};

// Produced by $not, $ne, $nin and {$exists: false}. Note that negation applies to the whole
// path: {a: {$ne: 1}} matches {a: [2, 3]} and also documents without `a`.
class NotMatchExpression : public MatchExpression {
public:
    explicit NotMatchExpression(std::unique_ptr<MatchExpression> child)
        : MatchExpression(NOT), child_(std::move(child)) {}

    bool matchesBSON(const BSONObj& doc, MatchDetails* details) const override;
    bool matchesSingleElement(const BSONElement& element, MatchDetails* details) const override;
    void serialize(BSONObjBuilder& builder) const override;
    void serializeOperators(BSONObjBuilder& builder) const override;

    std::size_t numChildren() const override {
        return 1;
    }

    MatchExpression* getChild(std::size_t index) const override;

private:
    std::unique_ptr<MatchExpression> child_;
};

} // namespace mongo
