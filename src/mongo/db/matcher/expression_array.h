#pragma once

#include <memory>
#include <string_view>
#include <vector>

#include "mongo/db/matcher/expression_leaf.h"

namespace mongo {

// Array operators do not expand the array at the end of the path: they look at the array itself.

// {results: {$elemMatch: {product: "x", score: {$gte: 8}}}}: some element is a document that
// matches the whole sub-filter. Unlike {"results.product": "x", "results.score": {$gte: 8}},
// both conditions must hold for the same element.
class ElemMatchObjectMatchExpression : public PathMatchExpression {
public:
    ElemMatchObjectMatchExpression(std::string_view path, std::unique_ptr<MatchExpression> sub)
        : PathMatchExpression(ELEM_MATCH_OBJECT, path, false), sub_(std::move(sub)) {}

    bool matchesSingleElement(const BSONElement& element, MatchDetails* details) const override;
    void serializeOperators(BSONObjBuilder& builder) const override;

private:
    std::unique_ptr<MatchExpression> sub_;
};

// {scores: {$elemMatch: {$gt: 80, $lt: 85}}}: some single element satisfies every condition.
// {scores: {$gt: 80, $lt: 85}} would instead accept [70, 90], one element per condition.
class ElemMatchValueMatchExpression : public PathMatchExpression {
public:
    explicit ElemMatchValueMatchExpression(std::string_view path)
        : PathMatchExpression(ELEM_MATCH_VALUE, path, false) {}

    void add(std::unique_ptr<MatchExpression> sub) {
        subs_.push_back(std::move(sub));
    }

    bool matchesSingleElement(const BSONElement& element, MatchDetails* details) const override;
    void serializeOperators(BSONObjBuilder& builder) const override;

private:
    std::vector<std::unique_ptr<MatchExpression>> subs_;
};

// {tags: {$size: 2}}: arrays with exactly that many elements.
class SizeMatchExpression : public PathMatchExpression {
public:
    SizeMatchExpression(std::string_view path, int size) : PathMatchExpression(SIZE, path, false), size_(size) {}

    bool matchesSingleElement(const BSONElement& element, MatchDetails* details) const override;
    void serializeOperators(BSONObjBuilder& builder) const override;

private:
    int size_;
};

} // namespace mongo
