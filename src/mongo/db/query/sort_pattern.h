#pragma once

#include <vector>

#include "mongo/base/status_with.h"
#include "mongo/bson/bsonobj.h"
#include "mongo/db/field_ref.h"

namespace mongo {

// A parsed sort specification such as {age: -1, name: 1}.
class SortPattern {
public:
    struct Part {
        FieldRef path;
        bool ascending;
    };

    SortPattern() = default;

    // Values must be 1 or -1. An empty spec means "no sort".
    static StatusWith<SortPattern> parse(const BSONObj& spec);

    bool empty() const {
        return parts_.empty();
    }

    const std::vector<Part>& parts() const {
        return parts_;
    }

    const BSONObj& spec() const {
        return spec_;
    }

    // One value per part, as {"": v1, "": v2}. For an array the smallest element is used for an
    // ascending part and the largest for a descending one; a missing field sorts as null and an
    // empty array as undefined (just below null).
    BSONObj computeSortKey(const BSONObj& doc) const;

    // Compares two sort keys, honoring each part's direction.
    int compareSortKeys(const BSONObj& left, const BSONObj& right) const {
        return left.woCompare(right, ordering_, false);
    }

private:
    std::vector<Part> parts_;
    BSONObj spec_;
    BSONObj ordering_;  // {"": 1, "": -1}
};

} // namespace mongo
