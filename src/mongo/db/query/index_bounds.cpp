#include "mongo/db/query/index_bounds.h"

#include "mongo/bson/bsonmisc.h"
#include "mongo/bson/bsonobjbuilder.h"

namespace mongo {

Interval::Interval(BSONObj base, bool startIncluded, bool endIncluded)
    : holder(std::move(base)), startInclusive(startIncluded), endInclusive(endIncluded) {
    BSONObjIterator it(holder);
    start = it.next();
    end = it.next();
}

Interval Interval::point(const BSONElement& value) {
    BSONObjBuilder builder;
    builder.appendAs(value, "");
    builder.appendAs(value, "");
    return Interval(builder.obj(), true, true);
}

Interval Interval::allValues() {
    return Interval(BSON("" << MINKEY << "" << MAXKEY), true, true);
}

bool Interval::isPoint() const {
    return startInclusive && endInclusive && start.woCompare(end, false) == 0;
}

Interval Interval::reversed() const {
    BSONObjBuilder builder;
    builder.appendAs(end, "");
    builder.appendAs(start, "");
    return Interval(builder.obj(), endInclusive, startInclusive);
}

std::string Interval::toString() const {
    std::string out(startInclusive ? "[" : "(");
    out += start.toString(false);
    out += ", ";
    out += end.toString(false);
    out += endInclusive ? "]" : ")";
    return out;
}

BSONObj IndexBounds::toBSON() const {
    BSONObjBuilder builder;
    for (const OrderedIntervalList& field : fields) {
        BSONArrayBuilder intervals(builder.subarrayStart(field.name));
        for (const Interval& interval : field.intervals) {
            intervals.append(interval.toString());
        }
        intervals.done();
    }
    return builder.obj();
}

int compareInIndexOrder(const BSONElement& value, const BSONElement& endpoint, int direction) {
    return direction * value.woCompare(endpoint, false);
}

bool intervalContains(const Interval& interval, const BSONElement& value, int direction) {
    const int fromStart = compareInIndexOrder(value, interval.start, direction);
    if (fromStart < 0 || (fromStart == 0 && !interval.startInclusive)) {
        return false;
    }
    const int fromEnd = compareInIndexOrder(value, interval.end, direction);
    return fromEnd < 0 || (fromEnd == 0 && interval.endInclusive);
}

} // namespace mongo
