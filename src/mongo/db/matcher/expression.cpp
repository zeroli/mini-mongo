#include "mongo/db/matcher/expression.h"

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/util/assert_util.h"

namespace mongo {

void MatchExpression::serializeOperators(BSONObjBuilder&) const {
    msgasserted(ErrorCodes::InternalError, "expression cannot be serialized as operators: " + toString());
}

BSONObj MatchExpression::serialize() const {
    BSONObjBuilder builder;
    serialize(builder);
    return builder.obj();
}

MatchExpression* MatchExpression::getChild(std::size_t) const {
    msgasserted(ErrorCodes::InternalError, "expression has no children");
}

void AlwaysTrueMatchExpression::serialize(BSONObjBuilder& builder) const {
    builder.append("$alwaysTrue", 1);
}

void AlwaysFalseMatchExpression::serialize(BSONObjBuilder& builder) const {
    builder.append("$alwaysFalse", 1);
}

MatchExpression* ListOfMatchExpression::getChild(std::size_t index) const {
    invariant(index < children_.size());
    return children_[index].get();
}

std::unique_ptr<MatchExpression> ListOfMatchExpression::releaseChild(std::size_t index) {
    invariant(index < children_.size());
    auto child = std::move(children_[index]);
    children_.erase(children_.begin() + static_cast<std::ptrdiff_t>(index));
    return child;
}

void ListOfMatchExpression::serializeChildren(BSONObjBuilder& builder, const char* name) const {
    BSONArrayBuilder array(builder.subarrayStart(name));
    for (const auto& child : children_) {
        BSONObjBuilder childBuilder(array.subobjStart());
        child->serialize(childBuilder);
    }
}

bool AndMatchExpression::matchesBSON(const BSONObj& doc, MatchDetails* details) const {
    for (const auto& child : children_) {
        if (!child->matchesBSON(doc, details)) {
            if (details) {
                details->resetOutput();
            }
            return false;
        }
    }
    return true;
}

bool AndMatchExpression::matchesSingleElement(const BSONElement& element, MatchDetails* details) const {
    for (const auto& child : children_) {
        if (!child->matchesSingleElement(element, details)) {
            return false;
        }
    }
    return true;
}

void AndMatchExpression::serialize(BSONObjBuilder& builder) const {
    // The empty filter {} parses to an empty $and.
    if (!children_.empty()) {
        serializeChildren(builder, "$and");
    }
}

void AndMatchExpression::serializeOperators(BSONObjBuilder& builder) const {
    for (const auto& child : children_) {
        child->serializeOperators(builder);
    }
}

bool OrMatchExpression::matchesBSON(const BSONObj& doc, MatchDetails*) const {
    // Which branch matched is ambiguous, so no array offset is reported.
    for (const auto& child : children_) {
        if (child->matchesBSON(doc, nullptr)) {
            return true;
        }
    }
    return false;
}

bool OrMatchExpression::matchesSingleElement(const BSONElement& element, MatchDetails*) const {
    for (const auto& child : children_) {
        if (child->matchesSingleElement(element, nullptr)) {
            return true;
        }
    }
    return false;
}

void OrMatchExpression::serialize(BSONObjBuilder& builder) const {
    serializeChildren(builder, "$or");
}

bool NorMatchExpression::matchesBSON(const BSONObj& doc, MatchDetails*) const {
    for (const auto& child : children_) {
        if (child->matchesBSON(doc, nullptr)) {
            return false;
        }
    }
    return true;
}

bool NorMatchExpression::matchesSingleElement(const BSONElement& element, MatchDetails*) const {
    for (const auto& child : children_) {
        if (child->matchesSingleElement(element, nullptr)) {
            return false;
        }
    }
    return true;
}

void NorMatchExpression::serialize(BSONObjBuilder& builder) const {
    serializeChildren(builder, "$nor");
}

bool NotMatchExpression::matchesBSON(const BSONObj& doc, MatchDetails*) const {
    return !child_->matchesBSON(doc, nullptr);
}

bool NotMatchExpression::matchesSingleElement(const BSONElement& element, MatchDetails*) const {
    return !child_->matchesSingleElement(element, nullptr);
}

void NotMatchExpression::serialize(BSONObjBuilder& builder) const {
    BSONArrayBuilder array(builder.subarrayStart("$nor"));
    BSONObjBuilder childBuilder(array.subobjStart());
    child_->serialize(childBuilder);
}

void NotMatchExpression::serializeOperators(BSONObjBuilder& builder) const {
    BSONObjBuilder notBuilder(builder.subobjStart("$not"));
    child_->serializeOperators(notBuilder);
}

MatchExpression* NotMatchExpression::getChild(std::size_t index) const {
    invariant(index == 0);
    return child_.get();
}

} // namespace mongo
