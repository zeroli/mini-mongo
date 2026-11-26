#include "mongo/db/query/sort_pattern.h"

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/bson/dotted_path_support.h"

namespace mongo {

StatusWith<SortPattern> SortPattern::parse(const BSONObj& spec) {
    SortPattern pattern;
    pattern.spec_ = spec.getOwned();
    BSONObjBuilder ordering;
    for (BSONElement element : pattern.spec_) {
        const std::string_view name = element.fieldNameStringData();
        if (name.empty() || name[0] == '$') {
            return Status(ErrorCodes::BadValue, "Illegal key in $sort specification: " + element.toString());
        }
        if (!element.isNumber() || (element.numberDouble() != 1 && element.numberDouble() != -1)) {
            return Status(ErrorCodes::BadValue,
                          "$sort key ordering must be 1 (for ascending) or -1 (for descending)");
        }
        const bool ascending = element.numberDouble() > 0;
        pattern.parts_.push_back(Part{FieldRef(name), ascending});
        ordering.append("", ascending ? 1 : -1);
    }
    pattern.ordering_ = ordering.obj();
    return pattern;
}

BSONObj SortPattern::computeSortKey(const BSONObj& doc) const {
    BSONObjBuilder key;
    for (const Part& part : parts_) {
        const std::string path = part.path.dottedField();
        BSONElementSet values;
        dotted_path_support::extractAllElementsAlongPath(doc, path, values);
        if (!values.empty()) {
            key.appendAs(part.ascending ? *values.begin() : *values.rbegin(), "");
            continue;
        }
        // Nothing reachable: either the field is missing or it holds only an empty array.
        BSONElementSet unexpanded;
        dotted_path_support::extractAllElementsAlongPath(doc, path, unexpanded, false);
        if (!unexpanded.empty() && unexpanded.begin()->type() == Array) {
            key.append("", BSONUndefined);
        } else {
            key.appendNull("");
        }
    }
    return key.obj();
}

} // namespace mongo
