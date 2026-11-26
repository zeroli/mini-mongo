#pragma once

#include <string>
#include <vector>

#include "mongo/bson/bsonobj.h"

namespace mongo {

// A range of values for one index field, e.g. (5, inf] or ["a", "a"]. `start` and `end` are in
// index order: for a descending field start >= end by value.
struct Interval {
    BSONObj holder;  // {"": start, "": end}; the elements below point into it.
    BSONElement start;
    BSONElement end;
    bool startInclusive = true;
    bool endInclusive = true;

    Interval() = default;
    Interval(BSONObj base, bool startIncluded, bool endIncluded);

    // [value, value].
    static Interval point(const BSONElement& value);

    // [MinKey, MaxKey].
    static Interval allValues();

    bool isPoint() const;

    // The same range walked in the other direction: end becomes start.
    Interval reversed() const;

    // "[1, 1]", "(5, inf]", "[MinKey, MaxKey]".
    std::string toString() const;
};

// The union of disjoint intervals for one field, sorted in index order.
struct OrderedIntervalList {
    std::string name;  // The field path, for explain.
    std::vector<Interval> intervals;

    bool isPoint() const {
        return intervals.size() == 1 && intervals.front().isPoint();
    }
};

// Bounds for every field of an index key pattern, e.g. for {a: 1, b: -1}:
//     a: [[3, 3], [7, 7]], b: [[MaxKey, MinKey]]
// A key is within bounds if each of its values lies in its field's list.
struct IndexBounds {
    std::vector<OrderedIntervalList> fields;

    // {a: ["[3, 3]", "[7, 7]"], b: ["[MaxKey, MinKey]"]}, as explain shows them.
    BSONObj toBSON() const;
};

// Compares a key value with an interval endpoint in index order (direction 1 or -1).
int compareInIndexOrder(const BSONElement& value, const BSONElement& endpoint, int direction);

// Whether `value` lies in `interval` for a field with the given direction.
bool intervalContains(const Interval& interval, const BSONElement& value, int direction);

} // namespace mongo
