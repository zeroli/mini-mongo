#include "mongo/db/matcher/expression_array.h"

#include "mongo/bson/bsonobjbuilder.h"

namespace mongo {

bool ElemMatchObjectMatchExpression::matchesSingleElement(const BSONElement& element,
                                                          MatchDetails* details) const {
    if (element.type() != Array) {
        return false;
    }
    for (BSONElement item : element.embeddedObject()) {
        if (item.isABSONObj() && sub_->matchesBSON(item.embeddedObject(), nullptr)) {
            if (details) {
                details->setElemMatchKey(std::string(item.fieldNameStringData()));
            }
            return true;
        }
    }
    return false;
}

void ElemMatchObjectMatchExpression::serializeOperators(BSONObjBuilder& builder) const {
    builder.append("$elemMatch", sub_->serialize());
}

bool ElemMatchValueMatchExpression::matchesSingleElement(const BSONElement& element,
                                                         MatchDetails* details) const {
    if (element.type() != Array) {
        return false;
    }
    for (BSONElement item : element.embeddedObject()) {
        bool all = true;
        for (const auto& sub : subs_) {
            if (!sub->matchesSingleElement(item, nullptr)) {
                all = false;
                break;
            }
        }
        if (all) {
            if (details) {
                details->setElemMatchKey(std::string(item.fieldNameStringData()));
            }
            return true;
        }
    }
    return false;
}

void ElemMatchValueMatchExpression::serializeOperators(BSONObjBuilder& builder) const {
    BSONObjBuilder operators(builder.subobjStart("$elemMatch"));
    for (const auto& sub : subs_) {
        sub->serializeOperators(operators);
    }
}

bool SizeMatchExpression::matchesSingleElement(const BSONElement& element, MatchDetails*) const {
    return element.type() == Array && element.embeddedObject().nFields() == size_;
}

void SizeMatchExpression::serializeOperators(BSONObjBuilder& builder) const {
    builder.append("$size", size_);
}

} // namespace mongo
